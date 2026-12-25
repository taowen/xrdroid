param([Parameter(Mandatory=$true)][string]$Device, [ValidateSet("binding","service","ordered","lateordered","retryservice","fallback","constructor","rollback","panelrollback","displaced","provider","lateprovider","lateempty","activity","connectivity","retryregistration","panel","webview","webroute","diagnostics","dex","renderer","paths","selection","lease","immersive","quest")][string]$Suite="service",
    [string]$HostApk)
$ErrorActionPreference = 'Stop'
$tools = Join-Path $env:ANDROID_HOME 'build-tools/36.0.0'
$jar = Join-Path $env:ANDROID_HOME 'platforms/android-36/android.jar'
$work = Join-Path $env:TEMP ("xr-service-" + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory $work | Out-Null
$env:PATH = "$env:JAVA_HOME/bin;$env:PATH"
function Assert-ProbeCommand([string]$Step) { if ($LASTEXITCODE) { throw "$Step failed ($LASTEXITCODE)" } }
function Build-ProbeApk([string]$Name) {
    $stage = Join-Path $work $Name
    New-Item -ItemType Directory $stage | Out-Null
    $src = Join-Path $PSScriptRoot $Name
    if (!$HostApk -and ($Name -eq 'host' -or $Suite -in 'immersive','quest')) {
        $build = "$PSScriptRoot/../../../build/windows-android-arm64"
        $version = (Select-String -Path "$build/CMakeCache.txt" -Pattern '^CMAKE_PROJECT_VERSION:STATIC=(.+)$').Matches.Groups[1].Value
        if (!$version) { throw 'Specify -HostApk or configure windows-android-arm64' }
        $HostApk = "$build/apk/venture-$version-android-arm64.apk"
    }
    $assets = @()
    if ($Name -eq 'runner') { $assets = @('-A', "$work/assets") }
    $manifest = "$src/AndroidManifest.xml"
    if ($Suite -eq 'connectivity' -and $Name -in 'host','guest') {
        $xml = (Get-Content -Raw $manifest).Replace('<application ',
            '<uses-permission android:name="android.permission.ACCESS_NETWORK_STATE"/><uses-permission android:name="android.permission.INTERNET"/><application ')
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'guest' -and $Suite -eq 'binding') {
        $xml = (Get-Content -Raw $manifest).Replace('</application>',
            '<service android:name=".Probe$Instance" android:process=":worker" android:isolatedProcess="true" android:exported="false"/>
             <service android:name=".Probe$Nested" android:process=":worker" android:exported="false">
               <intent-filter><action android:name="fixture.NESTED"/></intent-filter>
             </service></application>')
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'guest' -and $Suite -eq 'diagnostics') {
        $manifest = "$stage/AndroidManifest.xml"
        $xml = (Get-Content -Raw "$src/AndroidManifest.xml").Replace(
            '<activity android:name=".Entry" android:exported="false"/>',
            '<activity android:name=".Entry" android:exported="true"><intent-filter>
             <action android:name="android.intent.action.MAIN"/>
             <category android:name="android.intent.category.LAUNCHER"/>
             </intent-filter></activity>')
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'guest' -and $Suite -eq 'immersive') { $manifest = "$src/immersive/AndroidManifest.xml" }
    if ($Name -eq 'guest' -and $Suite -eq 'quest') {
        $manifest = "$stage/AndroidManifest.xml"
        $xml = Get-Content -Raw "$src/immersive/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, ($xml -replace '<meta-data android:name="pvr.app.type".*?/>',''))
        $layers = "$stage/assets/openxr/1/api_layers/implicit.d"
        New-Item -ItemType Directory -Path $layers -Force | Out-Null
        $source = [IO.Compression.ZipFile]::OpenRead((Resolve-Path $HostApk).Path)
        try {
            [IO.Compression.ZipFileExtensions]::ExtractToFile(
                $source.GetEntry('assets/quest_layer/venture_quest_layer.json'), "$layers/venture_quest_layer.json")
        } finally { $source.Dispose() }
        $assets = @('-A', "$stage/assets")
    }
    if ($Name -eq 'guest' -and $Suite -eq 'lateempty') {
        $xml = (Get-Content -Raw $manifest).Replace(
            ' android:initOrder=', ' android:enabled="false" android:initOrder=')
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'guest' -and $Suite -eq 'panel') {
        # Keep explicit main-process components but no primary NC1 action.
        $xml = (Get-Content -Raw $manifest).Replace(
            '<intent-filter><action android:name="com.xrdroid.fixture.PRIMARY_MAIL"/></intent-filter>', '')
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'guest' -and $Suite -in 'ordered','lateordered','retryservice') {
        # Exercise the receiver-only hardware acceleration bit with a clear input.
        $xml = (Get-Content -Raw $manifest).Replace('<application ', '<application android:hardwareAccelerated="false" ')
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    $process = switch ($Suite) {
        'dex' { ':dex' }
        'renderer' { ':wvr0' }
        'binding' { ':stub1' }
        'panelrollback' { ':actstub1' }
        { $_ -in 'fallback','constructor','rollback','displaced','provider','paths','selection' } { ':stub1' }
        default { ':venture' }
    }
    if ($Name -eq 'runner' -and $Suite -ne 'service') {
        $xml = (Get-Content -Raw $manifest).Replace("com.xrdroid.venture","com.xrdroid.fixturehost")
        $xml = $xml.Replace(':venture', $process)
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    if ($Name -eq 'host' -and $process -ne ':venture') {
        $xml = (Get-Content -Raw $manifest).Replace(':venture', $process)
        $manifest = "$stage/AndroidManifest.xml"
        [IO.File]::WriteAllText($manifest, $xml)
    }
    $resources = @()
    if (Test-Path "$src/res") { $resources = @('-S', "$src/res") }
    & "$tools/aapt.exe" package -f -M $manifest -I $jar @assets @resources -F "$stage/base.apk"
    Assert-ProbeCommand 'manifest'
    if ($Name -eq 'host') {
        # Same DEX, assets and native libraries, distinct UID and data directory.
        $source = [IO.Compression.ZipFile]::OpenRead((Resolve-Path $HostApk).Path)
        if ($Suite -in 'immersive','quest') {
            $cache = "$PSScriptRoot/../../../build/windows-android-arm64/CMakeCache.txt"
            $sdk = (Select-String -Path $cache -Pattern '^OPENXR_SOURCE_DIR:STATIC=(.+)$').Matches.Groups[1].Value
            $cc = "$env:VENTURE_ANDROID_NDK/toolchains/llvm/prebuilt/windows-x86_64/bin/clang.exe"
            $loader = "$work/assets/libopenxr_loader.so"
            try {
                [IO.Compression.ZipFileExtensions]::ExtractToFile(
                    $source.GetEntry('assets/game/lib/arm64-v8a/libopenxr_loader.so'), $loader)
                if ($Suite -eq 'quest') {
                    [IO.Compression.ZipFileExtensions]::ExtractToFile(
                        $source.GetEntry('assets/quest_layer/libventure_quest_layer.so'), "$work/assets/libventure_quest_layer.so")
                }
                & $cc --target=aarch64-linux-android29 -shared -fPIC -Wall -Werror "-I$sdk/include" `
                    "$PSScriptRoot/guest/immersive/probe.c" $loader -lEGL -lGLESv3 '-Wl,--no-undefined' -o "$work/assets/libxrprobe.so"
                Assert-ProbeCommand 'OpenXR guest'
            } catch { $source.Dispose(); throw }
        }
        try {
            $target = [IO.Compression.ZipFile]::Open("$stage/base.apk", [IO.Compression.ZipArchiveMode]::Update)
            try {
                foreach ($entry in $source.Entries) {
                    if ($entry.FullName -notmatch '^(classes[0-9]*[.]dex$|assets/|lib/)') { continue }
                    $part = $target.CreateEntry($entry.FullName,[IO.Compression.CompressionLevel]::NoCompression)
                    $inputStream = $entry.Open()
                    $outputStream = $part.Open()
                    try { $inputStream.CopyTo($outputStream) }
                    finally { $outputStream.Dispose(); $inputStream.Dispose() }
                }
            } finally { $target.Dispose() }
        } finally { $source.Dispose() }
    } else {
        $sources = (Get-ChildItem "$src/*.java").FullName
        if ($Name -eq 'guest' -and $Suite -in 'immersive','quest') {
            $sources = "$src/immersive/Immersive.java"
        }
        $classes = "$stage/classes"
        & "$env:JAVA_HOME/bin/javac.exe" --release 11 -cp $jar -d $classes $sources
        Assert-ProbeCommand 'javac'
        # A single input avoids the Windows batch command length limit.
        & "$env:JAVA_HOME/bin/jar.exe" --create --file "$stage/input.jar" -C $classes .
        Assert-ProbeCommand 'package classes'
        & "$tools/d8.bat" --lib $jar --min-api 29 --output $stage "$stage/input.jar"
        Assert-ProbeCommand 'd8'
        Push-Location $stage
        try { & "$tools/aapt.exe" add base.apk classes.dex; Assert-ProbeCommand 'DEX' }
        finally { Pop-Location }
    }
    & "$tools/zipalign.exe" -P 16 -f 4 "$stage/base.apk" "$stage/aligned.apk"
    Assert-ProbeCommand 'align'
    & "$tools/apksigner.bat" sign --ks $env:VENTURE_APK_KEYSTORE --ks-key-alias $env:VENTURE_APK_KEY_ALIAS --ks-pass env:VENTURE_APK_KEYSTORE_PASS --out "$work/$Name.apk" "$stage/aligned.apk"
    Assert-ProbeCommand 'sign'
}
Build-ProbeApk guest
New-Item -ItemType Directory "$work/assets" | Out-Null
Copy-Item "$work/guest.apk" "$work/assets/"
if ($Suite -ne 'service') { Build-ProbeApk host }
Build-ProbeApk runner
$processes = adb -s $Device shell ps -A
Assert-ProbeCommand 'ps'
if ($processes -match 'com.xrdroid.venture:(act|svc|rcv)?stub') { throw 'guest active' }
$package = 'com.xrdroid.serviceprobe'
# pm path exits 1 both for an absent package and for some transport errors.
# List once so a failed device query cannot silently permit an installation.
$existing = @(adb -s $Device shell pm list packages com.xrdroid.)
Assert-ProbeCommand 'list existing probe packages'
if ($Suite -in 'fallback','provider' -and $existing -contains 'package:com.xrdroid.fixture') {
    throw 'component state test needs the guest to be an uninstalled archive'
}
if ($existing -contains "package:$package") { throw 'probe package already exists, refusing to replace' }
$fixture = 'com.xrdroid.fixturehost'
$installed = $false
$runner = $false
try {
    if ($Suite -ne 'service') {
        if ($existing -contains "package:$fixture") { throw 'fixture host exists' }
        adb -s $Device install --no-incremental "$work/host.apk"
        Assert-ProbeCommand 'install isolated fixture host'
        $installed = $true
    }
    adb -s $Device install --no-incremental "$work/runner.apk"
    Assert-ProbeCommand 'install probe'
    $runner = $true
    $phases = switch ($Suite) {
        'lease' { 'leaseSeed','lease' }
        'panel' { 'panel','panelReleased' }
        default { $Suite }
    }
    foreach ($phase in $phases) {
        if ($phase -eq 'panelReleased') {
            adb -s $Device shell am force-stop $fixture
            Assert-ProbeCommand 'stop isolated panel owner'
        }
        if ($Suite -in 'webview','webroute','lateempty','lateprovider') {
            $since = (adb -s $Device shell date +%s.000).Trim()
        }
        $report = adb -s $Device shell am instrument -w -r -e suite $phase "$package/.Run"
        $report
        Assert-ProbeCommand 'instrumentation'
        if (-not ($report -match 'INSTRUMENTATION_RESULT: status=PASS') -or
            -not ($report -match 'INSTRUMENTATION_CODE: -1')) { throw 'device lifecycle check failed' }
        if ($Suite -in 'lateempty','lateprovider') {
            $worker = [regex]::Match(($report -join ' '), 'early-worker/([0-9]+)/').Groups[1].Value
            if (!$worker) { throw 'missing cold worker PID' }
            $logs = adb -s $Device logcat -d -T $since --pid=$worker -s XrGame
            Assert-ProbeCommand 'worker NC1 logs'
            $lookup = $logs -match 'nativeExc\(1\) archive lookup package=com\.xrdroid\.fixture panel=0 '
            $deferred = $logs -match 'nativeExc\(1\) deferred worker archive after reselection'
            $lookup
            $deferred
            if ($Suite -eq 'lateempty' -and ($lookup -or !$deferred)) { throw 'worker used another selection' }
            if ($Suite -eq 'lateprovider' -and (!$lookup -or $deferred)) { throw 'worker lost its own selection' }
        }
        if ($Suite -in 'webview','webroute') {
            $worker = [regex]::Match(($report -join ' '), 'guest-webview-visual/([0-9]+)').Groups[1].Value
            if (!$worker) { throw 'missing guest WebView visual callback' }
            $logs = adb -s $Device logcat -d -T $since -v threadtime -s XrGame XrWebProbe
            Assert-ProbeCommand 'WebView logs'
            $route = $logs -match "\s$worker\s+\d+\s+I XrGame\s*: WebView route slot=\d package=com\.xrdroid\.fixture$"
            $bound = $logs -match 'NC16 bound package=com\.xrdroid\.fixture service='
            $route
            $bound
            $logs -match "\s$worker\s+\d+\s+I XrWebProbe"
            if ($Suite -eq 'webroute' -and (!$route -or !$bound)) { throw 'missing renderer route or NC16 binding' }
            if ($Suite -eq 'webroute' -and (!($route -match 'slot=0 ') -or
                    !($bound -match 'SandboxedProcessService0$'))) { throw 'first Chromium service did not bind' }
            if ($Suite -eq 'webview' -and ($route -or $bound)) { throw 'default route unexpectedly used NC16' }
        }
        if ($Suite -in 'immersive','quest') {
            $worker = [regex]::Match(($report -join ' '), 'immersive-created/([0-9]+)').Groups[1].Value
            if (!$worker) { throw 'missing immersive PID' }
            $logs = adb -s $Device logcat -d --pid=$worker -s XrGame OpenXR-Loader VentureQuestLayer
            Assert-ProbeCommand 'OpenXR logs'
            $count = if ($Suite -eq 'quest') { 1 } else { 0 }
            foreach ($pattern in @('currentApplication verified=immersive-host',
                    "LoaderInstance::CreateInstance succeeded with $count layers enabled")) {
                if (!($logs -match $pattern)) { throw "missing worker log $pattern" }
                $logs -match $pattern
            }
            if ($Suite -eq 'quest') {
                foreach ($pattern in @('succeeded loading layer XR_APILAYER_VENTURE_quest_compat',
                        'Bound Android window owner for XR instance')) {
                    if (!($logs -match $pattern)) { throw "missing layer log $pattern" }
                    $logs -match $pattern
                }
            }
        }
    }
} finally {
    try {
        if ($runner) {
            adb -s $Device uninstall $package
            Assert-ProbeCommand 'uninstall probe'
        }
    } finally {
        if ($installed -and !$env:XR_KEEP) {
            adb -s $Device uninstall $fixture
            Assert-ProbeCommand 'uninstall isolated fixture host'
        }
    }
}
