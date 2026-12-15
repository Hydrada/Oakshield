param(
    [string]$Install = "",
    [int]$ResX = 0,
    [int]$ResY = 0,
    [switch]$Windowed,
    [switch]$Fullscreen,
    [switch]$ResetInstall,
    [switch]$ShowTelemetry,
    [switch]$NoLaunch,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$ExtraArgs
)

$ErrorActionPreference = "Stop"

$rootDir = $PSScriptRoot
$exe = Join-Path $rootDir "AlbionHost\Binaries\Win64\AlbionHost.exe"
$configFile = Join-Path $rootDir "oakshield_install.txt"

if (-not (Test-Path -LiteralPath $exe)) {
    throw "Could not find AlbionHost.exe at '$exe'. Make sure you extracted the entire Oakshield zip before running Play Oakshield.bat."
}

function Test-RtaInstallDir {
    param([string]$Candidate)
    if ([string]::IsNullOrWhiteSpace($Candidate)) { return $null }
    $trimmed = $Candidate.Trim().Trim('"')
    if (-not (Test-Path -LiteralPath $trimmed -PathType Container)) { return $null }

    $full = (Resolve-Path -LiteralPath $trimmed).Path
    $checks = @($full)

    # Return to Albion archives often extract into a nested subfolder of the same name.
    $nested = Get-ChildItem -LiteralPath $full -Directory -ErrorAction SilentlyContinue | Select-Object -First 8
    foreach ($sub in $nested) {
        $checks += $sub.FullName
    }

    foreach ($dir in $checks) {
        $bridge = Join-Path $dir "bin\Fable2\refii_hostbridge.dll"
        $gen    = Join-Path $dir "bin\Fable2\refii_generated.dll"
        $xex    = Join-Path $dir "assets\Fable2\game\default.xex"
        if ((Test-Path -LiteralPath $bridge) -and (Test-Path -LiteralPath $gen) -and (Test-Path -LiteralPath $xex)) {
            return $dir
        }
    }
    return $null
}

function Find-DefaultRtaInstall {
    $candidates = New-Object System.Collections.Generic.List[string]
    if (-not [string]::IsNullOrWhiteSpace($env:OAKSHIELD_INSTALL)) {
        $candidates.Add($env:OAKSHIELD_INSTALL)
    }

    $userDirs = @(
        [Environment]::GetFolderPath("Desktop"),
        [Environment]::GetFolderPath("MyDocuments"),
        (Join-Path $env:USERPROFILE "Downloads")
    ) | Where-Object { -not [string]::IsNullOrWhiteSpace($_) }

    foreach ($u in $userDirs) {
        $candidates.Add((Join-Path $u "Fable Return to Albion"))
        $candidates.Add((Join-Path $u "Fable 2 Return to Albion"))
        $candidates.Add((Join-Path $u "Fable II Return to Albion"))
    }

    $drives = [System.IO.DriveInfo]::GetDrives() | Where-Object { $_.DriveType -eq 'Fixed' -and $_.IsReady }
    foreach ($d in $drives) {
        $r = $d.RootDirectory.FullName
        $candidates.Add((Join-Path $r "Games\Fable Return to Albion"))
        $candidates.Add((Join-Path $r "Games\Fable 2 Return to Albion"))
        $candidates.Add((Join-Path $r "Games\Fable II Return to Albion"))
        $candidates.Add((Join-Path $r "Fable Return to Albion"))
    }

    foreach ($cand in $candidates) {
        $valid = Test-RtaInstallDir -Candidate $cand
        if ($valid) { return $valid }
    }
    return $null
}

function Select-RtaFolderDialog {
    Add-Type -AssemblyName System.Windows.Forms
    $dialog = New-Object System.Windows.Forms.FolderBrowserDialog
    $dialog.Description = "Select your Fable 2: Return to Albion folder (the folder containing bin\ and assets\)"
    $dialog.ShowNewFolderButton = $false
    $result = $dialog.ShowDialog()
    if ($result -eq [System.Windows.Forms.DialogResult]::OK) {
        return $dialog.SelectedPath
    }
    return $null
}

$resolvedInstall = $null

if (-not [string]::IsNullOrWhiteSpace($Install)) {
    $resolvedInstall = Test-RtaInstallDir -Candidate $Install
    if (-not $resolvedInstall) {
        throw "The folder '$Install' does not look like a Fable 2: Return to Albion installation (missing bin\Fable2\refii_hostbridge.dll, bin\Fable2\refii_generated.dll, or assets\Fable2\game\default.xex)."
    }
}

if (-not $resolvedInstall -and -not $ResetInstall -and (Test-Path -LiteralPath $configFile)) {
    $saved = (Get-Content -LiteralPath $configFile -Raw).Trim()
    $resolvedInstall = Test-RtaInstallDir -Candidate $saved
}

if (-not $resolvedInstall -and -not $ResetInstall) {
    $resolvedInstall = Find-DefaultRtaInstall
}

while (-not $resolvedInstall) {
    Write-Host "Select your Fable 2: Return to Albion installation folder in the dialog..."
    $picked = Select-RtaFolderDialog
    if (-not $picked) {
        Write-Host "Launch cancelled. No Return to Albion folder was selected."
        exit 0
    }
    $resolvedInstall = Test-RtaInstallDir -Candidate $picked
    if (-not $resolvedInstall) {
        Add-Type -AssemblyName System.Windows.Forms
        [System.Windows.Forms.MessageBox]::Show(
            "That folder doesn't contain a valid Fable 2: Return to Albion installation.`n`nExpected:`n- bin\Fable2\refii_hostbridge.dll`n- bin\Fable2\refii_generated.dll`n- assets\Fable2\game\default.xex`n`nPlease pick the folder where Return to Albion is installed.",
            "Oakshield - Folder Not Recognized",
            [System.Windows.Forms.MessageBoxButtons]::OK,
            [System.Windows.Forms.MessageBoxIcon]::Warning
        ) | Out-Null
    }
}

# Refuse to run if Oakshield was extracted inside the Return to Albion folder.
$normRoot = ([System.IO.Path]::GetFullPath($rootDir)).TrimEnd('\') + '\'
$normInstall = ([System.IO.Path]::GetFullPath($resolvedInstall)).TrimEnd('\') + '\'
if ($normRoot.StartsWith($normInstall, [System.StringComparison]::OrdinalIgnoreCase)) {
    throw "Oakshield cannot be placed inside your Return to Albion folder ('$resolvedInstall'). Move the Oakshield folder somewhere else (for example C:\Games\Oakshield) and try again."
}

Set-Content -LiteralPath $configFile -Value $resolvedInstall -Encoding UTF8

$dataRoot = Join-Path $rootDir "Data"
$logDir   = Join-Path $dataRoot "Logs"
New-Item -ItemType Directory -Force -Path $logDir | Out-Null
$logPath  = Join-Path $logDir "oakshield.log"

$launchArgs = @(
    "-Install=`"$resolvedInstall`"",
    "-IsolatedRoot=`"$dataRoot`"",
    "-ABSLog=`"$logPath`""
)

if ($Fullscreen) {
    $launchArgs += "-fullscreen"
} elseif ($Windowed -or ($ResX -gt 0 -and $ResY -gt 0)) {
    $launchArgs += "-windowed"
}

if ($ResX -gt 0 -and $ResY -gt 0) {
    $launchArgs += "-ResX=$ResX"
    $launchArgs += "-ResY=$ResY"
}

if ($ShowTelemetry) {
    $launchArgs += "-AlbionShowTelemetry"
}

if ($ExtraArgs) {
    $launchArgs += $ExtraArgs
}

Write-Host "Oakshield"
Write-Host "  Return to Albion : $resolvedInstall"
Write-Host "  Oakshield Data   : $dataRoot"
Write-Host "  Log file         : $logPath"

if ($NoLaunch) {
    Write-Host "  Arguments        : $($launchArgs -join ' ')"
    Write-Host "Dry run complete (-NoLaunch)."
    exit 0
}

Start-Process -FilePath $exe -ArgumentList $launchArgs -WorkingDirectory $rootDir | Out-Null
