param([Parameter(Mandatory=$true)][string]$Device)
$ErrorActionPreference = 'Stop'
$src = 'src/launcher/platform/android/engine_port/service'
$java = 'src/android_app/java/com'
$sdk = $env:ANDROID_HOME
$jar = "$sdk/platforms/android-36/android.jar"
$cc = "$env:VENTURE_ANDROID_NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android29-clang++.cmd"
$id = 'xr-worker-' + [guid]::NewGuid().ToString('N')
$out = Join-Path $env:TEMP $id
New-Item -ItemType Directory $out | Out-Null
& $cc -std=c++20 -static-libstdc++ -shared -fPIC -I $src "$PSScriptRoot/worker.cpp" "$src/connection.cpp" -lbinder_ndk -llog -o "$out/libworker.so"
if ($LASTEXITCODE) { throw 'NDK build failed' }

# Isolate the production main-looper consumer. No Android service is installed.
$stub = Get-Content "$java/sanbuff/stub/StubService.java" -Raw
$i = $stub.IndexOf('    private static boolean postPoolStop(')
$k = $stub.IndexOf('    private static native void consumePoolStop(')
if ($i -lt 0 -or $k -le $i) { throw 'StubService consumer not found' }
@"
package com.sanbuff.stub;
import android.os.*;
import android.util.Log;
public class StubService {
$($stub.Substring($i, $k - $i))
    static void consumePoolStop(long value) { throw new AssertionError(value); }
}
"@ | Set-Content "$out/StubService.java" -Encoding ascii
& "$env:JAVA_HOME/bin/javac.exe" --release 11 -cp $jar -d $out "$out/StubService.java" "$PSScriptRoot/Worker.java" "$java/xrdroid/venture/XrServiceConnection.java"
if ($LASTEXITCODE) { throw 'javac failed' }
$classes = (Get-ChildItem "$out/com" -Recurse -Filter '*.class').FullName
& "$sdk/build-tools/36.0.0/d8.bat" --lib $jar --min-api 29 --output $out $classes
if ($LASTEXITCODE) { throw 'd8 failed' }
$remote = "/data/local/tmp/$id"
adb -s $Device shell "mkdir $remote"
if ($LASTEXITCODE) { throw 'mkdir failed' }
try {
    adb -s $Device push "$out/libworker.so" "$out/classes.dex" "$remote/"
    if ($LASTEXITCODE) { throw 'push failed' }
    adb -s $Device shell "cd $remote && chmod 444 classes.dex && CLASSPATH=$remote/classes.dex timeout 10 app_process /system/bin com.xrdroid.venture.Worker $remote"
    if ($LASTEXITCODE) { throw 'worker test failed' }
} finally {
    adb -s $Device shell "cd $remote && rm -f libworker.so classes.dex pool.ipc xr-service-{1,2,3,4,5,6,7,8,9,10} && rmdir $remote"
}
