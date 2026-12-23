param([Parameter(Mandatory=$true)][string]$Device)
$ErrorActionPreference = 'Stop'
$src = 'src/android_app/java/com/xrdroid/venture'
$sdk = $env:ANDROID_HOME
$jar = "$sdk/platforms/android-36/android.jar"
$id = 'xr-observers-' + [guid]::NewGuid().ToString('N')
$out = Join-Path $env:TEMP $id
New-Item -ItemType Directory $out | Out-Null
& "$env:JAVA_HOME/bin/javac.exe" --release 11 -cp $jar -d $out "$PSScriptRoot/Run.java" "$src/XrLocalObservers.java"
if ($LASTEXITCODE) { throw 'javac failed' }
$classes = (Get-ChildItem "$out/com" -Recurse -Filter '*.class').FullName
& "$sdk/build-tools/36.0.0/d8.bat" --lib $jar --min-api 29 --output $out $classes
if ($LASTEXITCODE) { throw 'd8 failed' }
$remote = "/data/local/tmp/$id"
adb -s $Device shell "mkdir $remote"
if ($LASTEXITCODE) { throw 'mkdir failed' }
try {
    adb -s $Device push "$out/classes.dex" "$remote/"
    if ($LASTEXITCODE) { throw 'push failed' }
    $report = adb -s $Device shell "cd $remote && chmod 444 classes.dex && CLASSPATH=$remote/classes.dex timeout 10 app_process /system/bin com.xrdroid.venture.Run $remote"
    $report
    if ($LASTEXITCODE -or @($report | Select-String '^PASS ').Count -ne 1) {
        throw 'observer test failed'
    }
} finally {
    adb -s $Device shell "cd $remote && rm -f classes.dex && rmdir $remote"
}
