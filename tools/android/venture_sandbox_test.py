"""Offline single-APK regression. All three fixtures must be in Venture's library."""
import argparse
import os
from pathlib import Path
import re
import time

from tools.android import headset_play_test as device, local_emulator


def relevant_lines(raw):
    # Unrelated processes can crash on the headset during a run. Keep a Java
    # crash only when its Process line identifies Venture or its private stub.
    owners = set(re.findall(r"/AndroidRuntime *\( *(\d+)\): Process: com\.xrdroid\.venture(?::stub1)?,", raw))
    for line in raw.splitlines():
        match = re.search(r"/(XRdroid|VentureTestGame|Venture|AndroidRuntime) *\( *(\d+)\)", line)
        if not match or (match[1] == "AndroidRuntime" and match[2] not in owners):
            continue
        if not re.search(r"https?://|token|oauth|sign-in|credential", line, re.I):
            yield line


def run(package, destination, checks):
    if device.shell(f"pm path {package}", check=False).strip().startswith("package:"):
        raise RuntimeError(f"{package} is also installed as a system package")
    read = device.run_venture(["--offline", "--smoke-play", "--smoke-select", package,
                               "--smoke-seconds", "70"])
    deadline = time.monotonic() + 50
    while True:
        time.sleep(1)
        lines = list(relevant_lines(read()))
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
    return log


def save_state(log, marker="Native save path matched, previous="):
    matches = re.findall(r"/(?:VentureTestGame|XRdroid) *\( *(\d+)\): " + re.escape(marker) + r"(\d+)", log)
    if len(matches) != 1:
        raise RuntimeError("Expected one save check per launch: " + marker)
    return tuple(map(int, matches[0]))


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
        native = ["Starting guest in com.xrdroid.venture:stub1", "Platform loader is attached",
                  "seccomp save directory TRAP verified", "Native save path matched",
                  "ovr_PlatformInitializeAndroid returned",
                  "samples=300 tracked=300", "Session ended: submitted=360 xrEndFrame_errors=0",
                  "frames passed"]
        package = "org.venture_emu.testgame.a64"
        pid, count = save_state(run(package, opts.output / "native.log", native))
        marker = "Default application save OK previous="
        storage = ["Guest application com.xrdroid.sandbox.GuestApplication",
                   "/virtual/default/org.example.defaultprobe/files", marker,
                   "Ordered receiver result OK", "Local service start bind unbind destroy OK",
                   "Default application probe destroyed"]
        default = "org.example.defaultprobe"
        app_pid, app_count = save_state(run(default, opts.output / "default.log", storage), marker)
        dex = ["Platform game storage ", "/virtual/default/org.example.sandboxprobe/files",
               "Provider APK view OK Early", "Provider APK view OK Late",
               "Guest provider initialized org.example.sandboxprobe.Probe$Early",
               "Guest provider initialized org.example.sandboxprobe.Probe$Late",
               "Guest Application assets OK", "seccomp openat + newfstatat TRAP verified",
               "DEX created assets OK", "DEX destroyed in com.xrdroid.venture:stub1"]
        run("org.example.sandboxprobe", opts.output / "dex.log", dex)
        run("org.example.sandboxprobe", opts.output / "restart.log", dex + ["first=false"])
        pid2, count2 = save_state(run(default, opts.output / "default-restart.log", storage), marker)
        if app_pid == pid2 or count2 != app_count + 1:
            raise RuntimeError("Default application storage did not survive a game switch and restart")
        new_pid, restored = save_state(run(package, opts.output / "native-restart.log", native))
        if pid == new_pid or restored != count + 1:
            raise RuntimeError("Native save did not survive a game switch and process restart")
    finally:
        device.shell(f"unlink {device.ARGS}", check=False)
        device.shell(f"am force-stop {device.VENTURE}")
        device.shell(f"am start -W -n {device.VENTURE}/.VentureActivity")


if __name__ == "__main__":
    main()
