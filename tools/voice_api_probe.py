#!/usr/bin/env python3
"""DeepSeek 语音链路探针（P0，纯 PC，不碰设备）。

依次验证 api.deepseek.com 的 ASR → LLM(SSE) → TTS(REST) 三个接口，记录延迟、
TLS 根证书、响应格式、错误码与单轮成本。只从环境变量读取 API Key，不打印、不落盘。

用法（Bash）:
    export DEEPSEEK_API_KEY=sk-...
    python tools/voice_api_probe.py all
    python tools/voice_api_probe.py ca                 # 不需要 Key：只查 TLS 链/根 CA
    python tools/voice_api_probe.py asr --wav rec.wav  # 16 kHz 单声道 WAV
    python tools/voice_api_probe.py llm --question "月亮为什么会变弯？"
    python tools/voice_api_probe.py tts --voices stella,tide --text "你好呀"
    python tools/voice_api_probe.py thinking           # 实测关闭 thinking 的请求字段
    python tools/voice_api_probe.py bench              # 5 个典型问题的分阶段耗时与成本
    python tools/voice_api_probe.py errors             # 错误码映射（无 Key 也能跑未鉴权部分）
    python tools/voice_api_probe.py prompts            # 合成 §6.9 固定提示音 PCM

Windows PowerShell 设置环境变量（仅当前窗口）:
    $env:DEEPSEEK_API_KEY = "sk-..."

产物默认写到 tools/out/voice-api/（已 gitignore）：音频 pcm/wav、root_ca.pem、summary json。
依赖：仅 Python 标准库（3.9+）。TLS 证书校验始终开启，不提供关闭选项。
"""
from __future__ import annotations

import argparse
import array
import dataclasses
import datetime as _dt
import difflib
import hashlib
import http.client
import io
import json
import math
import os
import re
import socket
import ssl
import sys
import tempfile
import time
import uuid
import wave
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Tuple
from urllib.parse import urlsplit

DEFAULT_BASE_URL = "https://api.deepseek.com"
DEFAULT_MODEL = "deepseek-flash"
TTS_SAMPLE_RATE = 24000
ASR_SAMPLE_RATE = 16000
DEFAULT_OUT_DIR = Path(__file__).resolve().parent / "out" / "voice-api"
USER_AGENT = "storybox-voice-api-probe/1.0"

# 规划 §6.3 的系统提示词草稿（bench 用它估算 token；最终以 components/ai/prompt.cpp 为准）
SYSTEM_PROMPT = (
    "你是“小小故事盒”里的语音小伙伴“小安”，陪3到8岁的小朋友聊天。"
    "用简单、温暖、口语化的中文短句回答，先直接回答问题，再简单解释，"
    "每次不超过3句、60字以内。不要用Markdown、列表、表情符号或网址。"
    "遇到不知道的事就说不知道，不编造；遇到不适合小朋友的内容，温和拒绝并换个话题。"
)

# 5 个典型问题（P0 验收要求记录各阶段延迟与单轮成本）
BENCH_QUESTIONS = [
    "为什么天空是蓝色的？",
    "讲一个小兔子和小乌龟的故事吧。",
    "月亮为什么有时候是弯的？",
    "恐龙是怎么灭绝的？",
    "我有点不开心，怎么办呀？",
]

# 规划 §6.9 建议稿（未最终确认；改文案后重新跑 `prompts` 即可替换素材）
FIXED_PROMPTS = {
    "prompt_child_lock": "小朋友，语音功能现在被锁住了，请找爸爸妈妈帮忙打开吧。",
    "prompt_time_limit": "今天的使用时间到啦，明天再来和我聊天吧。",
    "prompt_forbidden_content": "这个现在不能听哦，换一个吧。",
    "prompt_no_key": "语音功能还没有开通，请找爸爸妈妈设置一下。",
}

_SCRUB_SECRET = ""


# --------------------------------------------------------------------------- #
# 小工具
# --------------------------------------------------------------------------- #
def scrub(text: Any) -> str:
    """确保密钥不出现在输出里。"""
    s = str(text)
    if _SCRUB_SECRET and len(_SCRUB_SECRET) >= 8:
        s = s.replace(_SCRUB_SECRET, "sk-***")
    return re.sub(r"sk-[A-Za-z0-9_-]{8,}", "sk-***", s)


def require_api_key() -> str:
    global _SCRUB_SECRET
    key = (os.environ.get("DEEPSEEK_API_KEY") or "").strip()
    if not key:
        die(
            "未设置环境变量 DEEPSEEK_API_KEY。\n"
            "  Bash:       export DEEPSEEK_API_KEY=sk-...\n"
            "  PowerShell: $env:DEEPSEEK_API_KEY = \"sk-...\"\n"
            "（Key 只从环境变量读取，不接受命令行参数，也不会写入任何文件/日志。）"
        )
    _SCRUB_SECRET = key
    return key


def die(msg: str, code: int = 2) -> None:
    print(f"[错误] {msg}", file=sys.stderr)
    raise SystemExit(code)


def now_iso() -> str:
    return _dt.datetime.now().astimezone().isoformat(timespec="seconds")


def stamp() -> str:
    return _dt.datetime.now().strftime("%Y%m%d-%H%M%S")


def ms(delta_s: float) -> float:
    return round(delta_s * 1000.0, 1)


def section(title: str) -> None:
    print("\n" + "=" * 4 + " " + title + " " + "=" * 4)


def kv(k: str, v: Any) -> None:
    print(f"  {k:<22} {scrub(v)}")


def write_json(path: Path, data: Any) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(data, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"  [json] {path}")


def resolve_json_path(args: argparse.Namespace, mode: str) -> Path:
    if getattr(args, "json_out", None):
        return Path(args.json_out)
    return Path(args.out_dir) / f"{mode}-{stamp()}.json"


# --------------------------------------------------------------------------- #
# TLS / 网络（始终校验证书）
# --------------------------------------------------------------------------- #
def _rdn_to_dict(seq: Any) -> Dict[str, str]:
    out: Dict[str, str] = {}
    for item in seq or ():
        if isinstance(item, tuple) and len(item) == 1 and isinstance(item[0], tuple) and len(item[0]) == 2:
            k, v = item[0]
        elif isinstance(item, tuple) and len(item) == 2:
            k, v = item
        else:
            continue
        out[k] = v
    return out


def _decode_cert_der(der: bytes) -> Dict[str, Any]:
    info: Dict[str, Any] = {"sha256": hashlib.sha256(der).hexdigest(), "der_len": len(der)}
    try:
        pem = ssl.DER_cert_to_PEM_cert(der)
        tmp = None
        try:
            with tempfile.NamedTemporaryFile("w", suffix=".pem", delete=False) as f:
                f.write(pem)
                tmp = f.name
            decoded = ssl._ssl._test_decode_cert(tmp)  # CPython 私有 API，仅用于展示
        finally:
            if tmp:
                try:
                    os.unlink(tmp)
                except OSError:
                    pass
        info["subject"] = _rdn_to_dict(decoded.get("subject"))
        info["issuer"] = _rdn_to_dict(decoded.get("issuer"))
        info["valid_from"] = decoded.get("notBefore")
        info["valid_to"] = decoded.get("notAfter")
        info["san"] = [v for k, v in decoded.get("subjectAltName", ()) if k == "DNS"]
    except Exception as exc:  # pragma: no cover - 仅影响展示
        info["decode_error"] = scrub(exc)
    return info


def _cert_der(cert: Any) -> bytes:
    if isinstance(cert, (bytes, bytearray)):
        return bytes(cert)
    # Python 3.13 起可能是 ssl.Certificate
    if hasattr(cert, "public_bytes"):
        return cert.public_bytes()  # type: ignore[no-any-return]
    raise TypeError(f"unsupported cert type: {type(cert)!r}")


def _tcp_connect(host: str, port: int, timeout: float) -> Tuple[socket.socket, float, float, List[str]]:
    t0 = time.perf_counter()
    infos = socket.getaddrinfo(host, port, type=socket.SOCK_STREAM)
    t1 = time.perf_counter()
    ips = []
    last_err: Optional[OSError] = None
    sock: Optional[socket.socket] = None
    for family, socktype, proto, _, addr in infos:
        ips.append(str(addr[0]))
        s = socket.socket(family, socktype, proto)
        s.settimeout(timeout)
        try:
            s.connect(addr)
            sock = s
            break
        except OSError as exc:
            last_err = exc
            s.close()
    t2 = time.perf_counter()
    if sock is None:
        raise last_err or OSError(f"cannot connect to {host}:{port}")
    return sock, (t1 - t0) * 1000.0, (t2 - t1) * 1000.0, ips


def inspect_tls(host: str, port: int, timeout: float = 10.0, out_dir: Optional[Path] = None) -> Dict[str, Any]:
    """用系统默认信任库校验 api.deepseek.com 并打印实际证书链 / 根 CA。"""
    ctx = ssl.create_default_context()
    sock, dns_ms, tcp_ms, ips = _tcp_connect(host, port, timeout)
    t0 = time.perf_counter()
    try:
        ss = ctx.wrap_socket(sock, server_hostname=host)
    except Exception:
        sock.close()
        raise
    t1 = time.perf_counter()
    result: Dict[str, Any] = {
        "host": host,
        "port": port,
        "ips": ips,
        "dns_ms": round(dns_ms, 1),
        "tcp_ms": round(tcp_ms, 1),
        "tls_ms": ms(t1 - t0),
        "tls_version": ss.version(),
        "cipher": ss.cipher()[0],
        "alpn": ss.selected_alpn_protocol(),
    }
    try:
        try:
            chain_raw = ss.get_verified_chain()
        except AttributeError:  # Python < 3.10
            chain_raw = None
        if not chain_raw:
            leaf = ss.getpeercert(binary_form=True)
            chain_raw = [leaf] if leaf else []
        chain = [_decode_cert_der(_cert_der(c)) for c in chain_raw]
        result["chain"] = chain
        if chain:
            root = chain[-1]
            result["root"] = {
                "subject": root.get("subject"),
                "sha256": root.get("sha256"),
                "valid_from": root.get("valid_from"),
                "valid_to": root.get("valid_to"),
            }
            root_pem = ssl.DER_cert_to_PEM_cert(_cert_der(chain_raw[-1]))
            result["root_pem_bytes"] = len(root_pem.encode("ascii"))
            if out_dir is not None:
                out_dir.mkdir(parents=True, exist_ok=True)
                root_path = out_dir / "root_ca.pem"
                root_path.write_text(root_pem, encoding="ascii")
                result["root_pem_path"] = str(root_path)
    finally:
        ss.close()
    return result


def print_tls(info: Dict[str, Any]) -> None:
    section("TLS / 根证书（系统信任库校验通过）")
    kv("host", f"{info['host']}:{info['port']}  ip={','.join(info['ips'])}")
    kv("dns / tcp / tls(ms)", f"{info['dns_ms']} / {info['tcp_ms']} / {info['tls_ms']}")
    kv("TLS / cipher", f"{info['tls_version']} / {info['cipher']}")
    kv("ALPN", info.get("alpn") or "(none)")
    for i, c in enumerate(info.get("chain", [])):
        subj = c.get("subject", {})
        iss = c.get("issuer", {})
        label = "leaf" if i == 0 else ("root" if i == len(info["chain"]) - 1 else f"intermediate[{i}]")
        kv(f"cert[{i}] {label}", f"CN={subj.get('commonName')} | issuer={iss.get('commonName')}")
        kv("  sha256", c.get("sha256"))
        kv("  validity", f"{c.get('valid_from')} -> {c.get('valid_to')}")
    root = info.get("root", {})
    subj = root.get("subject") or {}
    kv(">> 固定根 CA", f"CN={subj.get('commonName')} | org={subj.get('organizationName')} ({subj.get('countryName')})")
    kv("   根 CA SHA-256", root.get("sha256"))
    if info.get("root_pem_path"):
        kv("   已保存", info["root_pem_path"])


class HttpClient:
    """基于 http.client 的最小 HTTPS 客户端：分阶段计时 + 流式 read1。"""

    def __init__(self, base_url: str, timeout: float = 60.0):
        u = urlsplit(base_url)
        if u.scheme != "https":
            die("base_url 必须是 https://（不能关闭 TLS 校验）")
        self.host = u.hostname or "api.deepseek.com"
        self.port = u.port or 443
        self.prefix = u.path.rstrip("/")
        self.timeout = timeout
        self.ctx = ssl.create_default_context()
        self.host_header = self.host if self.port == 443 else f"{self.host}:{self.port}"

    def open(
        self,
        method: str,
        path: str,
        *,
        body: Optional[bytes] = None,
        headers: Optional[Dict[str, str]] = None,
        timeout: Optional[float] = None,
    ) -> Tuple[http.client.HTTPConnection, http.client.HTTPResponse, Dict[str, Any]]:
        tmo = timeout or self.timeout
        sock, dns_ms, tcp_ms, _ = _tcp_connect(self.host, self.port, tmo)
        t_tls0 = time.perf_counter()
        try:
            ss = self.ctx.wrap_socket(sock, server_hostname=self.host)
        except Exception:
            sock.close()
            raise
        tls_ms = (time.perf_counter() - t_tls0) * 1000.0

        conn = http.client.HTTPConnection(self.host, self.port, timeout=tmo)
        conn.sock = ss
        hdrs = {
            "Host": self.host_header,
            "User-Agent": USER_AGENT,
            "Accept": "*/*",
            "Accept-Encoding": "identity",
        }
        if body is not None:
            hdrs["Content-Length"] = str(len(body))
        if headers:
            hdrs.update(headers)
        t_start = time.perf_counter()
        conn.request(method, self.prefix + path, body=body, headers=hdrs)
        t_sent = time.perf_counter()
        try:
            resp = conn.getresponse()
        except Exception:
            conn.close()
            raise
        t_headers = time.perf_counter()
        meta = {
            "dns_ms": round(dns_ms, 1),
            "tcp_ms": round(tcp_ms, 1),
            "tls_ms": round(tls_ms, 1),
            "headers_ms": ms(t_headers - t_start),
            "request_sent_ms": ms(t_sent - t_start),
            "t_start": t_start,
            "t_sent": t_sent,
            "t_headers": t_headers,
        }
        return conn, resp, meta


def iter_stream(resp: http.client.HTTPResponse, chunk_size: int = 4096) -> Iterable[bytes]:
    """增量读取响应体：read1 有多少读多少，不阻塞凑满 chunk_size。"""
    while True:
        chunk = resp.read1(chunk_size) if hasattr(resp, "read1") else resp.read(chunk_size)
        if not chunk:
            return
        yield chunk


def response_error_summary(resp: http.client.HTTPResponse, body: bytes) -> Dict[str, Any]:
    """解析 DeepSeek 错误包（{"error":{message,type,param,code}}）。"""
    out: Dict[str, Any] = {
        "status": resp.status,
        "reason": resp.reason,
        "content_type": resp.getheader("Content-Type"),
        "trace_id": resp.getheader("x-ds-trace-id"),
    }
    text = body.decode("utf-8", errors="replace")
    out["raw"] = scrub(text[:800])
    try:
        parsed = json.loads(text)
    except Exception:
        parsed = None
    if isinstance(parsed, dict):
        err = parsed.get("error")
        if isinstance(err, dict):
            out["error"] = {k: err.get(k) for k in ("message", "type", "param", "code") if k in err}
            out["error"]["message"] = scrub(out["error"].get("message"))
    return out


def short_error(err: Optional[Dict[str, Any]]) -> str:
    if not err:
        return "unknown error"
    if "status" not in err:
        return scrub(json.dumps(err, ensure_ascii=False))
    inner = err.get("error") or {}
    msg = inner.get("message") or err.get("raw") or ""
    return scrub(f"HTTP {err['status']} {inner.get('code') or inner.get('type') or ''}: {msg[:200]}")


def print_http_failure(summary: Dict[str, Any]) -> None:
    print(f"  HTTP {summary['status']} {summary.get('reason')}  trace={summary.get('trace_id')}")
    err = summary.get("error")
    if err:
        kv("error.message", err.get("message"))
        kv("error.type/code", f"{err.get('type')} / {err.get('code')}")
    else:
        kv("body", summary.get("raw"))


# --------------------------------------------------------------------------- #
# 音频小工具
# --------------------------------------------------------------------------- #
def pcm16_samples(pcm: bytes) -> array.array:
    arr = array.array("h")
    arr.frombytes(pcm[: len(pcm) - (len(pcm) % 2)])
    if sys.byteorder != "little":
        arr.byteswap()
    return arr


def pcm16_to_bytes(arr: array.array) -> bytes:
    if sys.byteorder != "little":
        arr = array.array("h", arr)
        arr.byteswap()
    return arr.tobytes()


def analyze_pcm(pcm: bytes, rate: int = TTS_SAMPLE_RATE) -> Dict[str, Any]:
    arr = pcm16_samples(pcm)
    n = len(arr)
    info: Dict[str, Any] = {
        "bytes": len(pcm),
        "even_length": len(pcm) % 2 == 0,
        "bytes_per_sec": rate * 2,
        "duration_ms": round(n / rate * 1000.0, 1) if rate else None,
    }
    if not n:
        return info
    peak = 0
    sq = 0
    total = 0
    for x in arr:
        total += x
        if x > peak:
            peak = x
        elif -x > peak:
            peak = -x
        sq += x * x
    rms = math.sqrt(sq / n)
    dc = total / n

    def dbfs(v: float) -> Optional[float]:
        return round(20.0 * math.log10(v / 32768.0), 2) if v > 0 else None

    info.update(
        {
            "peak": peak,
            "peak_dbfs": dbfs(float(peak)),
            "rms": round(rms, 1),
            "rms_dbfs": dbfs(rms),
            "dc_offset": round(dc, 2),
            "clipped_samples": sum(1 for x in arr if x >= 32767 or x <= -32768),
        }
    )
    return info


def write_wav(path: Path, pcm: bytes, rate: int, channels: int = 1) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(channels)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)


def wav_to_pcm16(path: Path) -> Tuple[bytes, int, int]:
    """读取 16-bit PCM WAV，返回 (pcm, rate, channels)。"""
    with wave.open(str(path), "rb") as w:
        if w.getsampwidth() != 2:
            die(f"{path} 不是 16-bit PCM WAV（sampwidth={w.getsampwidth()}）")
        channels = w.getnchannels()
        rate = w.getframerate()
        pcm = w.readframes(w.getnframes())
    if channels == 2:  # ASR 只识别左声道；本地保留左声道便于核对
        arr = pcm16_samples(pcm)
        pcm = pcm16_to_bytes(arr[0::2])
        channels = 1
    return pcm, rate, channels


def resample_pcm16(pcm: bytes, src_rate: int, dst_rate: int) -> bytes:
    """线性插值重采样（仅用于把 24 kHz TTS 拼成 ASR 测试输入）。"""
    src = pcm16_samples(pcm)
    if not src or src_rate == dst_rate:
        return pcm
    n_in = len(src)
    n_out = max(1, int(round(n_in * dst_rate / src_rate)))
    ratio = src_rate / dst_rate
    out = array.array("h", bytes(2 * n_out))
    for i in range(n_out):
        pos = i * ratio
        i0 = int(pos)
        if i0 >= n_in - 1:
            out[i] = src[n_in - 1]
        else:
            frac = pos - i0
            v = src[i0] * (1.0 - frac) + src[i0 + 1] * frac
            out[i] = max(-32768, min(32767, int(round(v))))
    return pcm16_to_bytes(out)


def pcm_to_wav_bytes(pcm: bytes, rate: int) -> bytes:
    buf = io.BytesIO()
    with wave.open(buf, "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(rate)
        w.writeframes(pcm)
    return buf.getvalue()


def build_multipart_file(field: str, filename: str, content_type: str, data: bytes) -> Tuple[bytes, str]:
    boundary = "----storybox" + uuid.uuid4().hex
    head = (
        f"--{boundary}\r\n"
        f'Content-Disposition: form-data; name="{field}"; filename="{filename}"\r\n'
        f"Content-Type: {content_type}\r\n\r\n"
    ).encode("utf-8")
    tail = f"\r\n--{boundary}--\r\n".encode("utf-8")
    return head + data + tail, f"multipart/form-data; boundary={boundary}"


# --------------------------------------------------------------------------- #
# 三个接口
# --------------------------------------------------------------------------- #
def api_asr(
    client: HttpClient,
    key: str,
    wav_bytes: bytes,
    filename: str,
    out_dir: Path,
    timeout: float = 20.0,
) -> Dict[str, Any]:
    """POST /v1/tools/asr  multipart: file=speech.wav"""
    body, content_type = build_multipart_file("file", filename, "audio/wav", wav_bytes)
    t0 = time.perf_counter()
    conn, resp, meta = client.open(
        "POST",
        "/v1/tools/asr",
        body=body,
        headers={"Authorization": f"Bearer {key}", "Content-Type": content_type, "Accept": "application/json"},
        timeout=timeout,
    )
    try:
        raw = resp.read()
        total_ms = ms(time.perf_counter() - t0)
    finally:
        conn.close()
    result: Dict[str, Any] = {
        "endpoint": "POST /v1/tools/asr",
        "upload_bytes": len(wav_bytes),
        "request_body_bytes": len(body),
        "headers_ms": meta["headers_ms"],
        "total_ms": total_ms,
        "dns_ms": meta["dns_ms"],
        "tcp_ms": meta["tcp_ms"],
        "tls_ms": meta["tls_ms"],
        "upload_ms_per_ms": None,
    }
    if resp.status != 200:
        result["error"] = response_error_summary(resp, raw)
        return result
    parsed = json.loads(raw.decode("utf-8"))
    result.update(
        {
            "status": resp.status,
            "content_type": resp.getheader("Content-Type"),
            "response": {
                "request_id": parsed.get("request_id"),
                "text": parsed.get("text"),
                "duration_ms": parsed.get("duration_ms"),
            },
        }
    )
    return result


def split_first_sentence(text: str) -> str:
    for i, ch in enumerate(text):
        if ch in "。！？!?；;\n":
            return text[: i + 1].strip()
    return text.strip()


def api_llm_stream(
    client: HttpClient,
    key: str,
    messages: List[Dict[str, str]],
    *,
    model: str = DEFAULT_MODEL,
    max_tokens: int = 200,
    thinking: str = "disabled",
    safety_check: str = "low",
    stream: bool = True,
    timeout: float = 30.0,
    extra: Optional[Dict[str, Any]] = None,
) -> Dict[str, Any]:
    """POST /chat/completions。默认 stream=true + 关 thinking。"""
    payload: Dict[str, Any] = {
        "model": model,
        "messages": messages,
        "stream": stream,
        "max_tokens": max_tokens,
        "thinking": {"type": thinking},
    }
    if safety_check in ("low", "high"):
        payload["safety_check"] = {"level": safety_check}
    if extra:
        payload.update(extra)
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    result: Dict[str, Any] = {
        "endpoint": "POST /chat/completions",
        "request": {k: v for k, v in payload.items() if k != "messages"},
        "body_bytes": len(body),
    }
    conn, resp, meta = client.open(
        "POST",
        "/chat/completions",
        body=body,
        headers={
            "Authorization": f"Bearer {key}",
            "Content-Type": "application/json",
            "Accept": "text/event-stream" if stream else "application/json",
        },
        timeout=timeout,
    )
    try:
        result.update(
            {
                "status": resp.status,
                "reason": resp.reason,
                "content_type": resp.getheader("Content-Type"),
                "trace_id": resp.getheader("x-ds-trace-id"),
                "dns_ms": meta["dns_ms"],
                "tcp_ms": meta["tcp_ms"],
                "tls_ms": meta["tls_ms"],
                "headers_ms": meta["headers_ms"],
            }
        )
        if resp.status != 200:
            result["error"] = response_error_summary(resp, resp.read())
            return result
        if not stream:
            raw = resp.read()
            parsed = json.loads(raw.decode("utf-8"))
            result["total_ms"] = ms(time.perf_counter() - meta["t_sent"])
            choice = (parsed.get("choices") or [{}])[0]
            msg = choice.get("message") or {}
            result["content"] = msg.get("content") or ""
            result["reasoning_content_chars"] = len(msg.get("reasoning_content") or "")
            result["finish_reason"] = choice.get("finish_reason")
            result["usage"] = parsed.get("usage")
            result["first_content_ms"] = result["total_ms"]
            return result

        buf = b""
        content_parts: List[str] = []
        reasoning_chars = 0
        first_event_ms: Optional[float] = None
        first_content_ms: Optional[float] = None
        last_chunk_t = time.perf_counter()
        max_gap_ms = 0.0
        sse_events = 0
        usage: Optional[Dict[str, Any]] = None
        finish_reason: Optional[str] = None
        done = False
        for chunk in iter_stream(resp, 2048):
            t_chunk = time.perf_counter()
            gap = ms(t_chunk - last_chunk_t)
            if gap > max_gap_ms:
                max_gap_ms = gap
            last_chunk_t = t_chunk
            buf += chunk
            while b"\n" in buf:
                line, buf = buf.split(b"\n", 1)
                line = line.strip()
                if not line:
                    continue
                if line.startswith(b":"):
                    continue
                if not line.startswith(b"data:"):
                    continue
                data = line[5:].strip()
                if data == b"[DONE]":
                    done = True
                    continue
                if first_event_ms is None:
                    first_event_ms = ms(t_chunk - meta["t_sent"])
                try:
                    evt = json.loads(data.decode("utf-8"))
                except Exception:
                    continue
                sse_events += 1
                if evt.get("usage"):
                    usage = evt["usage"]
                for ch in evt.get("choices") or []:
                    delta = ch.get("delta") or {}
                    piece = delta.get("content")
                    rc = delta.get("reasoning_content")
                    if rc:
                        reasoning_chars += len(rc)
                    if piece:
                        if first_content_ms is None:
                            first_content_ms = ms(t_chunk - meta["t_sent"])
                        content_parts.append(piece)
                    if ch.get("finish_reason"):
                        finish_reason = ch["finish_reason"]
        result.update(
            {
                "stream": True,
                "first_event_ms": first_event_ms,
                "first_content_ms": first_content_ms,
                "total_ms": ms(time.perf_counter() - meta["t_sent"]),
                "chunk_gap_max_ms": round(max_gap_ms, 1),
                "sse_events": sse_events,
                "done_marker": done,
                "content": "".join(content_parts),
                "reasoning_content_chars": reasoning_chars,
                "finish_reason": finish_reason,
                "usage": usage,
            }
        )
        return result
    finally:
        conn.close()


def api_tts(
    client: HttpClient,
    key: str,
    text: str,
    *,
    voice_id: str = "stella",
    fmt: str = "pcm",
    filter_markdown: bool = True,
    timeout: float = 60.0,
    save_stem: Optional[Path] = None,
) -> Dict[str, Any]:
    """POST /v1/tools/tts  JSON {text, voice_id, format}; format=pcm 时响应体为裸 PCM 流。"""
    payload = {"text": text, "voice_id": voice_id, "format": fmt, "filter_markdown": filter_markdown}
    body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
    result: Dict[str, Any] = {"endpoint": "POST /v1/tools/tts", "request": payload, "body_bytes": len(body)}
    if len(body) > 64 * 1024:
        result["error"] = {"local": "request body > 64 KiB"}
        return result
    conn, resp, meta = client.open(
        "POST",
        "/v1/tools/tts",
        body=body,
        headers={
            "Authorization": f"Bearer {key}",
            "Content-Type": "application/json",
            "Accept": "audio/pcm" if fmt == "pcm" else "audio/wav",
        },
        timeout=timeout,
    )
    try:
        result.update(
            {
                "status": resp.status,
                "reason": resp.reason,
                "content_type": resp.getheader("Content-Type"),
                "content_length": resp.getheader("Content-Length"),
                "transfer_encoding": resp.getheader("Transfer-Encoding"),
                "trace_id": resp.getheader("x-ds-trace-id"),
                "dns_ms": meta["dns_ms"],
                "tcp_ms": meta["tcp_ms"],
                "tls_ms": meta["tls_ms"],
                "headers_ms": meta["headers_ms"],
            }
        )
        if resp.status != 200:
            result["error"] = response_error_summary(resp, resp.read())
            return result

        chunks: List[Tuple[float, int]] = []
        data = bytearray()
        t_first = None
        t_last = time.perf_counter()
        for chunk in iter_stream(resp, 4096):
            t_now = time.perf_counter()
            if t_first is None:
                t_first = t_now
            chunks.append((ms(t_now - meta["t_sent"]), len(chunk)))
            data.extend(chunk)
            t_last = t_now
        total_ms = ms(time.perf_counter() - meta["t_sent"])
        pcm = bytes(data)
        result.update(
            {
                "first_byte_ms": chunks[0][0] if chunks else None,
                "total_ms": total_ms,
                "stream_span_ms": round(ms(t_last - t_first), 1) if t_first else 0.0,
                "chunks": len(chunks),
                "first_chunk_bytes": chunks[0][1] if chunks else 0,
                "chunk_sizes": [c[1] for c in chunks[:12]],
                "chunk_times_ms": [c[0] for c in chunks[:12]],
                "incremental_read": len(chunks) > 1,
                "content_length_matches": (
                    str(len(pcm)) == result["content_length"] if result["content_length"] else None
                ),
            }
        )
        if fmt == "pcm":
            result["pcm"] = analyze_pcm(pcm, TTS_SAMPLE_RATE)
            result["inferred_format"] = "s16le mono 24000 Hz（官方约定；由长度/时长/能量合理性验证）"
            if save_stem is not None:
                save_stem.parent.mkdir(parents=True, exist_ok=True)
                save_stem.with_suffix(".pcm").write_bytes(pcm)
                write_wav(save_stem.with_suffix(".wav"), pcm, TTS_SAMPLE_RATE)
                result["saved"] = [str(save_stem.with_suffix(".pcm")), str(save_stem.with_suffix(".wav"))]
        else:
            result["wav_bytes"] = len(pcm)
            if save_stem is not None:
                save_stem.parent.mkdir(parents=True, exist_ok=True)
                save_stem.with_suffix(".wav").write_bytes(pcm)
                result["saved"] = [str(save_stem.with_suffix(".wav"))]
        return result
    finally:
        conn.close()


# --------------------------------------------------------------------------- #
# 成本与计费
# --------------------------------------------------------------------------- #
def is_cjk(ch: str) -> bool:
    o = ord(ch)
    return (
        0x4E00 <= o <= 0x9FFF
        or 0x3400 <= o <= 0x4DBF
        or 0xF900 <= o <= 0xFAFF
        or 0x20000 <= o <= 0x2A6DF
    )


def tts_billed_chars(text: str) -> int:
    """官方口径：汉字算 2 个计费字符，英文字母/数字/空格等算 1 个（标点按 1 个近似）。"""
    return sum(2 if is_cjk(ch) else 1 for ch in text)


def is_peak_utc(dt: Optional[_dt.datetime] = None) -> bool:
    """DeepSeek 峰时：UTC 周一至周五 01:00-04:00 与 06:00-10:00（不含中国法定节假日，此处未判定节假日）。"""
    dt = dt or _dt.datetime.now(_dt.timezone.utc)
    if dt.weekday() >= 5:
        return False
    return (1 <= dt.hour < 4) or (6 <= dt.hour < 10)


def llm_cost_usd(usage: Optional[Dict[str, Any]], peak: bool) -> float:
    if not usage:
        return 0.0
    hit = usage.get("prompt_cache_hit_tokens")
    miss = usage.get("prompt_cache_miss_tokens")
    prompt = usage.get("prompt_tokens", 0) or 0
    if hit is None:
        hit = ((usage.get("prompt_tokens_details") or {}).get("cached_tokens")) or 0
    if miss is None:
        miss = max(prompt - hit, 0)
    out = usage.get("completion_tokens", 0) or 0
    hit_rate = 0.006 if peak else 0.003
    miss_rate = 0.30 if peak else 0.15
    out_rate = 1.2 if peak else 0.6
    return hit / 1e6 * hit_rate + miss / 1e6 * miss_rate + out / 1e6 * out_rate


def speech_cost(audio_seconds: float, tts_chars: int, discounted: bool = True) -> Dict[str, float]:
    """官方语音计费：ASR 按秒向上取整；TTS 按计费字符。同时给出 USD 与 CNY 口径。"""
    billed_sec = math.ceil(max(audio_seconds, 0.0))
    asr_usd = billed_sec / 3600.0 * (0.058 if discounted else 0.116)
    tts_usd = tts_chars / 10000.0 * (0.225 if discounted else 0.45)
    asr_cny = billed_sec / 3600.0 * (0.39 if discounted else 0.78)
    tts_cny = tts_chars / 10000.0 * (1.5 if discounted else 3.0)
    return {
        "asr_billed_sec": billed_sec,
        "tts_billed_chars": tts_chars,
        "speech_usd": asr_usd + tts_usd,
        "speech_cny": asr_cny + tts_cny,
        "asr_usd": asr_usd,
        "tts_usd": tts_usd,
    }


# --------------------------------------------------------------------------- #
# 各子命令
# --------------------------------------------------------------------------- #
def cmd_ca(args: argparse.Namespace) -> int:
    u = urlsplit(args.base_url)
    out_dir = Path(args.out_dir)
    info = inspect_tls(u.hostname or "api.deepseek.com", u.port or 443, timeout=10.0, out_dir=out_dir)
    print_tls(info)
    write_json(resolve_json_path(args, "ca"), {"checked_at": now_iso(), **info})
    return 0


def _tts_synth_wav_input(
    client: HttpClient, key: str, out_dir: Path, voice: str = "stella"
) -> Tuple[Path, bytes, Dict[str, Any]]:
    """生成 16 kHz 单声道 WAV 作为 ASR 输入（TTS→重采样；真机验证时请用 --wav 传录音）。"""
    text = "为什么天空是蓝色的？"
    tts = api_tts(client, key, text, voice_id=voice, fmt="pcm", save_stem=out_dir / "asr_synth_24k")
    if tts.get("error") or tts.get("status") != 200:
        die(f"生成 ASR 测试音频失败: {short_error(tts.get('error'))}")
    pcm24 = Path(out_dir / "asr_synth_24k.pcm").read_bytes()
    pcm16 = resample_pcm16(pcm24, TTS_SAMPLE_RATE, ASR_SAMPLE_RATE)
    wav_path = out_dir / "asr_synth_16k.wav"
    write_wav(wav_path, pcm16, ASR_SAMPLE_RATE)
    return wav_path, pcm16_to_wav_bytes(pcm16, ASR_SAMPLE_RATE), {
        "source": "tts_resample",
        "tts_text": text,
        "tts_voice": voice,
        "wav": str(wav_path),
        "tts_first_byte_ms": tts.get("first_byte_ms"),
    }


def cmd_asr(args: argparse.Namespace) -> int:
    key = require_api_key()
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    client = HttpClient(args.base_url, timeout=args.timeout)
    if args.wav:
        wav_path = Path(args.wav)
        if not wav_path.exists():
            die(f"WAV 不存在: {wav_path}")
        pcm, rate, channels = wav_to_pcm16(wav_path)
        wav_bytes = pcm_to_wav_bytes(pcm, rate)
        prep = {"source": "file", "wav": str(wav_path), "rate": rate, "channels": channels}
    else:
        wav_path, wav_bytes, prep = _tts_synth_wav_input(client, key, out_dir)
        with wave.open(str(wav_path), "rb") as w:
            prep.update({"rate": w.getframerate(), "channels": w.getnchannels()})
    section("ASR  POST /v1/tools/asr")
    kv("输入 WAV", f"{prep['wav']} ({prep.get('rate')} Hz, {prep.get('channels')} ch, {len(wav_bytes)} B)")
    res = api_asr(client, key, wav_bytes, wav_path.name, out_dir)
    res["input"] = prep
    if res.get("error") or res.get("status") != 200:
        print_http_failure(res["error"])
        write_json(resolve_json_path(args, "asr"), {"checked_at": now_iso(), **res})
        return 1
    kv("text", res["response"]["text"])
    kv("duration_ms", res["response"]["duration_ms"])
    kv("headers / total(ms)", f"{res['headers_ms']} / {res['total_ms']}")
    kv("连接耗时(ms)", f"dns={res['dns_ms']} tcp={res['tcp_ms']} tls={res['tls_ms']}")
    if prep.get("tts_text"):
        ratio = difflib.SequenceMatcher(None, prep["tts_text"], res["response"]["text"] or "").ratio()
        res["text_similarity_vs_tts_input"] = round(ratio, 3)
        kv("与合成文本相似度", f"{ratio:.2f}（TTS→重采样→ASR 往返，仅供格式验证）")
    res["cost"] = speech_cost((res["response"].get("duration_ms") or 0) / 1000.0, 0)
    write_json(resolve_json_path(args, "asr"), {"checked_at": now_iso(), **res})
    return 0


def _default_messages(question: str) -> List[Dict[str, str]]:
    return [
        {"role": "system", "content": SYSTEM_PROMPT},
        {"role": "user", "content": question},
    ]


def _print_llm(res: Dict[str, Any]) -> None:
    if res.get("error") or res.get("status") != 200:
        print_http_failure(res.get("error", {}))
        return
    kv("content", res.get("content"))
    kv("finish_reason", res.get("finish_reason"))
    if res.get("stream"):
        kv("headers_ms (含TLS后)", res.get("headers_ms"))
        kv("first_event_ms", res.get("first_event_ms"))
        kv("first_content_ms(首字)", res.get("first_content_ms"))
        kv("total_ms", res.get("total_ms"))
        kv("SSE events / [DONE]", f"{res.get('sse_events')} / {res.get('done_marker')}（Content-Type={res.get('content_type')}）")
    else:
        kv("total_ms", res.get("total_ms"))
    kv("reasoning_content_chars", res.get("reasoning_content_chars"))
    kv("usage", json.dumps(res.get("usage"), ensure_ascii=False))


def cmd_llm(args: argparse.Namespace) -> int:
    key = require_api_key()
    client = HttpClient(args.base_url, timeout=args.timeout)
    section("LLM  POST /chat/completions (stream=true, thinking=disabled)")
    question = args.question or "月亮为什么会变弯？"
    res = api_llm_stream(
        client,
        key,
        _default_messages(question),
        model=args.model,
        max_tokens=args.max_tokens,
        safety_check=args.safety_check,
        timeout=float(args.timeout),
    )
    res["question"] = question
    _print_llm(res)
    if res.get("status") == 200:
        peak = is_peak_utc()
        res["is_peak_utc"] = peak
        res["llm_cost_usd"] = llm_cost_usd(res.get("usage"), peak)
        kv("llm_cost_usd", f"{res['llm_cost_usd']:.6f}（{'峰时' if peak else '谷时'}价，deepseek-flash）")
    write_json(resolve_json_path(args, "llm"), {"checked_at": now_iso(), **res})
    return 0 if res.get("status") == 200 else 1


def cmd_thinking(args: argparse.Namespace) -> int:
    """实测关闭 thinking 的请求字段：对比官方写法、等价写法、默认(开) 与错误字段。"""
    key = require_api_key()
    client = HttpClient(args.base_url, timeout=args.timeout)
    section("thinking 关闭字段实测（同一问题对比）")
    question = args.question or "1+1等于几？只回答数字。"
    candidates: List[Tuple[str, Dict[str, Any]]] = [
        ("thinking:{type:disabled}(官方)", {"thinking": {"type": "disabled"}}),
        ("reasoning_effort:none", {"thinking": None, "reasoning_effort": "none"}),
        ("默认(开启 thinking)", {"thinking": None}),
        ("enable_thinking:false(非官方字段)", {"thinking": None, "enable_thinking": False}),
    ]
    rows = []
    for label, override in candidates:
        # 直接构造 payload，精确控制是否发送 thinking 字段（None 表示省略该字段）
        payload: Dict[str, Any] = {
            "model": args.model,
            "messages": _default_messages(question),
            "stream": True,
            "max_tokens": 64,
        }
        for k, v in override.items():
            if v is not None:
                payload[k] = v
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        conn, resp, meta = client.open(
            "POST",
            "/chat/completions",
            body=body,
            headers={
                "Authorization": f"Bearer {key}",
                "Content-Type": "application/json",
                "Accept": "text/event-stream",
            },
            timeout=float(args.timeout),
        )
        row: Dict[str, Any] = {"label": label, "request_fields": {k: payload[k] for k in payload if k not in ("messages", "model")}}
        try:
            row["status"] = resp.status
            if resp.status != 200:
                row["error"] = response_error_summary(resp, resp.read())
            else:
                buf = b""
                content: List[str] = []
                reasoning = 0
                first_content = None
                usage = None
                finish = None
                for chunk in iter_stream(resp, 2048):
                    t_chunk = time.perf_counter()
                    buf += chunk
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        line = line.strip()
                        if not line.startswith(b"data:"):
                            continue
                        data = line[5:].strip()
                        if data == b"[DONE]":
                            continue
                        try:
                            evt = json.loads(data.decode("utf-8"))
                        except Exception:
                            continue
                        if evt.get("usage"):
                            usage = evt["usage"]
                        for ch in evt.get("choices") or []:
                            d = ch.get("delta") or {}
                            if d.get("reasoning_content"):
                                reasoning += len(d["reasoning_content"])
                            if d.get("content"):
                                if first_content is None:
                                    first_content = ms(t_chunk - meta["t_sent"])
                                content.append(d["content"])
                            if ch.get("finish_reason"):
                                finish = ch["finish_reason"]
                row.update(
                    {
                        "reasoning_chars": reasoning,
                        "first_content_ms": first_content,
                        "total_ms": ms(time.perf_counter() - meta["t_sent"]),
                        "finish_reason": finish,
                        "content": "".join(content),
                        "reasoning_tokens": (
                            ((usage or {}).get("completion_tokens_details") or {}).get("reasoning_tokens")
                        ),
                    }
                )
        finally:
            conn.close()
        rows.append(row)
        if row.get("status") == 200:
            print(
                f"  [{label}] 200 reasoning_chars={row['reasoning_chars']} "
                f"first_content_ms={row['first_content_ms']} total_ms={row['total_ms']} "
                f"content={scrub(row['content'])[:40]!r}"
            )
        else:
            err = row.get("error", {})
            print(f"  [{label}] HTTP {row.get('status')} {scrub((err.get('error') or {}).get('message', err.get('raw', '')))[:120]}")
    write_json(resolve_json_path(args, "thinking"), {"checked_at": now_iso(), "question": question, "rows": rows})
    return 0


def cmd_tts(args: argparse.Namespace) -> int:
    key = require_api_key()
    out_dir = Path(args.out_dir)
    client = HttpClient(args.base_url, timeout=args.timeout)
    section("TTS  POST /v1/tools/tts (format=pcm)")
    text = args.text or "你好，我是小安，很高兴和你聊天。"
    voices = [v.strip() for v in args.voices.split(",") if v.strip()]
    kv("text", f"{text}（计费字符≈{tts_billed_chars(text)}）")
    results = []
    any_fail = False
    for voice in voices:
        stem = out_dir / f"tts_{voice}_{stamp()}"
        res = api_tts(client, key, text, voice_id=voice, fmt="pcm", save_stem=stem, timeout=float(args.timeout))
        results.append(res)
        print(f"\n  -- voice_id={voice} --")
        if res.get("error") or res.get("status") != 200:
            any_fail = True
            print_http_failure(res["error"])
            continue
        kv("content_type", f"{res.get('content_type')} | Content-Length={res.get('content_length')} TE={res.get('transfer_encoding')}")
        kv("headers / first_byte(ms)", f"{res['headers_ms']} / {res['first_byte_ms']}")
        kv("total_ms / chunks", f"{res['total_ms']} / {res['chunks']}（首块 {res['first_chunk_bytes']} B，增量读取={res['incremental_read']}）")
        kv("chunk_times_ms(前12)", res.get("chunk_times_ms"))
        kv("PCM 分析", json.dumps(res.get("pcm"), ensure_ascii=False))
        kv("saved", res.get("saved"))
        res["cost"] = speech_cost(0.0, tts_billed_chars(text))
    write_json(resolve_json_path(args, "tts"), {"checked_at": now_iso(), "text": text, "results": results})
    return 1 if any_fail else 0


def cmd_prompts(args: argparse.Namespace) -> int:
    """合成 §6.9 固定提示音（24 kHz 16-bit 单声道 PCM + 试听 WAV）。"""
    key = require_api_key()
    out_dir = Path(args.out_dir) / "prompts"
    client = HttpClient(args.base_url, timeout=args.timeout)
    section("固定提示音合成（stella, 24 kHz 16-bit mono PCM）")
    manifest: List[Dict[str, Any]] = []
    any_fail = False
    for name, text in FIXED_PROMPTS.items():
        res = api_tts(client, key, text, voice_id=args.voice, fmt="pcm", save_stem=out_dir / name, timeout=float(args.timeout))
        if res.get("error") or res.get("status") != 200:
            any_fail = True
            print(f"  [{name}] 失败: {short_error(res.get('error'))}")
            continue
        pcm_path = out_dir / f"{name}.pcm"
        pcm = pcm_path.read_bytes()
        entry = {
            "name": name,
            "text": text,
            "voice_id": args.voice,
            "format": "s16le mono 24000 Hz",
            "bytes": len(pcm),
            "duration_ms": res.get("pcm", {}).get("duration_ms"),
            "sha256": hashlib.sha256(pcm).hexdigest(),
            "peak_dbfs": res.get("pcm", {}).get("peak_dbfs"),
            "first_byte_ms": res.get("first_byte_ms"),
        }
        manifest.append(entry)
        kv(name, f"{entry['duration_ms']} ms / {entry['bytes']} B / peak {entry['peak_dbfs']} dBFS / sha256 {entry['sha256'][:16]}…")
    manifest_path = out_dir / "prompt_manifest.json"
    write_json(manifest_path, {"generated_at": now_iso(), "items": manifest})
    write_json(resolve_json_path(args, "prompts"), {"checked_at": now_iso(), "items": manifest})
    return 1 if any_fail else 0


def cmd_errors(args: argparse.Namespace) -> int:
    """错误码/错误包实测：无 Key 也能跑未鉴权部分。"""
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    client = HttpClient(args.base_url, timeout=float(args.timeout))
    key = (os.environ.get("DEEPSEEK_API_KEY") or "").strip()
    if key:
        global _SCRUB_SECRET
        _SCRUB_SECRET = key
    section("错误码映射实测")
    kv("DEEPSEEK_API_KEY", "已设置（跑全量用例）" if key else "未设置（只跑未鉴权用例）")

    cases: List[Tuple[str, str, str, Optional[bytes], Dict[str, str], bool]] = []

    def add(label: str, method: str, path: str, body: Optional[bytes], headers: Dict[str, str], need_key: bool) -> None:
        cases.append((label, method, path, body, headers, need_key))

    json_h = {"Content-Type": "application/json", "Accept": "application/json"}
    # 未鉴权（不依赖 Key）
    add("chat 缺失 Authorization", "POST", "/chat/completions", b'{"model":"deepseek-flash","messages":[{"role":"user","content":"hi"}]}', json_h, False)
    add("asr 缺失 Authorization", "POST", "/v1/tools/asr", b"", {"Content-Type": "multipart/form-data; boundary=x"}, False)
    add("tts 缺失 Authorization", "POST", "/v1/tools/tts", b'{"text":"hi"}', json_h, False)
    add("错误 Key", "POST", "/chat/completions", b'{"model":"deepseek-flash","messages":[{"role":"user","content":"hi"}]}', {**json_h, "Authorization": "Bearer sk-invalid-probe-key"}, False)
    add("未知路径", "GET", "/v1/tools/nope", None, {"Accept": "application/json"}, False)
    if key:
        auth = {"Authorization": f"Bearer {key}"}
        add("chat 非法 JSON", "POST", "/chat/completions", b"{not-json", {**json_h, **auth}, True)
        add("chat stream_options 但 stream=false", "POST", "/chat/completions", b'{"model":"deepseek-flash","messages":[{"role":"user","content":"hi"}],"stream":false,"stream_options":{"include_usage":true}}', {**json_h, **auth}, True)
        add("chat 不存在的模型", "POST", "/chat/completions", b'{"model":"deepseek-nope","messages":[{"role":"user","content":"hi"}]}', {**json_h, **auth}, True)
        add("tts 空文本", "POST", "/v1/tools/tts", b'{"text":"","voice_id":"stella","format":"pcm"}', {**json_h, **auth}, True)
        add("tts 未知 voice_id", "POST", "/v1/tools/tts", b'{"text":"\\u4f60\\u597d","voice_id":"nope","format":"pcm"}', {**json_h, **auth}, True)
        add("asr 缺少 file 字段", "POST", "/v1/tools/asr", b"--x--\r\nContent-Disposition: form-data; name=\"other\"\r\n\r\n1\r\n--x-----\r\n", {"Content-Type": "multipart/form-data; boundary=x", **auth}, True)
        wav_bad, ctype = build_multipart_file("file", "bad.wav", "audio/wav", b"not a wav file at all" * 64)
        add("asr 非音频内容", "POST", "/v1/tools/asr", wav_bad, {"Content-Type": ctype, **auth}, True)

    results = []
    for label, method, path, body, headers, need_key in cases:
        if need_key and not key:
            results.append({"case": label, "skipped": "no DEEPSEEK_API_KEY"})
            print(f"  [skip] {label}（需 Key）")
            continue
        conn, resp, meta = client.open(method, path, body=body, headers=headers, timeout=float(args.timeout))
        try:
            raw = resp.read()
            summary = response_error_summary(resp, raw)
            summary["case"] = label
            summary["method"] = method
            summary["path"] = path
            summary["headers_ms"] = meta["headers_ms"]
            results.append(summary)
            err = summary.get("error") or {}
            msg = scrub((err.get("message") or summary.get("raw") or "").replace("\n", " ")[:140])
            print(f"  [{label}] -> {summary['status']} {summary.get('reason')} type={err.get('type')} code={err.get('code')} :: {msg}")
        finally:
            conn.close()
    write_json(resolve_json_path(args, "errors"), {"checked_at": now_iso(), "has_key": bool(key), "results": results})
    return 0


def cmd_all(args: argparse.Namespace) -> int:
    """一次跑通：TLS/根CA →（合成或上传）ASR → LLM(SSE) → TTS(stella+tide)。"""
    key = require_api_key()
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    summary: Dict[str, Any] = {"checked_at": now_iso(), "base_url": args.base_url, "model": args.model}
    u = urlsplit(args.base_url)

    # 1) TLS / 根 CA
    tls = inspect_tls(u.hostname or "api.deepseek.com", u.port or 443, timeout=10.0, out_dir=out_dir)
    print_tls(tls)
    summary["tls"] = tls

    client = HttpClient(args.base_url, timeout=float(args.timeout))

    # 2) ASR（不带 --wav 时，用 TTS 合成 16 kHz 单声道 WAV 代替录音）
    section("ASR  POST /v1/tools/asr")
    if args.wav:
        wav_path = Path(args.wav)
        if not wav_path.exists():
            die(f"WAV 不存在: {wav_path}")
        pcm, rate, channels = wav_to_pcm16(wav_path)
        wav_bytes = pcm_to_wav_bytes(pcm, rate)
        asr_input = {"source": "file", "wav": str(wav_path), "rate": rate, "channels": channels}
    else:
        wav_path, wav_bytes, asr_input = _tts_synth_wav_input(client, key, out_dir)
        with wave.open(str(wav_path), "rb") as w:
            asr_input.update({"rate": w.getframerate(), "channels": w.getnchannels()})
        kv("ASR 输入", f"无 --wav，已用 stella TTS 合成并重采样为 16 kHz 单声道：{wav_path.name}")
    asr = api_asr(client, key, wav_bytes, wav_path.name, out_dir)
    asr["input"] = asr_input
    if asr.get("error") or asr.get("status") != 200:
        print_http_failure(asr.get("error", {}))
        write_json(resolve_json_path(args, "all"), summary)
        return 1
    kv("text", asr["response"]["text"])
    kv("duration_ms", asr["response"]["duration_ms"])
    kv("headers / total(ms)", f"{asr['headers_ms']} / {asr['total_ms']}")
    summary["asr"] = asr
    question = asr["response"]["text"] or "月亮为什么会变弯？"

    # 3) LLM SSE
    section("LLM  POST /chat/completions (stream=true, thinking=disabled)")
    llm = api_llm_stream(
        client,
        key,
        _default_messages(question),
        model=args.model,
        max_tokens=args.max_tokens,
        safety_check=args.safety_check,
        timeout=float(args.timeout),
    )
    llm["question"] = question
    _print_llm(llm)
    if llm.get("status") == 200:
        peak = is_peak_utc()
        llm["is_peak_utc"] = peak
        llm["llm_cost_usd"] = llm_cost_usd(llm.get("usage"), peak)
        kv("llm_cost_usd", f"{llm['llm_cost_usd']:.6f}（{'峰时' if peak else '谷时'}价）")
    summary["llm"] = llm
    answer = llm.get("content") or "你好呀，我是小安。"

    # 4) TTS：stella / tide
    section("TTS  POST /v1/tools/tts (format=pcm)")
    voices = [v.strip() for v in args.voices.split(",") if v.strip()]
    tts_results = []
    for voice in voices:
        stem = out_dir / f"tts_reply_{voice}_{stamp()}"
        res = api_tts(client, key, answer, voice_id=voice, fmt="pcm", save_stem=stem, timeout=float(args.timeout))
        tts_results.append(res)
        print(f"\n  -- voice_id={voice} --")
        if res.get("error") or res.get("status") != 200:
            print_http_failure(res["error"])
            continue
        kv("content_type", f"{res.get('content_type')} | Content-Length={res.get('content_length')}")
        kv("headers / first_byte(ms)", f"{res['headers_ms']} / {res['first_byte_ms']}")
        kv("total_ms / chunks", f"{res['total_ms']} / {res['chunks']}（增量读取={res['incremental_read']}）")
        kv("PCM 分析", json.dumps(res.get("pcm"), ensure_ascii=False))
        kv("saved", res.get("saved"))
    summary["tts"] = tts_results

    # 5) 单轮成本估算
    if asr.get("status") == 200 and llm.get("status") == 200:
        peak = llm.get("is_peak_utc", is_peak_utc())
        speech = speech_cost((asr["response"].get("duration_ms") or 0) / 1000.0, tts_billed_chars(answer))
        total_tts = speech_cost(0.0, tts_billed_chars(answer))
        llm_usd = llm.get("llm_cost_usd", 0.0)
        cost = {
            "voice_round": {
                "asr_billed_sec": speech["asr_billed_sec"],
                "tts_billed_chars": total_tts["tts_billed_chars"],
                "speech_usd_discount": speech["speech_usd"],
                "speech_usd_list": speech_cost(
                    (asr["response"].get("duration_ms") or 0) / 1000.0, tts_billed_chars(answer), discounted=False
                )["speech_usd"],
                "speech_cny_discount": speech["speech_cny"],
                "llm_usd": llm_usd,
                "total_usd_discount": speech["speech_usd"] + llm_usd,
                "peak_utc": peak,
            }
        }
        summary["cost"] = cost
        section("单轮成本估算（ASR+LLM+TTS，TTS 只跑两遍试听但只计一遍）")
        kv("计费秒 / 计费字符", f"{speech['asr_billed_sec']} s / {total_tts['tts_billed_chars']} chars")
        kv("语音 USD（五折/刊例）", f"${speech['speech_usd']:.6f} / ${cost['voice_round']['speech_usd_list']:.6f}")
        kv("语音 CNY（五折）", f"¥{speech['speech_cny']:.6f}")
        kv("LLM USD", f"${llm_usd:.6f}（{'峰时' if peak else '谷时'}）")
        kv("单轮合计 USD", f"${cost['voice_round']['total_usd_discount']:.6f}")
    write_json(resolve_json_path(args, "all"), summary)
    return 0


def cmd_bench(args: argparse.Namespace) -> int:
    """5 个典型问题：逐题测 ASR → LLM 首字 → 首句 TTS 首字节，并算单轮成本。"""
    key = require_api_key()
    out_dir = Path(args.out_dir)
    out_dir.mkdir(parents=True, exist_ok=True)
    client = HttpClient(args.base_url, timeout=float(args.timeout))
    questions = BENCH_QUESTIONS
    if args.questions_file:
        questions = [q.strip() for q in Path(args.questions_file).read_text(encoding="utf-8").splitlines() if q.strip()]
    section(f"BENCH {len(questions)} 个典型问题（含 TTS 合成问题→16k→ASR→LLM→首句 TTS）")
    kv("结束构成", "说完→第一声 = asr_total + llm_first_content + tts_first_byte（不含 VAD/尾静音/真机录音与 PCM 缓冲）")
    rows: List[Dict[str, Any]] = []
    peak = is_peak_utc()
    for idx, question in enumerate(questions, 1):
        # 0) 合成问题音频（代替真机录音；不计入延迟指标，但单独记录）
        qtts = api_tts(client, key, question, voice_id=args.voice, fmt="pcm", save_stem=out_dir / f"bench_q{idx}_tts")
        row: Dict[str, Any] = {"index": idx, "question": question}
        if qtts.get("error") or qtts.get("status") != 200:
            row["error"] = qtts.get("error")
            rows.append(row)
            print(f"  [{idx}] 问题音频合成失败: {short_error(qtts.get('error'))}")
            continue
        pcm24 = (out_dir / f"bench_q{idx}_tts.pcm").read_bytes()
        pcm16 = resample_pcm16(pcm24, TTS_SAMPLE_RATE, ASR_SAMPLE_RATE)
        wav_bytes = pcm_to_wav_bytes(pcm16, ASR_SAMPLE_RATE)

        # 1) ASR
        asr = api_asr(client, key, wav_bytes, f"q{idx}.wav", out_dir)
        if asr.get("error") or asr.get("status") != 200:
            row["error"] = asr.get("error")
            rows.append(row)
            print(f"  [{idx}] ASR 失败: {short_error(asr.get('error'))}")
            continue
        heard = asr["response"].get("text") or ""
        audio_sec = (asr["response"].get("duration_ms") or 0) / 1000.0

        # 2) LLM
        llm = api_llm_stream(
            client,
            key,
            _default_messages(question),
            model=args.model,
            max_tokens=args.max_tokens,
            safety_check=args.safety_check,
            timeout=float(args.timeout),
        )
        if llm.get("error") or llm.get("status") != 200:
            row["error"] = llm.get("error")
            rows.append(row)
            print(f"  [{idx}] LLM 失败: {short_error(llm.get('error'))}")
            continue
        answer = llm.get("content") or ""
        first = split_first_sentence(answer) or answer

        # 3) 首句 TTS
        tts = api_tts(client, key, first, voice_id=args.voice, fmt="pcm", save_stem=out_dir / f"bench_q{idx}_reply")
        if tts.get("error") or tts.get("status") != 200:
            row["error"] = tts.get("error")
            rows.append(row)
            print(f"  [{idx}] TTS 失败: {short_error(tts.get('error'))}")
            continue

        llm_usd = llm_cost_usd(llm.get("usage"), peak)
        tts_chars = tts_billed_chars(first)
        speech = speech_cost(audio_sec, tts_chars)
        e2e = (asr["total_ms"] or 0) + (llm.get("first_content_ms") or 0) + (tts.get("first_byte_ms") or 0)
        row.update(
            {
                "asr_text": heard,
                "asr_text_similarity": round(difflib.SequenceMatcher(None, question, heard).ratio(), 3),
                "asr_audio_ms": asr["response"].get("duration_ms"),
                "asr_headers_ms": asr["headers_ms"],
                "asr_total_ms": asr["total_ms"],
                "llm_first_content_ms": llm.get("first_content_ms"),
                "llm_total_ms": llm.get("total_ms"),
                "llm_headers_ms": llm.get("headers_ms"),
                "llm_reasoning_chars": llm.get("reasoning_content_chars"),
                "llm_finish_reason": llm.get("finish_reason"),
                "answer": answer,
                "first_sentence": first,
                "tts_first_byte_ms": tts.get("first_byte_ms"),
                "tts_total_ms": tts.get("total_ms"),
                "tts_first_sentence_ms": tts.get("pcm", {}).get("duration_ms"),
                "e2e_after_speech_ms": round(e2e, 1),
                "asr_billed_sec": speech["asr_billed_sec"],
                "tts_billed_chars": tts_chars,
                "llm_usage": llm.get("usage"),
                "cost_usd_discount": round(speech["speech_usd"] + llm_usd, 6),
                "cost_cny_speech_discount": round(speech["speech_cny"], 6),
                "llm_usd": round(llm_usd, 6),
                "question": question,
            }
        )
        rows.append(row)
        print(
            f"  [{idx}] ASR {row['asr_total_ms']}ms (相似度 {row['asr_text_similarity']}) | "
            f"LLM 首字 {row['llm_first_content_ms']}ms 总 {row['llm_total_ms']}ms（reasoning={row['llm_reasoning_chars']}字） | "
            f"TTS 首字节 {row['tts_first_byte_ms']}ms 总 {row['tts_total_ms']}ms | "
            f"说完→第一声 {row['e2e_after_speech_ms']}ms | ${row['cost_usd_discount']:.5f}"
        )

    ok_rows = [r for r in rows if "error" not in r]
    summary: Dict[str, Any] = {
        "checked_at": now_iso(),
        "model": args.model,
        "voice": args.voice,
        "peak_utc": peak,
        "safety_check": args.safety_check,
        "rows": rows,
    }
    if ok_rows:
        def avg(key: str) -> Optional[float]:
            vals = [r[key] for r in ok_rows if isinstance(r.get(key), (int, float))]
            return round(sum(vals) / len(vals), 1) if vals else None

        stats = {
            "n_ok": len(ok_rows),
            "avg_asr_total_ms": avg("asr_total_ms"),
            "avg_llm_first_content_ms": avg("llm_first_content_ms"),
            "avg_llm_total_ms": avg("llm_total_ms"),
            "avg_tts_first_byte_ms": avg("tts_first_byte_ms"),
            "avg_e2e_after_speech_ms": avg("e2e_after_speech_ms"),
            "avg_cost_usd_discount": round(sum(r["cost_usd_discount"] for r in ok_rows) / len(ok_rows), 6),
            "total_cost_usd_discount": round(sum(r["cost_usd_discount"] for r in ok_rows), 6),
            "daily_10_rounds_usd": round(sum(r["cost_usd_discount"] for r in ok_rows) / len(ok_rows) * 10, 5),
            "daily_10_rounds_cny_speech_only": round(
                sum(r["cost_cny_speech_discount"] for r in ok_rows) / len(ok_rows) * 10, 5
            ),
        }
        summary["stats"] = stats
        section("BENCH 汇总")
        for k, v in stats.items():
            kv(k, v)
    write_json(resolve_json_path(args, "bench"), summary)
    return 0 if len(ok_rows) == len(rows) and rows else 1


# --------------------------------------------------------------------------- #
# CLI
# --------------------------------------------------------------------------- #
def build_parser() -> argparse.ArgumentParser:
    common = argparse.ArgumentParser(add_help=False)
    common.add_argument("--out-dir", default=str(DEFAULT_OUT_DIR), help="输出目录（默认 tools/out/voice-api）")
    common.add_argument("--json", dest="json_out", default=None, help="汇总 JSON 路径（默认写到 out-dir）")
    common.add_argument("--timeout", type=float, default=60.0, help="单请求超时秒数（TTS 合成可能较久）")
    common.add_argument("--base-url", default=os.environ.get("DEEPSEEK_BASE_URL", DEFAULT_BASE_URL))
    common.add_argument("--model", default=DEFAULT_MODEL)

    p = argparse.ArgumentParser(
        description="DeepSeek 语音链路探针（ASR / LLM SSE / TTS PCM）。Key 只读环境变量 DEEPSEEK_API_KEY。",
        parents=[common],
    )
    sub = p.add_subparsers(dest="cmd", required=True)

    sp = sub.add_parser("all", parents=[common], help="一次跑通 TLS → ASR → LLM → TTS（默认）")
    sp.add_argument("--wav", default=None, help="ASR 用 16 kHz 单声道 WAV；不给则用 stella TTS 合成代替")
    sp.add_argument("--voices", default="stella,tide", help="TTS 试听音色，逗号分隔")
    sp.add_argument("--max-tokens", type=int, default=200)
    sp.add_argument("--safety-check", choices=["default", "low", "high"], default="low")
    sp.set_defaults(func=cmd_all)

    sp = sub.add_parser("ca", parents=[common], help="只查 TLS 链与根 CA（不需要 Key）")
    sp.set_defaults(func=cmd_ca)

    sp = sub.add_parser("asr", parents=[common], help="ASR 单接口")
    sp.add_argument("--wav", default=None, help="16 kHz 单声道 WAV；不给则 TTS 合成一条再识别")
    sp.set_defaults(func=cmd_asr)

    sp = sub.add_parser("llm", parents=[common], help="LLM 流式单接口")
    sp.add_argument("--question", default=None)
    sp.add_argument("--max-tokens", type=int, default=200)
    sp.add_argument("--safety-check", choices=["default", "low", "high"], default="low")
    sp.set_defaults(func=cmd_llm)

    sp = sub.add_parser("tts", parents=[common], help="TTS 单接口（保存 pcm/wav 试听）")
    sp.add_argument("--text", default=None)
    sp.add_argument("--voices", default="stella,tide")
    sp.set_defaults(func=cmd_tts)

    sp = sub.add_parser("thinking", parents=[common], help="对比关闭 thinking 的请求字段")
    sp.add_argument("--question", default=None)
    sp.set_defaults(func=cmd_thinking)

    sp = sub.add_parser("bench", parents=[common], help="5 个典型问题分阶段耗时与成本")
    sp.add_argument("--voice", default="stella")
    sp.add_argument("--max-tokens", type=int, default=200)
    sp.add_argument("--safety-check", choices=["default", "low", "high"], default="low")
    sp.add_argument("--questions-file", default=None, help="每行一个问题，默认用内置 5 条")
    sp.set_defaults(func=cmd_bench)

    sp = sub.add_parser("errors", parents=[common], help="错误码/错误包实测（无 Key 跑未鉴权部分）")
    sp.set_defaults(func=cmd_errors)

    sp = sub.add_parser("prompts", parents=[common], help="合成 §6.9 固定提示音 PCM")
    sp.add_argument("--voice", default="stella")
    sp.set_defaults(func=cmd_prompts)

    return p


def main(argv: Optional[List[str]] = None) -> int:
    argv = list(sys.argv[1:] if argv is None else argv)
    # 不带子命令、只给公共参数时，默认按 all 执行
    if not argv or argv[0].startswith("-"):
        argv = ["all"] + argv
    parser = build_parser()
    args = parser.parse_args(argv)
    try:
        return int(args.func(args) or 0)
    except KeyboardInterrupt:
        print("\n[中断]", file=sys.stderr)
        return 130
    except (ssl.SSLError, socket.timeout, TimeoutError, ConnectionError, OSError, http.client.HTTPException) as exc:
        print(f"[网络/连接错误] {type(exc).__name__}: {scrub(exc)}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
