param(
    [Parameter(Mandatory = $true)][string]$Apk,
    [Parameter(Mandatory = $true)][string]$Version,
    [string]$ReleaseNotes = "",
    [string]$OutputDir = "",
    [switch]$PrepareOnly,
    [switch]$Force
)

$ErrorActionPreference = "Stop"
if ($Version -notmatch '^\d+\.\d+\.\d+$') {
    throw "Version must be MAJOR.MINOR.PATCH (got '$Version')."
}

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$arctrlScripts = "C:\games\arlinux\third_party\arctrl\scripts"
$signer = Join-Path $arctrlScripts "sign-android-release-apk.ps1"
$verifier = Join-Path $arctrlScripts "verify-android-release-signature.ps1"
if (!(Test-Path -LiteralPath $signer)) { throw "Missing release signer: $signer" }
if (!(Test-Path -LiteralPath $verifier)) { throw "Missing signature verifier: $verifier" }

$bucket = if ($env:XRDROID_R2_BUCKET) { $env:XRDROID_R2_BUCKET } else { "arctrl-downloads" }
$domain = if ($env:XRDROID_DOWNLOAD_DOMAIN) { $env:XRDROID_DOWNLOAD_DOMAIN } else { "download.biggerdroid.com" }
$publicPath = "xrdroid-pico/android"
$pageUrl = "https://xrdroid.com/"

$apkPath = (Resolve-Path -LiteralPath $Apk).Path
$staging = if ($OutputDir) { $OutputDir } else { Join-Path $repoRoot "build\release\android\$Version" }
New-Item -ItemType Directory -Force -Path $staging | Out-Null

# Compute Android versionCode matching tools/android/build_apk.py.
$parts = $Version.Split('.') | ForEach-Object { [int]$_ }
$versionCode = $parts[0] * 1000000 + $parts[1] * 1000 + $parts[2]

# Sign a copy with the original XRdroid release key (connect-screen.jks).
$signedTemp = Join-Path $staging "xrdroid-signing-temp.apk"
Copy-Item -LiteralPath $apkPath -Destination $signedTemp -Force
& $signer -Apk $signedTemp
if ($LASTEXITCODE -ne 0) { throw "Release signing failed." }

# Confirm 16 KiB native-library alignment stayed intact after signing.
$sdk = if ($env:ANDROID_HOME) { $env:ANDROID_HOME } elseif ($env:ANDROID_SDK_ROOT) { $env:ANDROID_SDK_ROOT } else { "C:\tools\android-sdk" }
$zipalign = Get-ChildItem -LiteralPath (Join-Path $sdk "build-tools") -Directory |
    Sort-Object { [version]$_.Name } -Descending |
    ForEach-Object { Join-Path $_.FullName "zipalign.exe" } |
    Where-Object { Test-Path -LiteralPath $_ } |
    Select-Object -First 1
if (!$zipalign) { throw "zipalign.exe not found under $sdk/build-tools." }
& $zipalign -c -P 16 4 $signedTemp | Out-Null
if ($LASTEXITCODE -ne 0) { throw "16 KiB zipalign check failed after signing." }

$sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $signedTemp).Hash.ToLowerInvariant()
$size = (Get-Item -LiteralPath $signedTemp).Length
$name = "xrdroid-v$Version-$($sha.Substring(0, 12)).apk"
$finalApk = Join-Path $staging $name
Move-Item -LiteralPath $signedTemp -Destination $finalApk -Force

$apkUrl = "https://$domain/$publicPath/$name"
if (!$ReleaseNotes) {
    $notesFile = Join-Path $repoRoot "scripts\release-notes\xrdroid-$Version.txt"
    if (Test-Path -LiteralPath $notesFile) {
        $ReleaseNotes = (Get-Content -Raw -Encoding utf8NoBOM -LiteralPath $notesFile).TrimEnd("`r", "`n")
    }
}
$manifest = [ordered]@{
    versionCode = $versionCode
    versionName = $Version
    apkUrl = $apkUrl
    pageUrl = $pageUrl
    sha256 = $sha
    sizeBytes = $size
    minSdk = 29
    releaseNotes = $ReleaseNotes
    force = [bool]$Force
}
$manifestPath = Join-Path $staging "latest.json"
$manifest | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8NoBOM -LiteralPath $manifestPath

Write-Host "Prepared XRdroid $Version (code $versionCode)"
Write-Host "  APK:      $finalApk"
Write-Host "  Manifest: $manifestPath"
Write-Host "  Size:     $size bytes"
Write-Host "  SHA-256:  $sha"
Write-Host "  URL:      $apkUrl"

if ($PrepareOnly) { return }

$npx = (Get-Command npx.cmd -ErrorAction Stop).Source
function Invoke-Wrangler([string[]]$Arguments) {
    & $npx --yes wrangler@4.132.0 @Arguments
    if ($LASTEXITCODE -ne 0) { throw "wrangler failed with exit code $LASTEXITCODE" }
}

function Test-PublicApk([System.Net.Http.HttpClient]$Client) {
    $deadline = [System.Threading.CancellationTokenSource]::new([TimeSpan]::FromMinutes(3))
    try {
        $req = [System.Net.Http.HttpRequestMessage]::new([System.Net.Http.HttpMethod]::Head, $apkUrl)
        try {
            $head = $Client.Send($req, [System.Net.Http.HttpCompletionOption]::ResponseHeadersRead, $deadline.Token)
            try {
                if ($head.StatusCode -eq [System.Net.HttpStatusCode]::NotFound) { return $false }
                [void]$head.EnsureSuccessStatusCode()
                if ($head.Content.Headers.ContentLength -ne $size) {
                    throw "Public APK size mismatch at $apkUrl"
                }
            } finally { $head.Dispose() }
        } finally { $req.Dispose() }
        $stream = $Client.GetStreamAsync($apkUrl, $deadline.Token).GetAwaiter().GetResult()
        try {
            $actual = [System.Security.Cryptography.SHA256]::HashDataAsync($stream, $deadline.Token).AsTask().GetAwaiter().GetResult()
            if ([Convert]::ToHexString($actual).ToLowerInvariant() -ne $sha) {
                throw "Public APK SHA-256 mismatch at $apkUrl"
            }
        } finally { $stream.Dispose() }
        return $true
    } finally { $deadline.Dispose() }
}

$http = [System.Net.Http.HttpClient]::new()
try {
    if (Test-PublicApk $http) {
        Write-Host "Verified existing public APK: $name"
    } else {
        Invoke-Wrangler @(
            'r2', 'object', 'put', "$bucket/$publicPath/$name", '--remote',
            '--file', $finalApk,
            '--content-type', 'application/vnd.android.package-archive',
            '--cache-control', 'public, max-age=31536000, immutable'
        )
        if (!(Test-PublicApk $http)) { throw "Uploaded APK verification failed: $apkUrl" }
    }
    Invoke-Wrangler @(
        'r2', 'object', 'put', "$bucket/$publicPath/latest.json", '--remote',
        '--file', $manifestPath,
        '--content-type', 'application/json; charset=utf-8',
        '--cache-control', 'public, max-age=60'
    )
    $manifestUrl = "https://$domain/$publicPath/latest.json"
    $live = $http.GetStringAsync($manifestUrl).GetAwaiter().GetResult() | ConvertFrom-Json
    if ($live.versionName -ne $Version -or $live.versionCode -ne $versionCode -or $live.sha256 -ne $sha) {
        throw "Live manifest mismatch at $manifestUrl"
    }
} finally {
    $http.Dispose()
}

Write-Host "Published XRdroid $Version successfully."
Write-Host "  Manifest: https://$domain/$publicPath/latest.json"
Write-Host "  APK:      $apkUrl"
