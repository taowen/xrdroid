"""Control Venture's opt-in simulated OpenXR actions and debug hooks on a headset."""
import argparse
import os
import re
import subprocess
import time


ROOT = "/sdcard/Android/obb/com.xrdroid.venture/venture"
LOG = f"{ROOT}/questlayer.log"
PROP = "debug.xrdroid.input"
ACTION_TYPES = {1: "button", 2: "float", 3: "stick", 4: "pose"}


def adb_shell(serial, *parts):
    return subprocess.check_output(
        ["adb", "-s", serial, "shell", *parts], encoding="utf-8", timeout=10
    ).strip()


def find_guest_pid(serial):
    pid = adb_shell(serial, "pidof com.xrdroid.venture:stub1 || true")
    if pid.isdecimal():
        return pid
    # Android still knows the stub name when a guest changes its cmdline.
    lru = adb_shell(serial, "dumpsys activity lru || true")
    match = re.search(r"\b(\d+):com\.xrdroid\.venture:stub1/", lru)
    if match:
        return match.group(1)
    ps_out = adb_shell(serial, "ps -A -o PID,USER,NAME || true")
    host_user = None
    rows = []
    for line in ps_out.splitlines()[1:]:
        parts = line.split()
        if len(parts) < 3:
            continue
        row_pid, row_user, row_name = parts[0], parts[1], parts[2]
        if row_name == "com.xrdroid.venture":
            host_user = row_user
        rows.append((row_pid, row_user, row_name))
    if host_user:
        # Other same-UID processes (e.g. :expansions) are not XR guests.
        sessions = adb_shell(serial, f"grep '^input debug session ' {LOG} || true")
        pids = re.findall(r"^input debug session (\d+)-\d+ ", sessions, re.M)
        if pids and any(p == pids[-1] and user == host_user and
                        name.split(':')[0] != 'com.xrdroid.venture' for p, user, name in rows):
            return pids[-1]
    return ""


def find_session(serial, pid):
    out = adb_shell(serial, f"grep '^input debug session ' {LOG} || true")
    matches = re.findall(rf"^input debug session ({pid}-\d+) ", out, re.M)
    return matches[-1] if matches else ""


def read_events(serial):
    return adb_shell(serial, f"grep -E 'DEBUG (input|pose|layer)' {LOG} || true").splitlines()


def parse_actions(event_lines, session=None):
    found = {}
    active = session is None
    for line in event_lines:
        if "DEBUG input disabled" in line or "DEBUG input enabled" in line:
            found.clear()
            active = session is None or line.endswith("DEBUG input enabled for " + session)
        if not active:
            continue
        action = re.search(r"DEBUG input action ([a-z0-9_.-]+) type=(\d+)", line)
        if action:
            found[action[1]] = int(action[2])
    return found


def pose_commands(actions, x, y, ms, hand="right", aim="aim", pair=True):
    names = [aim]
    if pair and aim != "grip" and actions.get("grip") == 4:
        names.append("grip")
    return [f"{name} {hand} {ms} {x} {y} 1" for name in names]


def press_commands(actions, ms, hand="right", button="select", extra=()):
    names = dict.fromkeys([button, *extra])
    if button == "select" and actions.get("select_strength") == 2:
        names["select_strength"] = None
    return [f"{name} {hand} {ms} 1 0 0" for name in names]


def write_command(serial, path, payload, wait_consumed=True, timeout=1.5):
    lines = payload if isinstance(payload, (list, tuple)) else [payload]
    if not all(re.fullmatch(r"[a-zA-Z0-9_.+ -]+", line) for line in lines):
        raise ValueError("Invalid debug command")
    fmt = "\\n".join(lines) + "\\n"
    adb_shell(serial, f"test ! -e {path} && printf '{fmt}' > {path}.tmp && mv {path}.tmp {path}")
    if not wait_consumed:
        return
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not adb_shell(serial, f"test -e {path} && echo pending || true"):
            return
        time.sleep(0.05)
    adb_shell(serial, f"if test -e {path}; then unlink {path}; fi")
    raise SystemExit("Command was not consumed by the game")


def dump_layers(serial, path):
    def events():
        return adb_shell(serial, f"grep 'DEBUG layer' {LOG} || true").splitlines()

    offset = len(events())
    write_command(serial, path, "layers")
    deadline = time.monotonic() + 1.5
    while time.monotonic() < deadline:
        new = events()[offset:]
        for i, line in enumerate(new):
            match = re.search(r"DEBUG layers count=(\d+)", line)
            if match:
                end = i + 1 + int(match[1])
                if len(new) >= end:
                    return new[i:end]
        time.sleep(.05)
    raise SystemExit("Timed out waiting for layer dump")


def ensure_session(serial, parser, enable=False, expected=None):
    pid = find_guest_pid(serial)
    if not pid:
        parser.error("Launch the game in Venture first")
    session = find_session(serial, pid)
    if not session:
        parser.error("No matching Venture OpenXR session")
    if expected and session != expected:
        parser.error("Session changed during setup")
    if enable:
        adb_shell(serial, "setprop", PROP, session)
    if adb_shell(serial, "getprop", PROP) != session:
        parser.error("Run 'on' for the current game first")
    lines = read_events(serial)
    actions = parse_actions(lines, session)
    if enable and not actions:
        deadline = time.monotonic() + 3.0
        while not actions and time.monotonic() < deadline:
            time.sleep(0.2)
            lines = read_events(serial)
            actions = parse_actions(lines, session)
    if not actions:
        parser.error("No actions observed. Focus the game and retry after xrSyncActions.")
    return session, lines, actions


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", default=os.environ.get("ANDROID_SERIAL"),
                        help="ADB device serial (defaults to $ANDROID_SERIAL)")
    sub = parser.add_subparsers(dest="operation", required=True)

    sub.add_parser("on", help="Enable debug input for the active guest session")
    sub.add_parser("off", help="Disable debug input and reset head offset")
    sub.add_parser("list", help="List observed OpenXR actions")

    p_send = sub.add_parser("send", help="Send a raw action command")
    p_send.add_argument("action")
    p_send.add_argument("--hand", choices=["any", "left", "right"], default="any")
    p_send.add_argument("--controller", action="store_true",
                        help="Use a virtual hand controller pose anchored to the HMD")
    p_send.add_argument("--nowait", action="store_true",
                        help="Return once the game consumes the command")
    p_send.add_argument("--ms", type=int, default=200)
    p_send.add_argument("--x", type=float, default=1)
    p_send.add_argument("--y", type=float, default=0)

    p_head = sub.add_parser("head", help="Set or reset simulated HMD pitch/yaw offset (degrees)")
    p_head.add_argument("--pitch", type=float, default=0.0)
    p_head.add_argument("--yaw", type=float, default=0.0)
    p_head.add_argument("--reset", action="store_true")

    p_hover = sub.add_parser("hover", help="Aim the virtual controller at (x, y) radians")
    p_hover.add_argument("--x", type=float, required=True)
    p_hover.add_argument("--y", type=float, required=True)
    p_hover.add_argument("--hand", choices=["left", "right"], default="right")
    p_hover.add_argument("--action", default="aim")
    p_hover.add_argument("--ms", type=int, default=2000)
    p_hover.add_argument("--no-grip", action="store_true",
                         help="Do not pair 'grip' pose with the aim pose")
    p_hover.add_argument("--nowait", action="store_true")

    p_click = sub.add_parser("click", help="Aim, hover, and click with the virtual controller in one call")
    p_click.add_argument("--x", type=float, required=True)
    p_click.add_argument("--y", type=float, required=True)
    p_click.add_argument("--hand", choices=["left", "right"], default="right")
    p_click.add_argument("--aim-action", default="aim")
    p_click.add_argument("--click-action", default="select")
    p_click.add_argument("--also", action="append", default=[],
                         help="Additional button/float action pressed simultaneously (repeatable)")
    p_click.add_argument("--no-grip", action="store_true",
                         help="Do not pair 'grip' pose with the aim pose")
    p_click.add_argument("--hover-ms", type=int, default=250)
    p_click.add_argument("--click-ms", type=int, default=200)
    p_click.add_argument("--hold-ms", type=int, default=1200)

    p_hand = sub.add_parser("hand", help="Simulate a tracked hand and optional index pinch aimed relative to the HMD")
    p_hand.add_argument("--hand", choices=["left", "right"], default="right")
    p_hand.add_argument("--x", type=float, required=True)
    p_hand.add_argument("--y", type=float, required=True)
    p_hand.add_argument("--ms", type=int, default=2000)
    p_hand.add_argument("--pinch", action="store_true")
    p_hand.add_argument("--nowait", action="store_true")

    p_hclick = sub.add_parser("hand-click", help="Hover, pinch-click, and release with a simulated tracked hand")
    p_hclick.add_argument("--hand", choices=["left", "right"], default="right")
    p_hclick.add_argument("--x", type=float, required=True)
    p_hclick.add_argument("--y", type=float, required=True)
    p_hclick.add_argument("--hover-ms", type=int, default=350)
    p_hclick.add_argument("--click-ms", type=int, default=250)
    p_hclick.add_argument("--release-ms", type=int, default=350)

    sub.add_parser("layers", help="Dump submitted OpenXR composition layers on the next frame")
    sub.add_parser("ui-only", help="Hide secure layers in the headset for 20 seconds to inspect the remaining UI")

    args = parser.parse_args()
    if not args.serial:
        parser.error("--serial is required (or set ANDROID_SERIAL)")

    if args.operation == "off":
        adb_shell(args.serial, "setprop", PROP, "off")
        return

    session, lines, actions = ensure_session(args.serial, parser, enable=(args.operation == "on"))
    path = f"{ROOT}/input-{session}.txt"

    if args.operation in ("on", "list"):
        for action, kind in actions.items():
            print(action, ACTION_TYPES.get(kind, "output"))
        return

    if args.operation == "head":
        pitch = 0.0 if args.reset else args.pitch
        yaw = 0.0 if args.reset else args.yaw
        if not (-85.0 <= pitch <= 85.0 and -180.0 <= yaw <= 180.0):
            parser.error("Use pitch in [-85, 85] and yaw in [-180, 180]")
        write_command(args.serial, path, f"head {pitch:g} {yaw:g}")
        print(f"head pitch={pitch:g} yaw={yaw:g}")
        return

    if args.operation == "hand":
        if not (30 <= args.ms <= 10000 and -1.0 <= args.x <= 1.0 and -1.0 <= args.y <= 1.0):
            parser.error("Use 30..10000 ms and x/y in [-1, 1]")
        write_command(args.serial, path, f"hand {args.hand} {args.ms} {args.x} {args.y} {int(args.pinch)}",
                      wait_consumed=True)
        if not args.nowait:
            time.sleep(args.ms / 1000.0 + 0.2)
        return

    if args.operation == "hand-click":
        if not (0 <= args.hover_ms <= 5000 and 30 <= args.click_ms <= 10000 and 30 <= args.release_ms <= 10000):
            parser.error("Invalid duration (ms)")
        if not (-1.0 <= args.x <= 1.0 and -1.0 <= args.y <= 1.0):
            parser.error("Use x/y in [-1, 1]")
        total_ms = min(10000, args.hover_ms + args.click_ms + args.release_ms + 3000)
        write_command(args.serial, path, f"hand {args.hand} {total_ms} {args.x} {args.y} 0", wait_consumed=True)
        if args.hover_ms > 0:
            time.sleep(args.hover_ms / 1000.0)
        write_command(args.serial, path, f"hand {args.hand} {min(10000, args.click_ms + 2500)} {args.x} {args.y} 1",
                      wait_consumed=True)
        time.sleep(args.click_ms / 1000.0)
        write_command(args.serial, path, f"hand {args.hand} {args.release_ms} {args.x} {args.y} 0",
                      wait_consumed=True)
        time.sleep(args.release_ms / 1000.0 + 0.15)
        new = read_events(args.serial)[len(lines):]
        for line in new:
            print(line)
        expected = f"DEBUG input simulated hand {args.hand} pinch"
        if not any(line.endswith(expected) for line in new):
            raise SystemExit(f"No simulated hand pinch was read for '{args.hand}'")
        return

    if args.operation == "ui-only":
        write_command(args.serial, path, "ui-only")
        return

    if args.operation == "layers":
        print("\n".join(dump_layers(args.serial, path)))
        return

    if args.operation == "hover":
        if actions.get(args.action) != 4:
            parser.error(f"Action '{args.action}' is not a pose action")
        if not (30 <= args.ms <= 10000 and -1 <= args.x <= 1 and -1 <= args.y <= 1):
            parser.error("Use 30..10000 ms and x/y in [-1, 1]")
        pose_lines = pose_commands(actions, args.x, args.y, args.ms,
                                   args.hand, args.action, not args.no_grip)
        write_command(args.serial, path, pose_lines, wait_consumed=True)
        if not args.nowait:
            time.sleep(args.ms / 1000.0 + 0.2)
        return

    if args.operation == "click":
        if actions.get(args.aim_action) != 4:
            parser.error(f"Aim action '{args.aim_action}' is not a pose action")
        if actions.get(args.click_action) not in (1, 2):
            parser.error(f"Click action '{args.click_action}' is not a button/float action")
        for extra in args.also:
            if actions.get(extra) not in (1, 2):
                parser.error(f"--also action '{extra}' is not a button/float action")
        if not (30 <= args.hold_ms <= 10000 and 30 <= args.click_ms <= 10000 and 0 <= args.hover_ms <= 5000):
            parser.error("Invalid duration (ms)")
        if not (-1 <= args.x <= 1 and -1 <= args.y <= 1):
            parser.error("Use x/y in [-1, 1]")
        if args.hold_ms < args.hover_ms + args.click_ms + 200:
            parser.error("--hold-ms must cover hover, click and at least 200 ms for release")
        pose_lines = pose_commands(actions, args.x, args.y, args.hold_ms,
                                   args.hand, args.aim_action, not args.no_grip)
        write_command(args.serial, path, pose_lines, wait_consumed=True)
        if args.hover_ms > 0:
            time.sleep(args.hover_ms / 1000.0)
        press_lines = press_commands(actions, args.click_ms, args.hand, args.click_action, args.also)
        write_command(args.serial, path, press_lines, wait_consumed=True)
        time.sleep(args.click_ms / 1000.0 + 0.35)
        new = read_events(args.serial)[len(lines):]
        for line in new:
            print(line)
        if not any(line.endswith("DEBUG input simulated " + args.click_action) for line in new):
            raise SystemExit(f"No simulated state was read for '{args.click_action}'")
        return

    # raw 'send'
    if actions.get(args.action) not in ACTION_TYPES:
        parser.error("Select a listed input action")
    if not (30 <= args.ms <= 10000 and -1 <= args.x <= 1 and -1 <= args.y <= 1):
        parser.error("Use 30..10000 ms and values in [-1,1]")
    if args.controller and (actions[args.action] != 4 or args.hand == "any"):
        parser.error("--controller needs a pose action and --hand left or right")
    data = f"{args.action} {args.hand} {args.ms} {args.x} {args.y} {int(args.controller)}"
    write_command(args.serial, path, data)
    if args.nowait:
        return
    time.sleep(args.ms / 1000.0 + 0.5)
    new = read_events(args.serial)[len(lines):]
    for line in new:
        print(line)
    if not any(line.endswith("DEBUG input simulated " + args.action) for line in new):
        if any("pose orientation unavailable" in line for line in new):
            raise SystemExit("The game queried a pose with no valid orientation. "
                             "For a virtual controller use --controller with --hand left or right.")
        raise SystemExit("No simulated state was read by the game")


if __name__ == "__main__":
    main()
