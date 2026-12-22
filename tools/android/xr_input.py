"""Aim a right controller or simulate hand tracking in a VENTURE_ANDROID_INPUT_DEBUG build.

Coordinates are metres in the application's base space, forward is -Z.
Example: python tools/android/xr_input.py -s SERIAL com.interdime.photon --angles 62 -16 --press trigger
"""
import argparse
import math
import re
import subprocess
import time

HAND_FLAG = 0x10
MIRROR_FLAG = 0x20


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("-s", "--serial", required=True)
    parser.add_argument("package", help="Process name, including :actstub1 for the hosted XR window")
    parser.add_argument("--origin", type=float, nargs=3, default=(0.12, 0.58, -0.18))
    aim = parser.add_mutually_exclusive_group()
    aim.add_argument("--target", type=float, nargs=3, help="Point grip -Z at X Y Z")
    aim.add_argument("--angles", type=float, nargs=2, metavar=("PITCH", "YAW"),
                     help="Grip angles in degrees, positive up and left")
    parser.add_argument("--drag-to", type=float, nargs=3)
    buttons = {"trigger": 1, "a": 2, "b": 4, "grip": 8}
    parser.add_argument("--hand", action="store_true", help="Use a tracked right hand with FB aim")
    parser.add_argument("--both-hands", action="store_true",
                        help="Mirror the right hand pose and pinch across the YZ plane")
    parser.add_argument("--press", choices=[*buttons, "pinch"])
    parser.add_argument("--ms", type=int, default=240)
    parser.add_argument("--clear", action="store_true")
    args = parser.parse_args()

    def shell(*cmd):
        return subprocess.check_output(["adb", "-s", args.serial, "shell", *cmd],
                                       text=True, timeout=5).strip()

    def clear():
        shell("setprop", "debug.venture.input", "off")

    if args.clear:
        clear()
        return
    if not re.fullmatch(r"[a-zA-Z0-9_.]+(?::[a-zA-Z0-9_.]+)?", args.package):
        parser.error("Invalid package")
    args.hand = args.hand or args.both_hands or args.press == "pinch"
    buttons["pinch"] = buttons["trigger"]
    if args.hand and args.press not in (None, "pinch"):
        parser.error("Use --press pinch with --hand")
    if args.angles:
        if args.drag_to:
            parser.error("--drag-to requires --target")
        pitch, yaw = map(math.radians, args.angles)
        if not (abs(pitch) <= math.pi / 2 and abs(yaw) <= math.pi):
            parser.error("Invalid pitch or yaw")
        direction = (-math.sin(yaw) * math.cos(pitch), math.sin(pitch),
                     -math.cos(yaw) * math.cos(pitch))
        args.target = [a + b for a, b in zip(args.origin, direction)]
    if not args.target or not 40 <= args.ms <= 3000:
        parser.error("Provide --target or --angles and a duration of 40..3000 ms")
    pid = shell("pidof", args.package)
    if not pid.isdecimal():
        parser.error("Expected a single active process")

    def send(point, mask=0, duration=0):
        x, y, z = (a - b for a, b in zip(point, args.origin))
        pitch = math.degrees(math.atan2(y, math.hypot(x, z)))
        yaw = math.degrees(math.atan2(-x, -z))
        if not all(math.isfinite(v) and abs(v) <= 10 for v in (*point, *args.origin)):
            parser.error("Invalid coordinates")
        pose = ",".join(f"{v:.4f}" for v in (*args.origin, pitch, yaw))
        if args.hand:
            mask |= HAND_FLAG
            if args.both_hands:
                mask |= MIRROR_FLAG
        seq = time.perf_counter_ns() % 1000000000
        shell("setprop", "debug.venture.input", f"{pid},{seq},{pose},{mask},{duration}")
        return seq

    try:
        seq = send(args.target)
        time.sleep(0.4)
        if not args.press and not args.drag_to:
            # Sample layers again after the app has moved its own reticle.
            seq = send(args.target)
            time.sleep(0.15)
        if args.drag_to:
            start = time.monotonic()
            while True:
                t = min(1, (time.monotonic() - start) * 1000 / args.ms)
                point = [a + (b - a) * t for a, b in zip(args.target, args.drag_to)]
                seq = send(point, buttons.get(args.press, 1), 700)
                if t == 1:
                    break
                time.sleep(0.025)
            time.sleep(0.1)
            send(args.drag_to)
        elif args.press:
            seq = send(args.target, buttons[args.press], args.ms)
            time.sleep(args.ms / 1000 + 0.15)
        log = shell("logcat", "-d", "--pid=" + pid, "-s", "VentureInput:I")
        marker = f"seq={seq} "
        if marker not in log:
            raise RuntimeError("No xrSyncActions acknowledgement. Check build and focus.")
        print(marker + log.rsplit(marker, 1)[1].strip())
    finally:
        if args.press or args.drag_to:
            clear()


if __name__ == "__main__":
    main()
