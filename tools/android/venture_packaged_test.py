"""Run a release-APK class-loader and file-view test without installing an APK."""
import argparse
import hashlib
import os
from pathlib import Path
import re
import subprocess
import tempfile
import zipfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--serial", required=True)
    parser.add_argument("--apk", type=Path, required=True)
    parser.add_argument("--build", type=Path, default=Path("build/windows-android-arm64"))
    parser.add_argument("--api", default="36")
    parser.add_argument("--build-tools", default="36.0.0")
    args = parser.parse_args()
    sdk = Path(os.environ["ANDROID_HOME"])
    jdk = Path(os.environ["JAVA_HOME"])
    platform = sdk / "platforms" / ("android-" + args.api)
    tools = sdk / "build-tools" / args.build_tools
    app = args.build / "src/android_app"
    fixture = app / "sandbox/default-probe.apk"
    native = args.build / "test_game/testgame-arm64-v8a.apk"
    java = Path("tests/android/sandbox_assets/PackagedGuestTest.java")
    adb = [str(sdk / "platform-tools/adb"), "-s", args.serial]

    def shell(command):
        result = subprocess.run([*adb, "shell", command], text=True, stdout=subprocess.PIPE, timeout=45)
        if result.returncode:
            raise RuntimeError(f"Device command failed ({result.returncode}): {result.stdout}")
        return result.stdout.strip()

    def push(path, target):
        result = subprocess.run([*adb, "push", path, target], timeout=90, text=True, capture_output=True)
        if result.returncode:
            raise RuntimeError(result.stderr)

    if shell("getprop ro.product.cpu.abi") != "arm64-v8a":
        raise RuntimeError("This test requires arm64 Android")
    shell("test -r /system/framework/android.test.mock.jar")
    log = ["Venture SHA-256 " + hashlib.sha256(args.apk.read_bytes()).hexdigest()]
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        android = platform / "android.jar"
        mock = platform / "optional/android.test.mock.jar"
        classes = app / "apk-work/classes-app"
        cp = os.pathsep.join(map(str, (android, mock, classes)))
        subprocess.run([jdk / "bin/javac", "--release", "11", "-cp", cp, "-d", work, java,
                        java.with_name("SandboxSessionTest.java")], check=True)
        subprocess.run([jdk / "bin/java", "-cp", tools / "lib/d8.jar", "com.android.tools.r8.D8",
                        "--min-api", "30", "--lib", android, "--lib", mock, "--classpath", classes,
                        "--output", work, *work.rglob("*.class")], check=True)
        lib = "libxrdroid_seccomp.so"
        with zipfile.ZipFile(args.apk) as z:
            (work / lib).write_bytes(z.read("lib/arm64-v8a/" + lib))
        root = shell("mktemp -d /data/local/tmp/venture-runtime.XXXXXX")
        if not re.fullmatch(r"/data/local/tmp/venture-runtime\.[A-Za-z0-9]{6}", root):
            raise RuntimeError("Unexpected device temporary path")
        try:
            push(args.apk, root + "/venture.apk")
            shell(f"mkdir {root}/native")
            push(native, root + "/native/base.apk")
            push(work / lib, root + "/" + lib)
            push(work / "classes.dex", root + "/classes.dex")
            shell(f"cd {root} && chmod 400 classes.dex venture.apk")
            packages = ("org.example.defaultprobe", "org.example.otherprobe")
            for pkg in packages:
                build = f"{root}/files/virtual/{pkg}/1-a"
                shell(f"mkdir -p {build}")
                push(fixture, build + "/base.apk")
                shell(f"chmod 400 {build}/base.apk")
            for phase in ("create", "restore", "apk-only"):
                for pkg in packages:
                    line = shell(f"CLASSPATH={root}/classes.dex:{root}/venture.apk:/system/framework/android.test.mock.jar "
                                 f"app_process /system/bin com.xrdroid.sandbox.PackagedGuestTest {root} {pkg} {phase}")
                    if "PASS packaged DEX/JNI" not in line:
                        raise RuntimeError(line)
                    print(line)
                    log.append(line)
            shell(f"cd {root} && test ! -s obb/main.obb && test ! -s obb/patch.obb && test ! -e files/save "
                  f"&& test ! -e files/sym && test ! -e files/tmp-ops && test ! -e files/tmp-link "
                  f"&& test ! -e external/ext-save && test ! -e external-cache/ext-cache")
        finally:
            shell(f"rm -r {root}")
    (args.build / "packaged-runtime.log").write_text("\n".join(log) + "\n", encoding="utf-8")


if __name__ == "__main__":
    main()
