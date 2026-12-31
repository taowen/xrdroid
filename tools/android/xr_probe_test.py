"""Run the self-verifying Quest 3 OpenXR probe APK inside Venture's sandbox."""
import argparse
import os
from pathlib import Path
import re
import subprocess
import tempfile
import time


REQUIRED_QUESTLAYER_LINES = (
    "aligned PICO canted stereo views",
    "stereo projection accepted",
    "passthrough frame accepted",
    "clipped a projection rectangle",
    "Forwarding color projection without incomplete depth test",
    "retained the previous tracking origin",
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--apk", type=Path,
                        default=Path("build/windows-android-arm64/xr_probe/xrprobe-arm64-v8a.apk"))
    parser.add_argument("--skip-import", action="store_true")
    parser.add_argument("--timeout", type=int, default=45)
    args = parser.parse_args()

    sdk = Path(os.environ["ANDROID_HOME"])
    adb = [str(sdk / "platform-tools/adb"), "-s", args.serial]
    staged = "/sdcard/Download/venture-stage/xrprobe-arm64-v8a.apk"
    venture_args = "/data/local/tmp/venture-args"
    pkg = "org.venture_emu.xrprobe"

    def shell(cmd, check=True):
        res = subprocess.run([*adb, "shell", cmd], text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
        if check and res.returncode:
            raise RuntimeError(f"adb shell failed ({res.returncode}): {res.stdout}")
        return res.stdout

    def assert_download_idle():
        out = shell("dumpsys activity services com.xrdroid.venture 2>/dev/null | grep -i DownloadService || true", check=False)
        if "DownloadService" in out:
            raise RuntimeError(f"DownloadService is active; refusing force-stop: {out.strip()}")

    def push_venture_args(lines):
        with tempfile.NamedTemporaryFile("w", delete=False, newline="\n", encoding="utf-8") as f:
            f.write("\n".join(lines) + "\n")
            tmp = Path(f.name)
        try:
            subprocess.run([*adb, "push", str(tmp), venture_args], check=True, stdout=subprocess.DEVNULL)
            shell(f"chmod 644 {venture_args}")
        finally:
            tmp.unlink(missing_ok=True)

    try:
        if not args.skip_import:
            if not args.apk.is_file():
                raise FileNotFoundError(f"Probe APK not found: {args.apk}")
            assert_download_idle()
            shell("am force-stop com.xrdroid.venture", check=False)
            shell("mkdir -p /sdcard/Download/venture-stage")
            subprocess.run([*adb, "push", str(args.apk), staged], check=True, stdout=subprocess.DEVNULL)
            shell("logcat -c")
            push_venture_args(["--offline", "--smoke-import", staged, "--smoke-import-start"])
            shell("am start -W -n com.xrdroid.venture/.VentureActivity")
            deadline = time.monotonic() + args.timeout
            imported = False
            while time.monotonic() < deadline:
                time.sleep(1.5)
                log = shell("logcat -d -s Venture:* XRdroid:* AndroidRuntime:E", check=False)
                if "Smoke import completed." in log:
                    imported = True
                    break
                if "Smoke import failed:" in log or "FATAL EXCEPTION" in log:
                    raise RuntimeError(f"Probe import failed:\n{log[-2000:]}")
            if not imported:
                raise RuntimeError("Timed out waiting for probe APK import")
            shell(f"rm -f {staged}", check=False)
            print("PASS import org.venture_emu.xrprobe")

        assert_download_idle()
        shell("am force-stop com.xrdroid.venture", check=False)
        time.sleep(1)
        shell("logcat -c")
        push_venture_args(["--offline", "--smoke-select", pkg, "--smoke-play", "--smoke-seconds", "25"])
        shell("am start -W -n com.xrdroid.venture/.VentureActivity")

        deadline = time.monotonic() + args.timeout
        result_line = None
        probe_log = ""
        while time.monotonic() < deadline:
            time.sleep(1.0)
            probe_log = shell("logcat -d -s VentureXrProbe:* AndroidRuntime:E DEBUG:*", check=False)
            m = re.search(r"XR_PROBE_RESULT\s+(PASS|FAIL)\s+passed=(\d+)\s+failed=(\d+)", probe_log)
            if m:
                result_line = m.group(0)
                break
            if "FATAL EXCEPTION" in probe_log:
                raise RuntimeError(f"Probe crashed:\n{probe_log[-2500:]}")
        for line in probe_log.splitlines():
            if "VentureXrProbe" in line:
                print(line)
        if not result_line:
            raise RuntimeError(f"Timed out waiting for XR_PROBE_RESULT:\n{probe_log[-2500:]}")
        if not result_line.startswith("XR_PROBE_RESULT PASS"):
            raise RuntimeError(f"Probe reported failure: {result_line}")

        ql_log = shell("cat /sdcard/Android/obb/com.xrdroid.venture/venture/questlayer.log 2>/dev/null || true", check=False)
        missing = [needle for needle in REQUIRED_QUESTLAYER_LINES if needle not in ql_log]
        if missing:
            raise RuntimeError(f"questlayer.log missing expected entries: {missing}\n--- questlayer.log ---\n{ql_log}")
        print(f"PASS questlayer.log verified ({len(REQUIRED_QUESTLAYER_LINES)} entries)")

        apxr_log = shell("logcat -d -s APxrRuntime:*", check=False)
        perf_calls = len(re.findall(r"xrPerfSettingsSetPerformanceLevelEXT", apxr_log))
        if perf_calls > 2:
            raise RuntimeError(f"Expected <= 2 xrPerfSettingsSetPerformanceLevelEXT calls, saw {perf_calls}")
        print(f"PASS APxrRuntime xrPerfSettingsSetPerformanceLevelEXT dedup count={perf_calls}")
        print(result_line)
    finally:
        shell(f"rm -f {venture_args} {staged}", check=False)
        try:
            assert_download_idle()
            shell("am force-stop com.xrdroid.venture", check=False)
        except Exception:
            pass


if __name__ == "__main__":
    main()
