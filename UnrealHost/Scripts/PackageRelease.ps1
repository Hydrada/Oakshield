param(
    [string]$Version = "v0.2.0",
    [string]$OutputDir = "",
    [string]$VerifyInstall = "",
    [switch]$KeepStagingDir
)

$ErrorActionPreference = "Stop"

$repoRoot    = (Resolve-Path "$PSScriptRoot\..\..").Path
$unrealRoot  = Join-Path $repoRoot "UnrealHost"
$stagedSrc   = Join-Path $unrealRoot "Saved\StagedBuilds\Windows"
$releaseSrc  = Join-Path $PSScriptRoot "Release"

if (-not (Test-Path -LiteralPath (Join-Path $stagedSrc "AlbionHost\Binaries\Win64\AlbionHost.exe"))) {
    throw "Staged build not found at $stagedSrc. Run .\UnrealHost\BuildAndStage.ps1 -ForceCook first."
}

if ([string]::IsNullOrWhiteSpace($OutputDir)) {
    $OutputDir = Join-Path $unrealRoot "Saved\Releases"
}
New-Item -ItemType Directory -Force -Path $OutputDir | Out-Null

$packageName = "Oakshield-$Version-win64"
$stageOut    = Join-Path $OutputDir $packageName
$zipPath     = Join-Path $OutputDir "$packageName.zip"
$shaPath     = "$zipPath.sha256"

if (Test-Path -LiteralPath $stageOut) {
    Remove-Item -LiteralPath $stageOut -Recurse -Force
}
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}

Write-Host "[1/4] Staging clean release directory at $stageOut ..."
New-Item -ItemType Directory -Force -Path $stageOut | Out-Null

# Copy Engine/ and AlbionHost/ while excluding debug symbols, unused cook-project exe, and any local Saved/logs.
$excludeDirs = @(
    (Join-Path $stagedSrc "AlbionHost\Saved"),
    (Join-Path $stagedSrc "AlbionHost\Binaries\Win64\logs")
)
$excludeFiles = @(
    "*.pdb",
    "*.exp",
    "*.lib",
    "*.log",
    "UnrealGame.exe",
    "Manifest_DebugFiles_*.txt"
)

foreach ($sub in @("AlbionHost", "Engine")) {
    $src = Join-Path $stagedSrc $sub
    $dst = Join-Path $stageOut $sub
    $roboArgs = @($src, $dst, "/E", "/NFL", "/NDL", "/NJH", "/NJS", "/NP", "/XF") + $excludeFiles + @("/XD") + $excludeDirs
    & robocopy @roboArgs | Out-Null
    if ($LASTEXITCODE -ge 8) {
        throw "robocopy failed for $sub with exit code $LASTEXITCODE"
    }
}

# Copy launcher, quick-start README, and licence/notice files to package root.
Copy-Item -LiteralPath (Join-Path $releaseSrc "Play Oakshield.bat") -Destination $stageOut -Force
Copy-Item -LiteralPath (Join-Path $releaseSrc "LaunchOakshield.ps1") -Destination $stageOut -Force
Copy-Item -LiteralPath (Join-Path $releaseSrc "README.txt") -Destination $stageOut -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "LICENSE") -Destination $stageOut -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "THIRD_PARTY_NOTICES.md") -Destination $stageOut -Force

Write-Host "[2/4] Auditing package hygiene (no game files, saves, logs, or PDBs)..."
$forbiddenRegex = '(?i)(\.(pdb|xex|bnk|f2mod|log)$|^(mainsave\.bin|refii_hostbridge\.dll|refii_generated\.dll|UnrealGame\.exe)$)'
$violations = Get-ChildItem -LiteralPath $stageOut -Recurse -File -ErrorAction SilentlyContinue | Where-Object { $_.Name -match $forbiddenRegex }
if ($violations) {
    $list = ($violations | Select-Object -First 25 | ForEach-Object { $_.FullName }) -join "`n  "
    throw "Package hygiene check failed ($($violations.Count) forbidden file(s) found):`n  $list"
}

$requiredFiles = @(
    "Play Oakshield.bat",
    "LaunchOakshield.ps1",
    "README.txt",
    "LICENSE",
    "THIRD_PARTY_NOTICES.md",
    "AlbionHost\Binaries\Win64\AlbionHost.exe",
    "AlbionHost\Content\Materials\M_AlbionLit.uasset",
    "AlbionHost\Content\Materials\M_AlbionLitFade.uasset",
    "AlbionHost\Content\Materials\M_AlbionMaskedFade.uasset"
)
foreach ($req in $requiredFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $stageOut $req))) {
        throw "Missing required file in release package: $req"
    }
}

if (-not [string]::IsNullOrWhiteSpace($VerifyInstall)) {
    Write-Host "[2.5/4] Running -AlbionPreflight against packaged executable..."
    $verifyIso = Join-Path $OutputDir "_preflight_iso"
    if (Test-Path -LiteralPath $verifyIso) { Remove-Item -LiteralPath $verifyIso -Recurse -Force }
    $pkgExe = Join-Path $stageOut "AlbionHost\Binaries\Win64\AlbionHost.exe"
    $proc = Start-Process -FilePath $pkgExe -ArgumentList @(
        "-AlbionPreflight",
        "-Install=`"$VerifyInstall`"",
        "-IsolatedRoot=`"$verifyIso`"",
        "-nullrhi",
        "-unattended",
        "-nosplash"
    ) -PassThru -Wait
    Remove-Item -LiteralPath $verifyIso -Recurse -Force -ErrorAction SilentlyContinue
    if ($proc.ExitCode -ne 0) {
        throw "Packaged -AlbionPreflight failed with exit code $($proc.ExitCode)"
    }
    Write-Host "  Preflight passed (exit 0)."
}

$stats = Get-ChildItem -LiteralPath $stageOut -Recurse -File | Measure-Object -Property Length -Sum
$uncompressedMB = [math]::Round($stats.Sum / 1MB, 1)
Write-Host "[3/4] Creating zip archive ($($stats.Count) files, $uncompressedMB MB uncompressed)..."

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $stageOut,
    $zipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $true
)

$zipItem = Get-Item -LiteralPath $zipPath
$zipMB   = [math]::Round($zipItem.Length / 1MB, 1)
$hash    = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash.ToLowerInvariant()
"$hash  $($zipItem.Name)" | Set-Content -LiteralPath $shaPath -Encoding ASCII

Write-Host "[4/4] Release package ready:"
Write-Host "  Zip    : $zipPath ($zipMB MB)"
Write-Host "  SHA256 : $hash"

if (-not $KeepStagingDir) {
    Remove-Item -LiteralPath $stageOut -Recurse -Force
}
