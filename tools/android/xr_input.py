"""Control Venture's opt-in simulated OpenXR actions on a connected headset."""
import argparse
import re
import subprocess
import time


ROOT = "/sdcard/Android/obb/com.xrdroid.venture/venture"
PROP = "debug.xrdroid.input"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("operation", choices=["on", "off", "list", "send"])
    parser.add_argument("action", nargs="?")
    parser.add_argument("--hand", choices=["any", "left", "right"], default="any")
    parser.add_argument("--controller", action="store_true", help="Use a virtual hand controller pose in base space")
    parser.add_argument("--nowait", action="store_true", help="Return once the game consumes the command")
    parser.add_argument("--ms", type=int, default=200)
    parser.add_argument("--x", type=float, default=1)
    parser.add_argument("--y", type=float, default=0)
    args = parser.parse_args()

    def shell(*parts):
        return subprocess.check_output(["adb", "-s", args.serial, "shell", *parts],
                                       encoding="utf-8", timeout=10).strip()

    if args.operation == "off":
        shell("setprop", PROP, "off")
        return
    pid = shell("pidof com.xrdroid.venture:stub1 || true")
    if not pid.isdecimal():
        lru = shell("dumpsys activity lru || true")
        match = re.search(r"\b(\d+):com\.xrdroid\.venture:stub1/", lru)
        if match:
            pid = match.group(1)
    if not pid.isdecimal():
        parser.error("Launch the game in Venture first")
    log = ROOT + "/questlayer.log"
    matches = re.findall(rf"^input debug session ({pid}-\d+) ",
                         shell(f"grep '^input debug session ' {log} || true"), re.M)
    if not matches:
        parser.error("No matching Venture OpenXR session")
    session = matches[-1]
    def read_events():
        return shell(f"grep -E 'DEBUG (input|pose)' {log} || true").splitlines()

    def parse_actions(event_lines):
        found = {}
        for line in event_lines:
            if "DEBUG input disabled" in line or "DEBUG input enabled" in line:
                found.clear()
            action = re.search(r"DEBUG input action ([a-z0-9_.-]+) type=(\d+)", line)
            if action:
                found[action[1]] = int(action[2])
        return found

    if args.operation == "on":
        shell("setprop", PROP, session)
    if shell("getprop", PROP) != session:
        parser.error("Run on for the current game first")
    lines = read_events()
    actions = parse_actions(lines)
    if args.operation == "on" and not actions:
        deadline = time.monotonic() + 3.0
        while not actions and time.monotonic() < deadline:
            time.sleep(.2)
            lines = read_events()
            actions = parse_actions(lines)
    if not actions:
        parser.error("No actions observed. Focus the game and retry list after xrSyncActions.")
    if args.operation != "send":
        for action, kind in actions.items():
            print(action, {1: "button", 2: "float", 3: "stick", 4: "pose"}.get(kind, "output"))
        return
    if actions.get(args.action) not in (1, 2, 3, 4):
        parser.error("Select a listed input action")
    if not (30 <= args.ms <= 10000 and -1 <= args.x <= 1 and -1 <= args.y <= 1):
        parser.error("Use 30..10000 ms and values in [-1,1]")
    path = f"{ROOT}/input-{session}.txt"
    if args.controller and (actions[args.action] != 4 or args.hand == "any"):
        parser.error("--controller needs a pose action and --hand left or right")
    data = f"{args.action} {args.hand} {args.ms} {args.x} {args.y} {int(args.controller)}"
    shell(f"test ! -e {path} && echo '{data}' > {path}.tmp && mv {path}.tmp {path}")
    if args.nowait:
        deadline = time.monotonic() + 1.0
        while time.monotonic() < deadline:
            if not shell(f"test -e {path} && echo pending || true"):
                return
            time.sleep(.05)
        shell(f"if test -e {path}; then unlink {path}; fi")
        raise SystemExit("Command was not consumed by the game")
    try:
        time.sleep(args.ms / 1000 + .5)
    finally:
        # Avoid a delayed press when a background game resumes.
        shell(f"if test -e {path}; then unlink {path}; fi")
    new = read_events()[len(lines):]
    for line in new:
        print(line)
    if not any(line.endswith("DEBUG input simulated " + args.action) for line in new):
        if any("pose orientation unavailable" in line for line in new):
            raise SystemExit("The game queried a pose with no valid orientation. "
                             "For a virtual controller use --controller with --hand left or right.")
        raise SystemExit("No simulated state was read by the game")


if __name__ == "__main__":
    main()
