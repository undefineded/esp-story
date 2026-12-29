#!/usr/bin/env python3
"""Pack the esp-sr wake-word resource (srmodels.bin) for the assets partition.

Requires:
  - build/<dir>/sdkconfig with CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y
    (and CONFIG_STORYBOX_AI_WAKE_WORD=y in the firmware).
  - managed_components/espressif__esp-sr present (idf.py reconfigure fetches it).

Output: <build>/srmodels/srmodels.bin (raw esp-sr pack, flashed at offset 0 of
the `assets` partition, 0xC20000 in both partitions.csv and partitions.ota.csv).

Flash (only after confirming the partition table on the device contains assets):
  python -m esptool --chip esp32s3 -p COM3 write_flash 0xC20000 <build>/srmodels/srmodels.bin
"""
from __future__ import annotations

import argparse
import subprocess
import sys
from pathlib import Path


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--build", default="build-nb")
    ap.add_argument("--esp-sr", default="managed_components/espressif__esp-sr")
    args = ap.parse_args()
    root = Path(__file__).resolve().parent.parent
    build = (root / args.build).resolve()
    esp_sr = (root / args.esp_sr).resolve()
    sdkconfig = build / "sdkconfig"
    if not sdkconfig.exists():
        print(f"missing {sdkconfig}", file=sys.stderr)
        return 2
    text = sdkconfig.read_text(encoding="utf-8", errors="replace")
    if "CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y" not in text:
        print("sdkconfig lacks CONFIG_SR_WN_WN9_NIHAOXIAOAN_TTS2=y", file=sys.stderr)
        return 2
    movemodel = esp_sr / "model" / "movemodel.py"
    cmd = [sys.executable, str(movemodel), "-d1", str(sdkconfig), "-d2", str(esp_sr), "-d3", str(build)]
    result = subprocess.run(cmd)
    if result.returncode != 0:
        return result.returncode
    model_bin = build / "srmodels" / "srmodels.bin"
    if not model_bin.exists():
        print(f"expected output missing: {model_bin}", file=sys.stderr)
        return 1
    size = model_bin.stat().st_size
    print(f"packed {model_bin} ({size} bytes); assets partition is 0x3E0000 bytes")
    print("flash: esptool --chip esp32s3 -p COM3 write_flash 0xC20000 " + str(model_bin))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
