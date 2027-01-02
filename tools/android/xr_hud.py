"""Hover and capture a YouTube VR control, optionally press a visually matched target.

Requires pico-cli and opencv-python. Keep the headset still. A reference is a
previously reviewed screenshot of the *hovered* button, including its tooltip.
"""
import argparse
import json
import math
import os
from pathlib import Path
import re
import shutil
import subprocess
import time

from . import xr_input as xr


def similarity(reference, current, roi):
    import cv2
    x, y, w, h = roi
    if min(x, y) < 0 or min(w, h) < 12 or x + w > 800 or y + h > 450:
        raise ValueError("ROI must be inside the 800x450 preview and at least 12x12")

    def crop(path):
        image = cv2.imread(str(path), cv2.IMREAD_GRAYSCALE)
        if image is None or image.shape[1] * 9 != image.shape[0] * 16:
            raise ValueError("Expected a readable 16:9 screenshot")
        return cv2.resize(image, (800, 450), interpolation=cv2.INTER_AREA)[y:y+h, x:x+w]

    a, b = crop(reference), crop(current)
    if min(a.std(), b.std()) < 12:
        return 0.0
    return float(cv2.matchTemplate(a, b, cv2.TM_CCOEFF_NORMED)[0, 0])


def capture(serial, path):
    subprocess.run([shutil.which("pico-cli") or "pico-cli", "capture", "screenshot",
                    "--device", serial, "--out", str(path)], check=True, timeout=20)


def current_host(serial):
    out = xr.adb_shell(serial, "dumpsys activity activities | grep topResumedActivity || true")
    hosts = set(re.findall(r"com\.xrdroid\.venture/com\.xrdroid\.sandbox\.(StubActivity(?:2D)?)\b", out))
    return next(iter(hosts)) if len(hosts) == 1 else "unknown"


def playback_after_switch(serial, pid, since):
    """Keep only lifecycle events. Never persist the guest's full logcat."""
    output = subprocess.check_output(
        ["adb", "-s", serial, "logcat", "-d", "--pid=" + pid, "-t", since,
         "-s", "XRdroid", "YT.mlplayer"], encoding="utf-8", errors="replace", timeout=10)
    return re.findall(r"Host switch resumed -> 2D|onPlaying\(role=PRIMARY\)|onPaused\(\)", output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"))
    parser.add_argument("--aim", nargs=2, type=float, required=True, metavar=("X", "Y"))
    parser.add_argument("--via", nargs=2, type=float, metavar=("X", "Y"),
                        help="Briefly hover over the capsule before aiming")
    parser.add_argument("--pitch", type=float, default=-24)
    parser.add_argument("--out", type=Path, required=True, help="New evidence directory")
    parser.add_argument("--press-if", type=Path, help="Review a hover first. No reference means no press")
    parser.add_argument("--roi", type=int, nargs=4, metavar=("X", "Y", "W", "H"))
    parser.add_argument("--expect-panel", action="store_true")
    parser.add_argument("--expect-playing", action="store_true",
                        help="Also require YouTube primary playback after returning to the panel")
    a = parser.parse_args()
    if not a.serial or not -60 <= a.pitch <= 60 or not all(-1 <= v <= 1 for v in a.aim + (a.via or [])):
        parser.error("Set ANDROID_SERIAL and use pitch in [-60,60], aim in [-1,1]")
    if a.press_if and (not a.roi or not a.press_if.is_file()):
        parser.error("--press-if requires an existing reference and --roi")
    if a.expect_playing:
        a.expect_panel = True
    if a.expect_panel and not a.press_if:
        parser.error("--expect-panel requires --press-if")
    if current_host(a.serial) != "StubActivity":
        parser.error("Open the immersive player first")
    pid = xr.adb_shell(a.serial, "pidof com.google.android.apps.youtube.vr.oculus || true")
    if not pid.isdecimal() or pid != xr.find_guest_pid(a.serial):
        parser.error("No active YouTube VR guest")
    session = xr.find_session(a.serial, pid)
    if not session:
        parser.error("No matching XR session")
    path = f"{xr.ROOT}/input-{session}.txt"
    a.out.mkdir(parents=True, exist_ok=False)
    start = time.monotonic()
    result = dict(session=session, aim=a.aim, via=a.via, pitch=a.pitch, pressed=False)

    def hover(point):
        x, y = point
        xr.write_command(a.serial, path, xr.pose_commands(actions, x, y, 10000))

    def layers(stage):
        try:
            lines = xr.dump_layers(a.serial, path)
            (a.out / (stage + ".txt")).write_text("\n".join(lines) + "\n", encoding="utf-8")
        except (SystemExit, subprocess.SubprocessError) as exc:
            result[stage + "_error"] = str(exc)

    try:
        _, _, actions = xr.ensure_session(a.serial, parser, enable=True, expected=session)
        if (actions.get("aim"), actions.get("grip"), actions.get("select")) != (4, 4, 1):
            parser.error("Expected Impress aim, grip and select actions")
        xr.write_command(a.serial, path, f"head {a.pitch} 0")
        layers("before")
        if a.via:
            hover(a.via)
            time.sleep(.5)
        aimed = time.monotonic()
        hover(a.aim)
        time.sleep(.45)
        before = a.out / "hover.png"
        capture(a.serial, before)
        if not a.press_if:
            return
        score = similarity(a.press_if, before, a.roi)
        result.update(score=score, roi=a.roi)
        if not math.isfinite(score) or score < .92:
            raise SystemExit("Target changed or HUD hidden. No click sent.")
        if a.expect_playing:
            since = xr.adb_shell(a.serial, "date '+%m-%d %H:%M:%S.%3N'")
        if (current_host(a.serial) != "StubActivity" or xr.find_session(a.serial, pid) != session
                or xr.adb_shell(a.serial, "getprop", xr.PROP) != session
                or time.monotonic() - aimed > 8):
            raise SystemExit("Stale pose or session. No click sent.")
        press = xr.press_commands(actions, 150)
        xr.write_command(a.serial, path, press)
        result["pressed"] = True
        # Allow the transition and delayed media resume to finish.
        time.sleep(2.5)
        capture(a.serial, a.out / "after.png")
        result["host"] = current_host(a.serial)
        if result["host"] == "StubActivity" and xr.find_session(a.serial, pid) == session:
            layers("after")
        if a.expect_panel and result["host"] != "StubActivity2D":
            raise SystemExit("Panel transition not observed")
        if a.expect_playing:
            events = playback_after_switch(a.serial, pid, since)
            result["playback"] = events
            if "Host switch resumed -> 2D" not in events or events[-1] != "onPlaying(role=PRIMARY)":
                raise SystemExit("Primary playback after panel transition not observed")
    finally:
        if xr.adb_shell(a.serial, "getprop", xr.PROP) == session:
            xr.adb_shell(a.serial, "setprop", xr.PROP, "off")
        result["seconds"] = round(time.monotonic() - start, 2)
        report = json.dumps(result, indent=2)
        (a.out / "result.json").write_text(report, encoding="utf-8")
        print(report)


if __name__ == "__main__":
    main()
