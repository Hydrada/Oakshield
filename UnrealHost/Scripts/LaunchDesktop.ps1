param(
    [string]$Install = $env:OAKSHIELD_INSTALL,
    [string]$BaselineProfile = "",
    [string]$ProfileDir = "",
    [int]$ResX = 0,
    [int]$ResY = 0,
    [ValidateRange(0.05, 2.0)][double]$MouseLook,
    [ValidateRange(0.05, 2.0)][double]$MouseAim,
    [switch]$Windowed,
    [switch]$Fullscreen,
    [switch]$ShowTelemetry,
    [switch]$NoLaunch
)

$ErrorActionPreference = "Stop"

$unrealRoot = (Resolve-Path "$PSScriptRoot\..").Path
$exe = Join-Path $unrealRoot "Saved\StagedBuilds\Windows\AlbionHost\Binaries\Win64\AlbionHost.exe"
if (-not (Test-Path $exe)) {
    throw "Staged AlbionHost.exe not found at $exe. Run BuildAndStage.ps1 first."
}

$exeInfo = Get-Item $exe
$exeHash = (Get-FileHash -Algorithm SHA256 -Path $exe).Hash.Substring(0, 12)

if ([string]::IsNullOrWhiteSpace($BaselineProfile)) {
    $BaselineProfile = Join-Path $unrealRoot "Saved\AdultImport-20261127-164344"
}
$BaselineProfile = (Resolve-Path $BaselineProfile).Path

if ([string]::IsNullOrWhiteSpace($ProfileDir)) {
    $stamp = Get-Date -Format "yyyyMMdd-HHmmss"
    $sessionDir = Join-Path $unrealRoot "Saved\DesktopSessions\$stamp"
    $ProfileDir = Join-Path $sessionDir "Profile"
    $logPath = Join-Path $sessionDir "desktop.log"
    New-Item -ItemType Directory -Force -Path $ProfileDir | Out-Null
    Copy-Item -Path (Join-Path $BaselineProfile "*") -Destination $ProfileDir -Recurse -Force
    $profileSource = "Fresh disposable clone of $BaselineProfile"
} else {
    $ProfileDir = [System.IO.Path]::GetFullPath($ProfileDir)
    if ($ProfileDir.TrimEnd('\') -ieq $BaselineProfile.TrimEnd('\')) {
        throw "Refusing to launch directly against the read-only baseline profile: $BaselineProfile"
    }
    if (-not (Test-Path $ProfileDir)) {
        New-Item -ItemType Directory -Force -Path $ProfileDir | Out-Null
        Copy-Item -Path (Join-Path $BaselineProfile "*") -Destination $ProfileDir -Recurse -Force
        $profileSource = "Initialized disposable clone at $ProfileDir"
    } else {
        $profileSource = "Existing disposable profile at $ProfileDir"
    }
    $logPath = Join-Path (Split-Path $ProfileDir -Parent) ("desktop-" + (Get-Date -Format "yyyyMMdd-HHmmss") + ".log")
}

$args = @(
    "-IsolatedRoot=`"$ProfileDir`"",
    "-ABSLog=`"$logPath`""
)

if ($Fullscreen) {
    $args += "-fullscreen"
} elseif ($Windowed -or ($ResX -gt 0 -and $ResY -gt 0)) {
    $args += "-windowed"
}

if ($ResX -gt 0 -and $ResY -gt 0) {
    $args += "-ResX=$ResX"
    $args += "-ResY=$ResY"
}

if (-not [string]::IsNullOrWhiteSpace($Install)) {
    $args += "-Install=$Install"
} else {
    throw "No game installation given. Pass -Install <folder> or set OAKSHIELD_INSTALL."
}

if ($ShowTelemetry) {
    $args += "-AlbionShowTelemetry"
}

if ($PSBoundParameters.ContainsKey('MouseLook')) {
    $args += "-AlbionMouseLook=$($MouseLook.ToString([Globalization.CultureInfo]::InvariantCulture))"
}
if ($PSBoundParameters.ContainsKey('MouseAim')) {
    $args += "-AlbionMouseAim=$($MouseAim.ToString([Globalization.CultureInfo]::InvariantCulture))"
}

Write-Host "[DesktopLaunch] Staged binary : $exe"
Write-Host "[DesktopLaunch] Build mtime   : $($exeInfo.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')) (SHA256: $exeHash...)"
Write-Host "[DesktopLaunch] Save profile  : $profileSource"
Write-Host "[DesktopLaunch] IsolatedRoot  : $ProfileDir"
Write-Host "[DesktopLaunch] Log file      : $logPath"
Write-Host "[DesktopLaunch] Arguments     : $($args -join ' ')"
Write-Host "[DesktopLaunch] Primary install & primary saves are untouched (read-only game assets only)."

if ($NoLaunch) {
    Write-Host "[DesktopLaunch] -NoLaunch specified; dry run complete."
    exit 0
}

$proc = Start-Process -FilePath $exe -ArgumentList $args -PassThru
Write-Host "[DesktopLaunch] Launched AlbionHost.exe (PID $($proc.Id))."
