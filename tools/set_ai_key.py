#!/usr/bin/env python3
"""StoryBox AI 配置工具（BLE 通道，需要 bleak）

用法（Key 只从环境变量或交互输入读取，不放进命令行参数）:
    export DEEPSEEK_API_KEY=sk-...            # PowerShell: $env:DEEPSEEK_API_KEY="sk-..."
    python tools/set_ai_key.py --name StoryBox- --status
    python tools/set_ai_key.py --name StoryBox- --key      # 从环境变量/交互读取 Key 写入 EEPROM
    python tools/set_ai_key.py --name StoryBox- --test
    python tools/set_ai_key.py --name StoryBox- --wifi "MyWiFi" --wifi-password
    python tools/set_ai_key.py --name StoryBox- --wake-word "你好小安"
    python tools/set_ai_key.py --name StoryBox- --clear
    python tools/set_ai_key.py --name StoryBox- --flags voice_enabled=on,safety_check=on,wake_word_enabled=off

认证：设备未绑定（hello bound=false）时自动用 hello 里的绑定码完成绑定；已绑定设备需给 --pin 或
--token。所有命令沿用 BLE 行协议（JSON 行，id 配对）。

安全约束：Key 只写不读回；设备只返回 configured + 掩码尾 4 位。脚本不会把 Key 打印到终端或日志。
"""
from __future__ import annotations

import argparse
import asyncio
import getpass
import json
import os
import sys
import time
from typing import Optional

try:
    from bleak import BleakClient, BleakScanner
except ImportError:  # pragma: no cover
    print("需要 bleak: pip install bleak", file=sys.stderr)
    raise SystemExit(2)

RX = "6b7a0002-3c4d-4e5f-8a9b-0c1d2e3f4a5b"
TX = "6b7a0003-3c4d-4e5f-8a9b-0c1d2e3f4a5b"


class StoryBox:
    def __init__(self, client: BleakClient):
        self.client = client
        self.seq = 0
        self.rx = ""
        self.lines: list = []

    async def start(self):
        await asyncio.sleep(1.5)
        await self.client.start_notify(TX, self._on_notify)
        await asyncio.sleep(0.8)

    def _on_notify(self, _char, data: bytearray):
        self.rx += data.decode("utf-8", errors="ignore")
        while "\n" in self.rx:
            line, self.rx = self.rx.split("\n", 1)
            line = line.strip()
            if not line:
                continue
            try:
                self.lines.append(json.loads(line))
            except Exception:
                pass

    async def request(self, cmd: str, **kwargs):
        self.seq += 1
        req_id = self.seq
        payload = {"v": 1, "id": req_id, "cmd": cmd, **kwargs}
        await self.client.write_gatt_char(
            RX, (json.dumps(payload, ensure_ascii=False) + "\n").encode("utf-8"), response=True
        )
        deadline = time.monotonic() + 15
        while True:
            for i, msg in enumerate(self.lines):
                if msg.get("id") == req_id:
                    self.lines.pop(i)
                    if msg.get("ok") is False:
                        raise RuntimeError(f"{cmd} failed: {msg.get('err')}")
                    return msg
            if time.monotonic() >= deadline:
                raise TimeoutError(f"{cmd} timeout")
            await asyncio.sleep(0.05)


async def find_device(name_prefix: str):
    print(f"scanning for {name_prefix}...")
    devices = await BleakScanner.discover(timeout=12)
    for d in devices:
        if d.name and d.name.startswith(name_prefix):
            return d
    raise RuntimeError("StoryBox not found")


async def authenticate(box: StoryBox, pin: Optional[str], token: Optional[str]):
    hello = await box.request("hello")
    print("hello:", json.dumps({k: v for k, v in hello.items() if k not in ("v", "id")}, ensure_ascii=False))
    if token:
        await box.request("auth", token=token)
        return
    if pin:
        await box.request("auth", pin=pin)
        return
    if not hello.get("bound"):
        code = hello.get("code")
        if not code:
            raise RuntimeError("device unbound but no bind code in hello (check the bind-code page)")
        bound = await box.request("bind", code=code)
        token = bound.get("token")
        if not token:
            raise RuntimeError("bind returned no token")
        await box.request("auth", token=token)
        return
    raise RuntimeError("device is bound: pass --pin or --token (or use the phone app's token)")


def print_status(data: dict):
    # Only masked values are ever returned by the device.
    for key in (
        "configured", "key_tail", "base_url", "model", "voice", "wake_word",
        "voice_enabled", "safety_check", "wake_word_enabled", "eeprom_ready",
        "wifi_ssid", "wifi_state", "wifi_online",
    ):
        if key in data:
            value = data[key]
            print(f"  {key:<18} {value}")


async def main() -> int:
    ap = argparse.ArgumentParser(description="StoryBox AI 配置（BLE，Key 只写不读回）")
    ap.add_argument("--name", default="StoryBox-", help="设备名或前缀")
    ap.add_argument("--pin", default=None, help="已绑定设备的家长 PIN（auth）")
    ap.add_argument("--token", default=None, help="已绑定设备的配对 token")
    group = ap.add_mutually_exclusive_group(required=True)
    group.add_argument("--status", action="store_true")
    group.add_argument("--key", action="store_true", help="从 DEEPSEEK_API_KEY 环境变量/交互输入写入 Key")
    group.add_argument("--clear", action="store_true")
    group.add_argument("--test", action="store_true", help="轻量 HTTPS 验证网络与 Key")
    group.add_argument("--wake-word", default=None)
    group.add_argument("--wifi", default=None, metavar="SSID", help="配置 Wi-Fi（SSID 传空串清除）")
    group.add_argument("--flags", default=None, help="voice_enabled=on,safety_check=on,wake_word_enabled=off")
    ap.add_argument("--wifi-password", action="store_true", help="提示输入 Wi-Fi 密码（或读 SB_WIFI_PASSWORD）")
    args = ap.parse_args()

    dev = await find_device(args.name)
    client = BleakClient(dev, timeout=20)
    await client.connect()
    try:
        box = StoryBox(client)
        await box.start()
        await authenticate(box, args.pin, args.token)
        if args.status:
            resp = await box.request("ai", action="status")
            print_status(resp.get("data", {}))
            return 0
        if args.key:
            key = os.environ.get("DEEPSEEK_API_KEY", "").strip()
            if not key:
                key = getpass.getpass("DEEPSEEK_API_KEY: ").strip()
            if not key:
                print("empty key", file=sys.stderr)
                return 2
            resp = await box.request("ai", action="key", key=key)
            print("key written:", json.dumps(resp.get("data", {}), ensure_ascii=False)[:40] + "...")
            print_status(resp.get("data", {}))
            return 0
        if args.clear:
            resp = await box.request("ai", action="clear")
            print_status(resp.get("data", {}))
            return 0
        if args.test:
            resp = await box.request("ai", action="test")
            print("test:", json.dumps(resp.get("data", {}), ensure_ascii=False))
            return 0 if resp.get("data", {}).get("ok") else 1
        if args.wake_word is not None:
            resp = await box.request("ai", action="wake_word", wake_word=args.wake_word)
            print_status(resp.get("data", {}))
            return 0
        if args.wifi is not None:
            password = ""
            if args.wifi:
                password = os.environ.get("SB_WIFI_PASSWORD", "")
                if args.wifi_password and not password:
                    password = getpass.getpass("Wi-Fi password: ")
            resp = await box.request("ai", action="wifi", ssid=args.wifi, password=password)
            print_status(resp.get("data", {}))
            return 0
        if args.flags:
            fields = {}
            for pair in args.flags.split(","):
                if "=" not in pair:
                    continue
                k, v = pair.split("=", 1)
                fields[k.strip()] = v.strip().lower() in ("1", "on", "true", "yes")
            resp = await box.request("ai", action="flags", **fields)
            print_status(resp.get("data", {}))
            return 0
        return 0
    finally:
        await client.disconnect()


if __name__ == "__main__":
    try:
        raise SystemExit(asyncio.run(main()))
    except Exception as exc:
        print(f"error: {exc}", file=sys.stderr)
        raise SystemExit(1)
