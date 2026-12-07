param(
    [ValidateSet('All', 'Movement', 'Chest')][string]$Scenario = 'All',
    [string]$MovementProfile,
    [string]$ChestProfile,
    [switch]$RepairBoyIntro
)

$ErrorActionPreference = 'Stop'
if ($RepairBoyIntro -and ($Scenario -ne 'Movement' -or !$MovementProfile)) {
    throw 'Boy intro recovery requires -Scenario Movement and an explicit -MovementProfile.'
}
$root = (Resolve-Path "$PSScriptRoot/..").Path
$defaultProfile = Join-Path $root 'Saved/AdultImport-20261127-164344'
if (!$MovementProfile) { $MovementProfile = $defaultProfile }
if (!$ChestProfile) { $ChestProfile = $defaultProfile }
$runId = [Guid]::NewGuid().ToString('N').Substring(0, 10)
$reportDir = Join-Path $root "Saved/GameplayQA/$runId"
New-Item -ItemType Directory -Path $reportDir | Out-Null
$results = [Collections.Generic.List[object]]::new()

function Invoke-Capture($Name, $Script, $Profile) {
    if (Get-Process -Name Minecraft.Windows -ErrorAction SilentlyContinue) {
        throw 'Minecraft is running. Wait until the machine is free before running the playtest.'
    }

    $tag = "gameplay-$runId-$Name"
    $scriptPath = Join-Path $PSScriptRoot $Script
    & powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$PSScriptRoot/RunPerfGate.ps1" -Tag $tag -BaselineProfile $Profile -QaScript $scriptPath -GameplayCaptureOnly -TimeoutSeconds 110 -WaitForIdleSeconds 0 -ResX 960 -ResY 540 | Out-Host
    $exitCode = $LASTEXITCODE
    $run = Get-ChildItem -LiteralPath (Join-Path $root 'Saved/PerfGate') -Directory -Filter "*-$tag" | Select-Object -First 1
    $step = [pscustomobject]@{ Scenario = $Name; Passed = $false; Evidence = $run.FullName; Failure = $null }
    $results.Add($step)
    try {
        if ($exitCode -ne 0 -or !$run) { throw "Game launch or capture failed (exit $exitCode)." }
        $log = Get-Content -LiteralPath (Join-Path $run.FullName 'perfgate.log') -Raw
        if ($log -match 'Ensure condition failed|Fatal error:|\[Mods\]\[Error\]') {
            throw 'Engine ensure, fatal error, or mod error in the game log.'
        }
        if ($log -notmatch '(?m)\[LiveQA\]\[Script\] #\d+: quit\r?$') { throw 'The gameplay script did not reach its final quit command.' }
        return [pscustomobject]@{ Result = $step; Log = $log; Path = $run.FullName }
    } catch {
        $step.Failure = $_.Exception.Message
        return $null
    }
}

function Get-Checkpoint($Capture, $Label) {
    $pattern = "(?m)\[LiveQA\]\[State\] '$Label' \| inGame=1 worldActive=1 worldReady=1 \| lvl=Albion/BowerLake/[^\r\n]+? pos=\(([-\d.]+),([-\d.]+),([-\d.]+),ok=1\)([^\r\n]*)"
    $state = [regex]::Match($Capture.Log, $pattern)
    if (!$state.Success) { throw "Missing playable Bower Lake checkpoint: $Label." }
    $culture = [Globalization.CultureInfo]::InvariantCulture
    return [pscustomobject]@{
        X = [double]::Parse($state.Groups[1].Value, $culture)
        Y = [double]::Parse($state.Groups[2].Value, $culture)
        Z = [double]::Parse($state.Groups[3].Value, $culture)
        Details = $state.Groups[4].Value
    }
}

function Test-Screenshot($Capture, $File) {
    $path = Join-Path $Capture.Path "Shots/$File"
    if (!(Test-Path -LiteralPath $path -PathType Leaf) -or (Get-Item -LiteralPath $path).Length -eq 0) {
        throw "Missing checkpoint screenshot: $File."
    }
}

function Get-Distance($From, $To) {
    return [Math]::Sqrt([Math]::Pow($To.X - $From.X, 2) + [Math]::Pow($To.Y - $From.Y, 2) + [Math]::Pow($To.Z - $From.Z, 2))
}

function Test-Movement($Capture, $Before, $After) {
    $previous = Get-Checkpoint $Capture $Before
    $maxDistance = 0.0
    foreach ($label in $After) {
        $current = Get-Checkpoint $Capture $label
        $maxDistance = [Math]::Max($maxDistance, (Get-Distance $previous $current))
        $previous = $current
    }
    if ($maxDistance -lt 0.5) { throw "Hero moved at most $([Math]::Round($maxDistance, 2)) m after movement input ($Before)." }
}

try {
    if ($Scenario -in @('All', 'Movement')) {
        $moveScript = if ($RepairBoyIntro) { 'Gameplay_RepairBoyIntro.qa' } else { 'Gameplay_MoveSave.qa' }
        $movement = Invoke-Capture 'move-save' $moveScript $MovementProfile
        if ($movement) {
            try {
                if ($RepairBoyIntro -and $movement.Log -notmatch "\[Mods\]\[Notice\][^\r\n]*title='BOY_INTRO_REPAIR_APPLIED'") {
                    throw 'Recovery was not applied. The profile did not match the frozen Boy checkpoint.'
                }
                Test-Movement $movement 'movement_before' @('movement_after', 'movement_reverse', 'movement_side')
                Test-Screenshot $movement 'movement-before.png'
                Test-Screenshot $movement 'movement-after.png'
                $saved = Get-Checkpoint $movement 'saved'
                if ($movement.Log -notmatch "(?m)\[Save\] User/QA requested Save Game[\s\S]*?kind=103 player=1,save='[^']+',ok=true") {
                    throw 'Save and Continue did not produce a successful save event.'
                }
                $movement.Result.Passed = $true
            } catch { $movement.Result.Failure = $_.Exception.Message }

            if ($movement.Result.Passed) {
                $reload = Invoke-Capture 'reload' 'Gameplay_Reload.qa' (Join-Path $movement.Path 'Profile')
                if ($reload) {
                    try {
                        $positionError = Get-Distance $saved (Get-Checkpoint $reload 'reloaded')
                        if ($positionError -gt 1.5) { throw "Reload position differs from the save by $([Math]::Round($positionError, 2)) m." }
                        Test-Movement $reload 'reloaded' @('reloaded_after_move', 'reloaded_reverse', 'reloaded_side')
                        Test-Screenshot $reload 'reloaded.png'
                        if ($RepairBoyIntro) {
                            Write-Host "Verified recovered profile: $(Join-Path $movement.Path 'Profile')"
                        }
                        $reload.Result.Passed = $true
                    } catch { $reload.Result.Failure = $_.Exception.Message }
                }
            } else {
                $results.Add([pscustomobject]@{ Scenario = 'reload'; Passed = $false; Evidence = $null; Failure = 'Skipped because move-save failed.' })
            }
        }
    }

    if ($Scenario -in @('All', 'Chest')) {
        $chest = Invoke-Capture 'chest' 'ChestReward_Verify.qa' $ChestProfile
        if ($chest) {
            try {
                $card = Get-Checkpoint $chest 'reward_card'
                $closed = Get-Checkpoint $chest 'after_take'
                if ($card.Details -notmatch 'scr=8\b' -or $card.Details -notmatch 'preview=0x[0-9A-F]*[1-9A-F][0-9A-F]*\b') {
                    throw 'The Amethyst reward card did not open with a preview.'
                }
                if ($closed.Details -notmatch 'scr=31\b' -or $chest.Log -notmatch "kind=106 [^\r\n]*definition='0x1eaffcaf',count=1,remaining=0") {
                    throw 'Taking the Amethyst did not grant the item and return to gameplay.'
                }
                Test-Movement $chest 'reward_card' 'after_take'
                Test-Screenshot $chest '01-reward-card.png'
                Test-Screenshot $chest '03-after-take.png'
                $chest.Result.Passed = $true
            } catch { $chest.Result.Failure = $_.Exception.Message }
        }
    }
} catch {
    $results.Add([pscustomobject]@{ Scenario = 'runner'; Passed = $false; Evidence = $null; Failure = $_.Exception.Message })
}

$report = Join-Path $reportDir 'results.json'
ConvertTo-Json -InputObject $results.ToArray() -Depth 4 | Set-Content -LiteralPath $report -Encoding UTF8
$results | Format-Table Scenario, Passed, Failure -AutoSize
Write-Host "Gameplay report: $report"
if (!$results.Count -or ($results | Where-Object { !$_.Passed })) { exit 1 }
exit 0
