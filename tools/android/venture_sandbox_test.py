"""Offline single-APK regression. All three fixtures must be in Venture's library."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import threading
import time

from tools.android import headset_play_test as device, local_emulator


def relevant_lines(raw, package=None):
    # Unrelated processes can crash on the headset during a run. Keep a Java
    # crash only when its Process line identifies Venture, its private stub,
    # or the guest package renamed via Process.setArgV0().
    names = [r"com\.xrdroid\.venture(?::stub1)?"]
    if package:
        names.append(re.escape(package))
    pattern = r"/AndroidRuntime *\( *(\d+)\): Process: (?:" + "|".join(names) + r"),"
    owners = set(re.findall(pattern, raw))
    for line in raw.splitlines():
        match = re.search(r"/(XRdroid|VentureTestGame|Venture|AndroidRuntime) *\( *(\d+)\)", line)
        if not match or (match[1] == "AndroidRuntime" and match[2] not in owners):
            continue
        if not re.search(r"https?://|token|oauth|sign-in|credential", line, re.I):
            yield line


def stream_venture(arguments):
    """Stream only Venture/sandbox logcat tags so fast probe logs are never evicted."""
    device.shell(f"am force-stop {device.VENTURE}")
    lines = "\\n".join(arguments)
    device.shell(f"printf '{lines}\\n' > {device.ARGS} && chmod 644 {device.ARGS}")
    since = device.shell("date +%s.%N").strip()
    adb_exe = local_emulator.adb_path() if hasattr(local_emulator, "adb_path") else "adb"
    proc = subprocess.Popen(
        [str(adb_exe), "-s", os.environ["ANDROID_SERIAL"], "logcat",
         "-v", "brief", "-T", since, "-s", "XRdroid", "VentureTestGame", "Venture", "AndroidRuntime"],
        stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
        encoding="utf-8", errors="replace", bufsize=1,
    )
    captured = []
    lock = threading.Lock()

    def reader():
        if proc.stdout is None:
            return
        for line in proc.stdout:
            with lock:
                captured.append(line.rstrip("\r\n"))

    thread = threading.Thread(target=reader, daemon=True)
    thread.start()
    device.shell(f"am start -n {device.VENTURE}/.VentureActivity")

    def read():
        with lock:
            return "\n".join(captured)

    def stop():
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
        if proc.stdout is not None:
            proc.stdout.close()
        thread.join(timeout=1)

    return read, stop


def run(package, destination, checks):
    if device.shell(f"pm path {package}", check=False).strip().startswith("package:"):
        raise RuntimeError(f"{package} is also installed as a system package")
    read, stop = stream_venture(["--offline", "--smoke-play", "--smoke-select", package,
                                 "--smoke-seconds", "70"])
    try:
        deadline = time.monotonic() + 50
        while True:
            time.sleep(0.3)
            lines = list(relevant_lines(read(), package))
            log = "\n".join(lines)
            missing = [s for s in checks + ["Venture game ready " + package + " launch=true"]
                       if s not in log]
            if not missing or time.monotonic() >= deadline or "FATAL EXCEPTION" in log:
                break
    finally:
        stop()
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
        native = ["Starting Sanbuff-virtualized guest org.venture_emu.testgame.a64/",
                  "Platform loader is attached",
                  "seccomp save isolation verified", "Native save path matched",
                  "ovr_PlatformInitializeAndroid returned",
                  "samples=300 tracked=300", "Session ended: submitted=360 xrEndFrame_errors=0",
                  "frames passed"]
        package = "org.venture_emu.testgame.a64"
        pid, count = save_state(run(package, opts.output / "native.log", native))
        marker = "Default application save OK previous="
        storage = ["handleBindApplication completed for org.example.defaultprobe",
                   "Guest package identity OK org.example.defaultprobe",
                   "/org.example.defaultprobe/files", marker,
                   "Default application probe destroyed"]
        default = "org.example.defaultprobe"
        app_pid, app_count = save_state(run(default, opts.output / "default.log", storage), marker)
        dex = ["Platform game storage ", "/virtual/default/org.example.sandboxprobe/files",
               "Provider APK view OK Early", "Provider APK view OK Late",
               "Guest Application assets OK",
               "handleBindApplication completed for org.example.sandboxprobe (providers=2)",
               "seccomp save isolation verified",
               "DEX created assets OK", "DEX destroyed in org.example.sandboxprobe"]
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
