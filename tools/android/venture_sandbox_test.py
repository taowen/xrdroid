"""Offline single-APK regression. Both test fixtures must be in Venture's library."""
import argparse
import os
from pathlib import Path
import re
import time

from tools.android import headset_play_test as device, local_emulator


def run(package, destination, checks):
    if device.shell(f"pm path {package}", check=False).strip().startswith("package:"):
        raise RuntimeError(f"{package} is also installed as a system package")
    read = device.run_venture(["--offline", "--smoke-play", "--smoke-select", package,
                               "--smoke-seconds", "70"])
    deadline = time.monotonic() + 50
    while True:
        time.sleep(1)
        lines = [s for s in read().splitlines()
                 if re.search(r"/(XRdroid|VentureTestGame|Venture|AndroidRuntime) *\(", s)
                 and not re.search(r"https?://|token|oauth|sign-in|credential", s, re.I)]
        log = "\n".join(lines)
        missing = [s for s in checks + ["Venture game ready " + package + " launch=true"]
                   if s not in log]
        if not missing or time.monotonic() >= deadline or "FATAL EXCEPTION" in log:
            break
    destination.write_text(log + "\n", encoding="utf-8")
    if missing or "FATAL EXCEPTION" in log or "PlatformInit did not run" in log:
        raise RuntimeError(f"Check {destination}, missing {missing}")
    print(destination, "passed")
    for line in lines:
        if "ovr_PlatformInitializeAndroid returned" in line:
            print("Offline SDK result", line)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--sdk", type=Path)
    parser.add_argument("--output", type=Path, default=Path("build/single-apk"))
    opts = parser.parse_args()
    os.environ["ANDROID_SERIAL"] = opts.serial
    if opts.sdk:
        local_emulator.SDK = opts.sdk
    opts.output.mkdir(parents=True, exist_ok=True)
    if device.shell(f"test -e {device.ARGS} && echo busy", check=False).strip():
        raise RuntimeError("Venture launch arguments already in use")
    try:
        run("org.venture_emu.testgame.a64", opts.output / "native.log",
            ["Starting guest in com.xrdroid.venture:stub1", "Platform loader is attached",
             "ovr_PlatformInitializeAndroid returned", "samples=300 tracked=300",
             "Session ended: submitted=360 xrEndFrame_errors=0", "frames passed"])
        dex = ["Guest Application assets OK", "seccomp openat + newfstatat TRAP verified",
               "DEX created assets OK", "DEX destroyed in com.xrdroid.venture:stub1"]
        run("org.example.sandboxprobe", opts.output / "dex.log", dex)
        run("org.example.sandboxprobe", opts.output / "restart.log", dex + ["first=false"])
    finally:
        device.shell(f"unlink {device.ARGS}", check=False)
        device.shell(f"am force-stop {device.VENTURE}")
        device.shell(f"am start -W -n {device.VENTURE}/.VentureActivity")


if __name__ == "__main__":
    main()
