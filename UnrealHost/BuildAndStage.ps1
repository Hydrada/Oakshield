param(
    [string]$EngineRoot = 'C:\Program Files\Epic Games\UE_5.7\Engine',
    [switch]$ForceCook,
    [switch]$ForceStage,
    [switch]$SkipBuild
)

$ErrorActionPreference = 'Stop'

# Refuse heavy builds if the user is actively running Fable / Return to Albion
$activeGame = Get-Process -ErrorAction SilentlyContinue | Where-Object { $_.ProcessName -match 'Fable|Return to Albion|godot|^AlbionHost$|^refii$' }
if ($activeGame) {
    throw "Active game process detected ($($activeGame.ProcessName -join ', ')); skipping build."
}

$hostRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$uproject = Join-Path $hostRoot 'AlbionHost.uproject'
$cookDir  = Join-Path $hostRoot 'Saved\CookProject'
$cooked   = Join-Path $cookDir 'Saved\Cooked\Windows'
$staged   = Join-Path $hostRoot 'Saved\StagedBuilds\Windows'
$projectIcon = Join-Path $hostRoot 'Build\Windows\Application.ico'
$iconStamp = Join-Path (Split-Path $staged -Parent) 'AlbionHost.Icon.sha256'
$iconHash = (Get-FileHash -LiteralPath $projectIcon -Algorithm SHA256).Hash
$stagedIconHash = if (Test-Path -LiteralPath $iconStamp) { (Get-Content -LiteralPath $iconStamp -Raw).Trim() }

if (-not $SkipBuild) {
    Write-Host '[1/3] Building AlbionHost Win64 Development (TargetType.Game, no NetFxSDK required)...'
    & "$EngineRoot\Build\BatchFiles\Build.bat" AlbionHost Win64 Development "-Project=$uproject" -WaitMutex -NoHotReloadFromIDE
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Write-Host '[1/3] Skipping C++ build (-SkipBuild).'
}

if ($ForceCook -or -not (Test-Path (Join-Path $cooked 'AlbionHost\Content\Materials\M_AlbionLit.uasset'))) {
    Write-Host '[2/3] Generating /Game/Materials/M_AlbionLit and cooking UE 5.7 content via official UnrealEditor-Cmd.exe...'
    New-Item -ItemType Directory -Force -Path (Join-Path $cookDir 'Config') | Out-Null
    Copy-Item (Join-Path $hostRoot 'Config\*.ini') (Join-Path $cookDir 'Config\') -Force
    $matScript = Join-Path $hostRoot 'Scripts\CreateAlbionMaterial.py'
    if (Test-Path $matScript) {
        '{"FileVersion":3,"EngineAssociation":"5.7","Plugins":[{"Name":"ProceduralMeshComponent","Enabled":true},{"Name":"PythonScriptPlugin","Enabled":true},{"Name":"EditorScriptingUtilities","Enabled":true}]}' |
            Set-Content -Path (Join-Path $cookDir 'AlbionHost.uproject') -Encoding ASCII
        & "$EngineRoot\Binaries\Win64\UnrealEditor-Cmd.exe" (Join-Path $cookDir 'AlbionHost.uproject') `
            "-ExecutePythonScript=$matScript" -unattended -nop4 -nosplash -nullrhi -utf8output
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Material generation exited $LASTEXITCODE; continuing cook with engine fallback materials."
        }
    }

    '{"FileVersion":3,"EngineAssociation":"5.7","Plugins":[{"Name":"ProceduralMeshComponent","Enabled":true}]}' |
        Set-Content -Path (Join-Path $cookDir 'AlbionHost.uproject') -Encoding ASCII

    & "$EngineRoot\Binaries\Win64\UnrealEditor-Cmd.exe" (Join-Path $cookDir 'AlbionHost.uproject') `
        -run=cook -targetplatform=Windows -Map=/Engine/Maps/Entry -CookDir=/Game/Materials -unattended -nop4 -nosplash -nullrhi -utf8output
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} else {
    Write-Host '[2/3] Reusing existing cooked UE 5.7 content (pass -ForceCook to recook).'
}

if ($ForceStage -or $iconHash -ne $stagedIconHash -or -not (Test-Path (Join-Path $staged 'AlbionHost\Content\Materials\M_AlbionLit.uasset'))) {
    Write-Host "[3/3] Staging standalone UE 5.7 host via official RunUAT.bat to $staged ..."
    $stageRoot = Join-Path $hostRoot 'Saved\StagedBuilds'
    # UAT stages the bootstrap executable from the cook project and reads its project icon.
    $cookIconDir = Join-Path $cookDir 'Build\Windows'
    New-Item -ItemType Directory -Force -Path $cookIconDir | Out-Null
    Copy-Item -LiteralPath $projectIcon -Destination $cookIconDir -Force
    & "$EngineRoot\Build\BatchFiles\RunUAT.bat" BuildCookRun `
        "-project=$(Join-Path $cookDir 'AlbionHost.uproject')" `
        -platform=Win64 -clientconfig=Development `
        -skipbuild -skipcook -stage -nopak -unattended -nop4 -utf8output `
        "-stagingdirectory=$stageRoot"
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Set-Content -LiteralPath $iconStamp -Value $iconHash -Encoding ASCII
} else {
    Write-Host '[3/3] Reusing existing official UE 5.7 stage (pass -ForceStage to restage) and overlaying AlbionHost.exe...'
}

# Overlay our compiled AlbionHost.exe (TargetType.Game) + real uproject + config + cooked Materials onto the official UE 5.7 stage
New-Item -ItemType Directory -Force -Path (Join-Path $staged 'AlbionHost\Binaries\Win64') | Out-Null
New-Item -ItemType Directory -Force -Path (Join-Path $staged 'AlbionHost\Config') | Out-Null
Copy-Item (Join-Path $hostRoot 'Binaries\Win64\*') (Join-Path $staged 'AlbionHost\Binaries\Win64\') -Force
Copy-Item $uproject (Join-Path $staged 'AlbionHost\AlbionHost.uproject') -Force
Copy-Item (Join-Path $hostRoot 'Config\*.ini') (Join-Path $staged 'AlbionHost\Config\') -Force
$cookedMats = Join-Path $cooked 'AlbionHost\Content\Materials'
if (Test-Path $cookedMats) {
    $stagedMats = Join-Path $staged 'AlbionHost\Content\Materials'
    New-Item -ItemType Directory -Force -Path $stagedMats | Out-Null
    Copy-Item (Join-Path $cookedMats '*') $stagedMats -Force
}
# Also overlay updated cooked shader archives + AssetRegistry so recooked materials never fall back to WorldGridMaterial
$cookedContent = Join-Path $cooked 'AlbionHost\Content'
$stagedContent = Join-Path $staged 'AlbionHost\Content'
if (Test-Path $cookedContent) {
    New-Item -ItemType Directory -Force -Path $stagedContent | Out-Null
    Get-ChildItem $cookedContent -Filter 'Shader*' -File -ErrorAction SilentlyContinue | ForEach-Object {
        Copy-Item $_.FullName $stagedContent -Force
    }
}
$cookedReg = Join-Path $cooked 'AlbionHost\AssetRegistry.bin'
if (Test-Path $cookedReg) {
    Copy-Item $cookedReg (Join-Path $staged 'AlbionHost\AssetRegistry.bin') -Force
}

$stagedExe = Join-Path $staged 'AlbionHost\Binaries\Win64\AlbionHost.exe'
Write-Host "Staged executable ready: $stagedExe"
exit 0
