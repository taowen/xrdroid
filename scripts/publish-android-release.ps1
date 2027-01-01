param(
    [switch]$PrepareOnly,
    [string]$PublishPreparedVersion,
    [string]$ApkPath,
    [switch]$Force
)

$ErrorActionPreference = "Stop"
if ($PrepareOnly -and $PublishPreparedVersion) {
    throw "PrepareOnly and PublishPreparedVersion are mutually exclusive."
}

$root = Split-Path -Parent $PSScriptRoot
$cmakeLists = Join-Path $root "CMakeLists.txt"
$cmakeText = Get-Content -Raw -LiteralPath $cmakeLists
if ($cmakeText -notmatch 'set\(XRDROID_ANDROID_VERSION\s+"(\d+\.\d+\.\d+)"\)') {
    throw "Could not read XRDROID_ANDROID_VERSION from $cmakeLists"
}
$projectVersion = $Matches[1]

$bucket = if ($env:ARCTRL_R2_BUCKET) { $env:ARCTRL_R2_BUCKET } else { "arctrl-downloads" }
$domain = if ($env:ARCTRL_DOWNLOAD_DOMAIN) { $env:ARCTRL_DOWNLOAD_DOMAIN } else { "download.biggerdroid.com" }
$publicPath = "xrdroid-pico/android"
$pageUrl = if ($env:XRDROID_DOWNLOAD_PAGE_URL) { $env:XRDROID_DOWNLOAD_PAGE_URL } else { "https://xrdroid.com/" }
$minSdk = 29

function Invoke-Checked([string]$FilePath, [string[]]$Arguments) {
    & $FilePath @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$FilePath failed with exit code $LASTEXITCODE" }
}

function Get-AndroidVersionCode([string]$Version) {
    $parts = $Version.Split('.')
    if ($parts.Count -lt 2) { throw "Invalid version: $Version" }
    $major = [int64]$parts[0]
    $minor = [int64]$parts[1]
    $patch = if ($parts.Count -ge 3) { [int64]$parts[2] } else { 0 }
    return $major * 1000000 + $minor * 1000 + $patch
}

function Test-ApkSignedWithReleaseKey([string]$Path) {
    if ($env:VENTURE_APK_KEYSTORE -and (Test-Path -LiteralPath $env:VENTURE_APK_KEYSTORE)) {
        return $true
    }
    return $false
}

function Verify-ApkSignature([string]$Path) {
    $sdk = $env:ANDROID_HOME
    if (!$sdk) { throw "ANDROID_HOME is required to verify APK signatures." }
    $bt = Get-ChildItem -LiteralPath (Join-Path $sdk "build-tools") -Directory |
        Sort-Object Name -Descending | Select-Object -First 1
    if (!$bt) { throw "No Android build-tools found under $sdk." }
    $apksigner = Join-Path $bt.FullName "apksigner.bat"
    if (!(Test-Path -LiteralPath $apksigner)) { $apksigner = Join-Path $bt.FullName "apksigner" }
    $output = & $apksigner verify --print-certs --min-sdk-version $minSdk $Path 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { throw "apksigner verify failed: $output" }
    return $output
}

if (!$PublishPreparedVersion) {
    $versionName = $projectVersion
    $versionCode = Get-AndroidVersionCode $versionName
    if (!$ApkPath) {
        $ApkPath = Join-Path $root "build/windows-android-arm64/apk/xrdroid-$versionName-android-arm64.apk"
    }
    if (!(Test-Path -LiteralPath $ApkPath)) {
        throw "APK not found: $ApkPath. Build with: cmake --build build/windows-android-arm64 --target venture_apk --parallel 5"
    }

    $certInfo = Verify-ApkSignature $ApkPath
    $hasReleaseKey = Test-ApkSignedWithReleaseKey $ApkPath
    if (!$hasReleaseKey) {
        if ($PrepareOnly) {
            Write-Warning "VENTURE_APK_KEYSTORE is not set; staged APK uses the build's existing (possibly dev/debug) signature. Do NOT publish without a release keystore."
        } else {
            throw "VENTURE_APK_KEYSTORE is required for publishing a release APK."
        }
    }

    $staging = Join-Path $root "build/release/android/$versionName"
    New-Item -ItemType Directory -Force -Path $staging | Out-Null
    $sha = (Get-FileHash -Algorithm SHA256 -LiteralPath $ApkPath).Hash.ToLowerInvariant()
    $name = "xrdroid-pico-v$versionName-$($sha.Substring(0, 12)).apk"
    $destApk = Join-Path $staging $name
    Copy-Item -LiteralPath $ApkPath -Destination $destApk -Force
    $size = (Get-Item -LiteralPath $destApk).Length

    $notesFile = Join-Path $PSScriptRoot "release-notes/xrdroid-$versionName.txt"
    $notes = if (Test-Path -LiteralPath $notesFile) {
        (Get-Content -Raw -LiteralPath $notesFile).TrimEnd("`r", "`n")
    } else {
        "XRdroid $versionName"
    }

    $manifest = [ordered]@{
        versionCode = $versionCode
        versionName = $versionName
        apkUrl = "https://$domain/$publicPath/$name"
        pageUrl = $pageUrl
        sha256 = $sha
        sizeBytes = $size
        minSdk = $minSdk
        releaseNotes = $notes
        force = [bool]$Force
    }
    $manifestPath = Join-Path $staging "latest.json"
    $manifest | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8NoBOM -LiteralPath $manifestPath
    $versionName | Set-Content -Encoding utf8NoBOM -LiteralPath (Join-Path $staging "latest.txt")

    if ($PrepareOnly) {
        Write-Host "Prepared XRdroid $versionName (code $versionCode): $manifestPath"
        Write-Host "APK: $destApk ($size bytes, sha256=$sha)"
        return
    }
    $mainArtifact = [pscustomobject]@{ Name = $name; Path = $destApk; Sha256 = $sha; Size = $size }
} else {
    if ($PublishPreparedVersion -notmatch '^\d+\.\d+\.\d+$') {
        throw "Invalid prepared version: $PublishPreparedVersion"
    }
    if (!(Test-ApkSignedWithReleaseKey "")) {
        throw "VENTURE_APK_KEYSTORE is required for publishing a release APK."
    }
    $versionName = $PublishPreparedVersion
    $staging = Join-Path $root "build/release/android/$versionName"
    $manifestPath = Join-Path $staging "latest.json"
    $manifest = Get-Content -Raw -LiteralPath $manifestPath | ConvertFrom-Json
    if ($manifest.versionName -ne $versionName -or $manifest.sha256 -cnotmatch '^[a-f0-9]{64}$') {
        throw "Prepared manifest mismatch in $manifestPath"
    }
    $name = "xrdroid-pico-v$versionName-$($manifest.sha256.Substring(0, 12)).apk"
    if ($manifest.apkUrl -cne "https://$domain/$publicPath/$name") {
        throw "Unexpected apkUrl in manifest: $($manifest.apkUrl)"
    }
    $destApk = Join-Path $staging $name
    if (!(Test-Path -LiteralPath $destApk) -or
        (Get-Item -LiteralPath $destApk).Length -ne $manifest.sizeBytes -or
        (Get-FileHash -Algorithm SHA256 -LiteralPath $destApk).Hash.ToLowerInvariant() -ne $manifest.sha256) {
        throw "Prepared APK does not match manifest: $destApk"
    }
    [void](Verify-ApkSignature $destApk)
    $mainArtifact = [pscustomobject]@{ Name = $name; Path = $destApk; Sha256 = $manifest.sha256; Size = $manifest.sizeBytes }
}

$npx = (Get-Command npx.cmd -ErrorAction Stop).Source
$wrangler = @($npx, '--yes', 'wrangler@4.132.0')
function Invoke-Wrangler([string[]]$Arguments) {
    & $wrangler[0] @($wrangler[1..($wrangler.Count - 1)] + $Arguments)
    if ($LASTEXITCODE -ne 0) { throw "Wrangler failed with exit code $LASTEXITCODE" }
}

function Test-PublicApk([System.Net.Http.HttpClient]$Client, $Artifact) {
    $url = "https://$domain/$publicPath/$($Artifact.Name)"
    $deadline = [System.Threading.CancellationTokenSource]::new([TimeSpan]::FromMinutes(4))
    try {
        $req = [System.Net.Http.HttpRequestMessage]::new([System.Net.Http.HttpMethod]::Head, $url)
        try {
            $head = $Client.Send($req, [System.Net.Http.HttpCompletionOption]::ResponseHeadersRead, $deadline.Token)
            try {
                if ($head.StatusCode -eq [System.Net.HttpStatusCode]::NotFound) { return $false }
                [void]$head.EnsureSuccessStatusCode()
                if ($head.Content.Headers.ContentLength -ne $Artifact.Size) { throw "Public APK size mismatch: $url" }
            } finally { $head.Dispose() }
        } finally { $req.Dispose() }
        $stream = $Client.GetStreamAsync($url, $deadline.Token).GetAwaiter().GetResult()
        try {
            $hash = [System.Security.Cryptography.SHA256]::HashDataAsync($stream, $deadline.Token).AsTask().GetAwaiter().GetResult()
            if ([Convert]::ToHexString($hash).ToLowerInvariant() -ne $Artifact.Sha256) {
                throw "Public APK SHA-256 mismatch: $url"
            }
        } finally { $stream.Dispose() }
        return $true
    } finally { $deadline.Dispose() }
}

$http = [System.Net.Http.HttpClient]::new()
try {
    if (!(Test-PublicApk $http $mainArtifact)) {
        Invoke-Wrangler @('r2', 'object', 'put', "$bucket/$publicPath/$($mainArtifact.Name)", '--remote',
            '--file', $mainArtifact.Path,
            '--content-type', 'application/vnd.android.package-archive',
            '--cache-control', 'public, max-age=31536000, immutable')
        if (!(Test-PublicApk $http $mainArtifact)) {
            throw "Uploaded APK failed public HEAD/SHA-256 verification."
        }
    } else {
        Write-Host "Verified existing public APK: $($mainArtifact.Name)"
    }
} finally { $http.Dispose() }

Invoke-Wrangler @('r2', 'object', 'put', "$bucket/$publicPath/latest.json", '--remote',
    '--file', $manifestPath,
    '--content-type', 'application/json; charset=utf-8',
    '--cache-control', 'public, max-age=60')

Write-Host "Published XRdroid $versionName"
Write-Host "APK: $($manifest.apkUrl)"
Write-Host "Manifest: https://$domain/$publicPath/latest.json"
Write-Host "SHA-256: $($mainArtifact.Sha256)"
