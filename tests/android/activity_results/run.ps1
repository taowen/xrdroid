param([Parameter(Mandatory=$true)][string]$Device)
$ErrorActionPreference = 'Stop'
$src = 'src/launcher/platform/android/engine_port/host'
$sdk = $env:ANDROID_HOME
$jar = "$sdk/platforms/android-36/android.jar"
$cc = "$env:VENTURE_ANDROID_NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/aarch64-linux-android29-clang++.cmd"
$id = 'xr-results-' + [guid]::NewGuid().ToString('N')
$out = Join-Path $env:TEMP $id
New-Item -ItemType Directory $out | Out-Null
& $cc -std=c++20 -static-libstdc++ -shared -fPIC -I $src "$PSScriptRoot/probe.cpp" -o "$out/libresults.so"
if ($LASTEXITCODE) { throw 'NDK build failed' }

& "$env:JAVA_HOME/bin/javac.exe" --release 11 -cp $jar -d $out "$PSScriptRoot/Run.java"
if ($LASTEXITCODE) { throw 'javac failed' }
$classes = (Get-ChildItem "$out/com" -Recurse -Filter '*.class').FullName
& "$sdk/build-tools/36.0.0/d8.bat" --lib $jar --min-api 29 --output $out $classes
if ($LASTEXITCODE) { throw 'd8 failed' }
$remote = "/data/local/tmp/$id"
adb -s $Device shell "mkdir $remote"
if ($LASTEXITCODE) { throw 'mkdir failed' }
try {
    adb -s $Device push "$out/libresults.so" "$out/classes.dex" "$remote/"
    if ($LASTEXITCODE) { throw 'push failed' }
    $report = adb -s $Device shell "cd $remote && chmod 444 classes.dex && CLASSPATH=$remote/classes.dex timeout 10 app_process /system/bin com.xrdroid.results.Run $remote"
    $report
    if ($LASTEXITCODE -or @($report | Select-String '^PASS ').Count -ne 2) {
        throw 'result test failed'
    }
} finally {
    adb -s $Device shell "cd $remote && rm -f libresults.so classes.dex && rmdir $remote"
}
