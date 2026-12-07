param(
    [string]$Tag = "run",
    [double]$TargetFps = 60.0,
    [int]$TimeoutSeconds = 300,
    [int]$WaitForIdleSeconds = 180,
    [string]$BaselineProfile = "",
    [string]$QaScript = "",
    [ValidateRange(1, 16384)][int]$ResX = 1280,
    [ValidateRange(1, 16384)][int]$ResY = 720,
    [switch]$NoLoadSave,
    [switch]$FrontEndScript,
    [switch]$SyncSkinning,
    [switch]$CaptureTrace,
    [switch]$GameplayCaptureOnly,
    [string]$ExtraArgs = ""
)

$ErrorActionPreference = "Stop"

$unrealRoot = (Resolve-Path "$PSScriptRoot\..").Path
$exe = Join-Path $unrealRoot "Saved\StagedBuilds\Windows\AlbionHost\Binaries\Win64\AlbionHost.exe"
if (-not (Test-Path $exe)) {
    throw "Staged AlbionHost.exe not found at $exe. Run BuildAndStage.ps1 first."
}

if ([string]::IsNullOrWhiteSpace($BaselineProfile)) {
    $BaselineProfile = Join-Path $unrealRoot "Saved\AdultImport-20261127-164344"
}
if (-not (Test-Path $BaselineProfile)) {
    throw "Baseline disposable profile not found: $BaselineProfile"
}

if ([string]::IsNullOrWhiteSpace($QaScript)) {
    $QaScript = Join-Path $PSScriptRoot "PerfGate_World.qa"
}
if (-not (Test-Path $QaScript)) {
    throw "QA script not found: $QaScript"
}
# The game process resolves the script from its own working directory, so always pass an absolute path.
$QaScript = (Resolve-Path $QaScript).Path
$BaselineProfile = (Resolve-Path $BaselineProfile).Path

function Get-CompetingProcesses {
    Get-CimInstance Win32_Process -Filter "Name LIKE '%Albion%' OR Name LIKE '%Fable%' OR Name LIKE '%Godot%' OR Name LIKE '%Refii%' OR Name LIKE '%ReturnToAlbion%'" -ErrorAction SilentlyContinue |
        Where-Object { $null -ne $_ -and $null -ne $_.ProcessId }
}

# Sequence benchmarks strictly: never overlap with owner gaming or another QA run
$waitDeadline = (Get-Date).AddSeconds($WaitForIdleSeconds)
while ($true) {
    $competing = @(Get-CompetingProcesses)
    if ($competing.Count -eq 0) {
        break
    }
    $interactive = @($competing | Where-Object { $_.CommandLine -notmatch '-unattended' -or $_.CommandLine -notmatch '-RenderOffscreen' })
    if ($interactive.Count -gt 0) {
        $names = ($interactive | ForEach-Object { "$($_.Name) (PID $($_.ProcessId))" }) -join ", "
        throw "Refusing to run benchmark while interactive game process is active: $names"
    }
    if ((Get-Date) -ge $waitDeadline) {
        $names = ($competing | ForEach-Object { "$($_.Name) (PID $($_.ProcessId))" }) -join ", "
        throw "Timed out waiting for competing offscreen QA process(es) to finish: $names"
    }
    Write-Host "[PerfGate] Waiting for competing offscreen QA process(es) to finish ($($competing.Count) active)..."
    Start-Sleep -Seconds 5
}

$stamp = Get-Date -Format "yyyyMMdd-HHmmss"
$safeTag = ($Tag -replace '[^A-Za-z0-9_\-]', '_')
$runDir = Join-Path $unrealRoot "Saved\PerfGate\$stamp-$safeTag"
$profileDir = Join-Path $runDir "Profile"
$shotsDir = Join-Path $runDir "Shots"
$logPath = Join-Path $runDir "perfgate.log"
$summaryJsonPath = Join-Path $runDir "perf_summary.json"

New-Item -ItemType Directory -Force -Path $profileDir, $shotsDir | Out-Null

# Clone disposable isolated profile (strictly read-only on baseline, never touches primary saves)
Copy-Item -Path (Join-Path $BaselineProfile "*") -Destination $profileDir -Recurse -Force

Write-Host "[PerfGate] Run directory : $runDir"
Write-Host "[PerfGate] QA script     : $QaScript"
Write-Host "[PerfGate] Resolution    : ${ResX}x${ResY} D3D12 -RenderOffscreen"
if (!$GameplayCaptureOnly) {
    Write-Host "[PerfGate] Target FPS    : >= $TargetFps (<= $([Math]::Round(1000.0 / $TargetFps, 2)) ms median)"
}

$args = @(
    "-RenderOffscreen",
    "-ResX=$ResX",
    "-ResY=$ResY",
    "-IsolatedRoot=`"$profileDir`"",
    "-AlbionLiveQa",
    "-AlbionLiveQaDir=`"$shotsDir`"",
    "-AlbionLiveQaScript=`"$QaScript`"",
    "-ABSLog=`"$logPath`"",
    "-unattended",
    "-nop4",
    "-nosound",
    "-ExecCmds=`"r.SetRes ${ResX}x${ResY}w`""
)

# -FrontEndScript starts the QA script immediately on the Front End (Title/Main Menu) without auto-advancing.
# -NoLoadSave skips auto-loading a save and lets the default driver start a New Game.
if ($FrontEndScript) {
    $args = @($args[0..4]) + @("-AlbionLiveQaFrontEndScript") + @($args[5..($args.Count - 1)])
} elseif (-not $NoLoadSave) {
    $args = @($args[0..4]) + @("-AlbionLiveQaLoadSave") + @($args[5..($args.Count - 1)])
}

if ($SyncSkinning) {
    $args += "-AlbionSyncSkinning"
}
if (-not [string]::IsNullOrWhiteSpace($ExtraArgs)) {
    # Extra host switches for A/B runs, e.g. "-AlbionPerFrameEntitySync -AlbionNoStaticTerrain"
    $args += ($ExtraArgs -split '\s+' | Where-Object { $_ })
}
if ($CaptureTrace) {
    $args += "-trace=cpu,frame,task"
    $args += "-tracefile=`"$(Join-Path $runDir 'perfgate.utrace')`""
}

$sw = [System.Diagnostics.Stopwatch]::StartNew()
$proc = Start-Process -FilePath $exe -ArgumentList $args -PassThru -WindowStyle Hidden
$exited = $proc.WaitForExit($TimeoutSeconds * 1000)
$sw.Stop()

if (-not $exited) {
    try { $proc.Kill() } catch {}
    throw "[PerfGate] TIMEOUT after ${TimeoutSeconds}s (PID $($proc.Id)). See log: $logPath"
}

Write-Host "[PerfGate] Process exited with code $($proc.ExitCode) in $([Math]::Round($sw.Elapsed.TotalSeconds, 1))s"

if (-not (Test-Path $logPath)) {
    throw "[PerfGate] Log file missing: $logPath"
}

if ($GameplayCaptureOnly) {
    [pscustomobject]@{
        ExitCode = $proc.ExitCode
        LogPath = $logPath
        ShotsDir = $shotsDir
        RunDir = $runDir
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $runDir 'capture.json') -Encoding UTF8
    exit $proc.ExitCode
}
$logLines = Get-Content -Path $logPath
$benchLines = @($logLines | Where-Object { $_ -match '\[LiveQA\]\[PerfBench\]' } | ForEach-Object { [string]$_ })

$results = @()
$rxResult = [regex]"\[LiveQA\]\[PerfBench\]\s+RESULT\s+'([^']+)'\s+\|\s+lvl=(\S*)\s+frames=(\d+)\s+elapsed=([0-9.]+)s\s+\|\s+frameMs\(med=([0-9.]+)\s+p95=([0-9.]+)\s+p99=([0-9.]+)\s+min=([0-9.]+)\s+max=([0-9.]+)\s+avg=([0-9.]+)\)\s+\|\s+fps\(med=([0-9.]+)\s+p95=([0-9.]+)\s+avg=([0-9.]+)\)\s+\|\s+hitches\(>16\.7ms=(\d+)\s+>33\.3ms=(\d+)\s+>50ms=(\d+)\)"
$rxThreads = [regex]"THREADS\(med/p95 ms\):\s+Game=([0-9.]+)/([0-9.]+)\s+Render=([0-9.]+)/([0-9.]+)\s+RHI=([0-9.]+)/([0-9.]+)\s+GPU=([0-9.]+)/([0-9.]+)"
$rxTick = [regex]"ACTOR_TICK\(med/p95 ms\):\s+Total=([0-9.]+)/([0-9.]+)\s+Entities=([0-9.]+)/([0-9.]+)\s+\[GetEnt=([0-9.]+)/([0-9.]+)\s+Xform=([0-9.]+)/([0-9.]+)\s+Skin=([0-9.]+)/([0-9.]+)\s+Create=([0-9.]+)/([0-9.]+)\]\s+GuestStep=([0-9.]+)/([0-9.]+)\s+LightsFxPtx=([0-9.]+)/([0-9.]+)\s+Overlay=([0-9.]+)/([0-9.]+)\s+\[Bgf=([0-9.]+)/([0-9.]+)\]\s+ModGui=([0-9.]+)/([0-9.]+)"
$rxCounts = [regex]"COUNTS\(avg/frame\):\s+ents=(\d+)\s+rendered=(\d+)\s+xformCalls=(\d+)\s+skinRigs=(\d+)\s+skinUpdated=([0-9.]+)\s+skinSections=([0-9.]+)\s+skinVerts=(\d+)\s+bgfQuads=([0-9.]+)"

for ($idx = 0; $idx -lt $benchLines.Count; $idx++) {
    $m = $rxResult.Match($benchLines[$idx])
    if (-not $m.Success) { continue }
    $g = $m.Groups
    $medFps = [double]$g[11].Value
    $entry = [ordered]@{
        Label          = $g[1].Value
        Level          = $g[2].Value
        Frames         = [int]$g[3].Value
        ElapsedSec     = [double]$g[4].Value
        MsMedian       = [double]$g[5].Value
        MsP95          = [double]$g[6].Value
        MsP99          = [double]$g[7].Value
        MsMin          = [double]$g[8].Value
        MsMax          = [double]$g[9].Value
        MsAvg          = [double]$g[10].Value
        FpsMedian      = $medFps
        FpsP95         = [double]$g[12].Value
        FpsAvg         = [double]$g[13].Value
        Hitches16ms    = [int]$g[14].Value
        Hitches33ms    = [int]$g[15].Value
        Hitches50ms    = [int]$g[16].Value
        GameMedMs      = 0.0; GameP95Ms    = 0.0
        RenderMedMs    = 0.0; RenderP95Ms  = 0.0
        RhiMedMs       = 0.0; RhiP95Ms     = 0.0
        GpuMedMs       = 0.0; GpuP95Ms     = 0.0
        EntMedMs       = 0.0; EntP95Ms     = 0.0
        GetEntMedMs    = 0.0; XformMedMs   = 0.0
        SkinMedMs      = 0.0; SkinP95Ms    = 0.0
        BgfMedMs       = 0.0
        AvgEnts        = 0;   AvgRendered  = 0
        AvgXformCalls  = 0;   AvgSkinRigs  = 0
        AvgSkinUpdated = 0.0; AvgSkinVerts = 0
        MeetsTarget    = ($medFps -ge $TargetFps)
    }
    for ($k = 1; $k -le 4 -and ($idx + $k) -lt $benchLines.Count; $k++) {
        $sub = $benchLines[$idx + $k]
        if ($rxResult.IsMatch($sub)) { break }
        $mt = $rxThreads.Match($sub)
        if ($mt.Success) {
            $entry.GameMedMs = [double]$mt.Groups[1].Value;   $entry.GameP95Ms   = [double]$mt.Groups[2].Value
            $entry.RenderMedMs = [double]$mt.Groups[3].Value; $entry.RenderP95Ms = [double]$mt.Groups[4].Value
            $entry.RhiMedMs = [double]$mt.Groups[5].Value;    $entry.RhiP95Ms    = [double]$mt.Groups[6].Value
            $entry.GpuMedMs = [double]$mt.Groups[7].Value;    $entry.GpuP95Ms    = [double]$mt.Groups[8].Value
        }
        $mk = $rxTick.Match($sub)
        if ($mk.Success) {
            $entry.EntMedMs = [double]$mk.Groups[3].Value;    $entry.EntP95Ms    = [double]$mk.Groups[4].Value
            $entry.GetEntMedMs = [double]$mk.Groups[5].Value; $entry.XformMedMs  = [double]$mk.Groups[7].Value
            $entry.SkinMedMs = [double]$mk.Groups[9].Value;   $entry.SkinP95Ms   = [double]$mk.Groups[10].Value
            $entry.BgfMedMs = [double]$mk.Groups[19].Value
        }
        $mc = $rxCounts.Match($sub)
        if ($mc.Success) {
            $entry.AvgEnts = [int]$mc.Groups[1].Value;        $entry.AvgRendered   = [int]$mc.Groups[2].Value
            $entry.AvgXformCalls = [int]$mc.Groups[3].Value;  $entry.AvgSkinRigs   = [int]$mc.Groups[4].Value
            $entry.AvgSkinUpdated = [double]$mc.Groups[5].Value; $entry.AvgSkinVerts = [int]$mc.Groups[7].Value
        }
    }
    $results += [pscustomobject]$entry
}

$summary = [pscustomobject]@{
    Tag        = $Tag
    Timestamp  = $stamp
    RunDir     = $runDir
    LogPath    = $logPath
    ShotsDir   = $shotsDir
    ExitCode   = $proc.ExitCode
    ResX       = $ResX
    ResY       = $ResY
    TargetFps  = $TargetFps
    Benchmarks = $results
    RawLines   = $benchLines
}

$summary | ConvertTo-Json -Depth 6 | Set-Content -Path $summaryJsonPath -Encoding UTF8

Write-Host ""
Write-Host "================ PERFGATE SUMMARY ($Tag) ================"
if ($results.Count -eq 0) {
    Write-Host "WARNING: No [LiveQA][PerfBench] lines matched!"
    $benchLines | ForEach-Object { Write-Host $_ }
} else {
    $results | Format-Table Label, Frames, FpsMedian, FpsP95, MsMedian, MsP95, MsMax, Hitches33ms, GameMedMs, RenderMedMs, RenderP95Ms, GpuMedMs, SkinP95Ms, AvgRendered, AvgXformCalls, MeetsTarget -AutoSize
}
Write-Host "Summary JSON: $summaryJsonPath"
Write-Host "Screenshots : $shotsDir"

# ---- Pass/fail gate: steady target FPS = median AND p95 frame time within budget, no frame over 2x budget (p99), game exited cleanly
$budgetMs = 1000.0 / $TargetFps
$gateRows = @()
$gatePass = ($results.Count -gt 0) -and ($proc.ExitCode -eq 0)
foreach ($r in $results) {
    $ok = ($r.MsMedian -le $budgetMs) -and ($r.MsP95 -le $budgetMs) -and ($r.MsP99 -le (2.0 * $budgetMs))
    if (-not $ok) { $gatePass = $false }
    $gateRows += [pscustomobject]@{ Label = $r.Label; MedMs = $r.MsMedian; P95Ms = $r.MsP95; P99Ms = $r.MsP99; Budget = [Math]::Round($budgetMs, 2); Pass = $ok }
}
Write-Host ""
Write-Host "---- GATE (median & p95 <= $([Math]::Round($budgetMs,2)) ms, p99 <= $([Math]::Round(2*$budgetMs,2)) ms) ----"
$gateRows | Format-Table -AutoSize
Write-Host ("GATE RESULT: " + $(if ($gatePass) { "PASS" } else { "FAIL" }))
if ($results.Count -gt 0) {
    $latestPath = Join-Path (Split-Path $runDir -Parent) "latest_perf_summary.json"
    Copy-Item -Path $summaryJsonPath -Destination $latestPath -Force
}
if (-not $gatePass) { exit 1 }
exit 0
