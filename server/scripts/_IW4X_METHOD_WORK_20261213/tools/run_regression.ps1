# One-command regression for the CODOL dedicated host.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_regression.ps1
#
# Runs every host self-test plus the live-loop scenarios and prints a summary.
# Exit code 0 = all PASS. Logs land in build\regress\.
param(
    [switch]$SkipGenerate,
    [int]$LiveSeconds = 22,
    [switch]$Iips,
    [switch]$AllowStale
)

$Project = Split-Path -Parent $PSScriptRoot
# Game body sits next to the project directory (no non-ASCII literals here:
# Windows PowerShell 5 reads this file in the ANSI codepage when saved as UTF-8).
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Exe = Join-Path $Project 'build\bin\codol_dedi.exe'
$RunProbe = Join-Path $PSScriptRoot 'run_probe.ps1'
$Build = Join-Path $Project 'build'
$ResDir = Join-Path $Build 'regress'
New-Item -ItemType Directory -Force $ResDir | Out-Null

if (-not (Test-Path $Exe)) {
    Write-Output "regression: missing $Exe (run tools\rebuild.cmd first)"
    exit 2
}
# A failed merge leaves the previous exe in place; refuse to report a PASS for
# code that was never compiled.  .c/.h only (generated .inc tables are inputs).
$exeTime = (Get-Item $Exe).LastWriteTime
$newer = @(Get-ChildItem (Join-Path $Project 'src') -File |
    Where-Object { ($_.Extension -eq '.c' -or $_.Extension -eq '.h') -and
                   $_.LastWriteTime -gt $exeTime })
if ($newer.Count -gt 0 -and -not $AllowStale) {
    Write-Output ("regression: STALE BINARY: {0} source file(s) newer than the exe (e.g. {1}); " +
                  "run tools\rebuild.cmd (or pass -AllowStale)") -f $newer.Count, $newer[0].Name
    exit 4
}

$results = @()
function Add-Result([string]$name, [bool]$ok, [string]$detail) {
    $script:results += [pscustomobject]@{
        Test = $name
        Result = $(if ($ok) { 'PASS' } else { 'FAIL' })
        Detail = $detail
    }
}
function Clear-OlEnv {
    # Clear every OL_* variable: the in-process self-test runs launch the EXE
    # directly (not via run_probe), so a leftover OL_SV_ZONE_NAME / OL_LIVE_* /
    # OL_IIPS_CACHE from the caller would silently change what is tested.
    Get-ChildItem env: | Where-Object { $_.Name -like 'OL_*' } |
        ForEach-Object { Remove-Item ("env:" + $_.Name) -ErrorAction SilentlyContinue }
}

# --- prerequisites: usercmd streams -----------------------------------------
$gen = Join-Path $PSScriptRoot 'gen_usercmd_stream.py'
$streams = [ordered]@{
    'walk.bin' = 'walk'
    'walk0.bin' = 'walk0'
    'turn.bin' = 'turn'
    'fire.bin' = 'fire'
    'idle.bin' = 'idle'
    'jump.bin' = 'jump'
    'crouch.bin' = 'crouch'
    'prone.bin' = 'prone'
}
if (-not $SkipGenerate) {
    foreach ($name in $streams.Keys) {
        $path = Join-Path $Build $name
        if (Test-Path $path) { continue }
        & python -X utf8 $gen $path '1234ABCD' $streams[$name] | Out-Null
        if ($LASTEXITCODE -ne 0) {
            Write-Output "regression: failed to generate $name"
            exit 2
        }
    }
}

# --- usercmd decoder corpus (600 cases from the frozen reference encoder) ----
$cases = Join-Path $PSScriptRoot 'cases.txt'
$casesGen = Join-Path $PSScriptRoot 'gen_user_cases.py'
if (-not $SkipGenerate -and -not (Test-Path $cases)) {
    & python -X utf8 $casesGen $cases | Out-Null
}
if (Test-Path $cases) {
    Clear-OlEnv
    # The EXE opens this path through the ANSI CRT: use an ASCII temp path with
    # a unique name so concurrent regression runs cannot overwrite each other.
    $tmpCases = Join-Path ([System.IO.Path]::GetTempPath()) `
        ("codol_cases_{0}.txt" -f [guid]::NewGuid().ToString('N'))
    Copy-Item $cases $tmpCases -Force
    Set-Item env:OL_USERCMD_TEST $tmpCases
    Push-Location $GameDir
    $out = (& $Exe --probe 2>&1 | Out-String)
    $code = $LASTEXITCODE
    Pop-Location
    Remove-Item $tmpCases -Force -ErrorAction SilentlyContinue
    Set-Content -Path (Join-Path $ResDir 'OL_USERCMD_TEST.log') -Value $out -Encoding UTF8
    $ok = ($code -eq 0) -and ($out -match '\[ucselftest\] PASS \(mismatches=0\)')
    Add-Result 'OL_USERCMD_TEST' $ok ("exit=$code")
} else {
    Add-Result 'OL_USERCMD_TEST' $false 'cases.txt missing'
}
Clear-OlEnv

# --- host self-tests ---------------------------------------------------------
$selftests = @(
    @{ Env = 'OL_SERVER_TEST'; Pattern = '\[servertest\] PASS \(0 failures' },
    @{ Env = 'OL_GAME_TEST';   Pattern = '\[gametest\] PASS' },
    @{ Env = 'OL_SNAP_TEST';   Pattern = '\[snaptest\] PASS' },
    @{ Env = 'OL_FIRE_TEST';   Pattern = '\[firetest\] PASS \(0 failures' },
    @{ Env = 'OL_COMBAT_TEST'; Pattern = '\[combattest\] PASS \(0 failures' },
    @{ Env = 'OL_WEAPON_TEST'; Pattern = '\[weapontest\] PASS \(0 failures' },
    @{ Env = 'OL_EQUIP_TEST';  Pattern = '\[equiptest\] PASS \(0 failures' },
    @{ Env = 'OL_NAV_TEST';    Pattern = '\[navtest\] PASS \(0 failures' },
    @{ Env = 'OL_GSC_TEST';    Pattern = '\[gsctest\] PASS \(0 failures' }
)
foreach ($t in $selftests) {
    Clear-OlEnv
    Set-Item -Path ("env:" + $t.Env) -Value '1'
    Push-Location $GameDir
    $out = (& $Exe --probe 2>&1 | Out-String)
    $code = $LASTEXITCODE
    Pop-Location
    Set-Content -Path (Join-Path $ResDir ($t.Env + '.log')) -Value $out -Encoding UTF8
    $ok = ($code -eq 0) -and ($out -match $t.Pattern)
    Add-Result $t.Env $ok ("exit=$code")
}
Clear-OlEnv

# --- live-loop scenarios -----------------------------------------------------
# -survive: the process must still be running when the probe window ends
# (run_probe prints exited=False) and the log must contain no Com_Error /
# engine exit.  Marker-only checks hid a remap that aborted SV_Map and died.
function Run-Live([string]$name, [hashtable]$probeArgs, [string]$pattern, [int]$seconds = 0, [switch]$survive) {
    if ($seconds -le 0) { $seconds = $LiveSeconds }
    $log = "regress_$name"
    $outFile = Join-Path $Build ($log + '.out')
    $argList = @('-NoProfile', '-ExecutionPolicy', 'Bypass', '-File', $RunProbe,
                 '-Seconds', "$seconds", '-Log', $log)
    foreach ($k in $probeArgs.Keys) {
        $v = $probeArgs[$k]
        if ($v -is [bool]) { if ($v) { $argList += $k } }
        else { $argList += $k; $argList += "$v" }
    }
    $ok = $false; $detail = ''; $attempts = 0
    # Engine boot occasionally fails once when many probe processes run back to
    # back (Com_Init stage, 0xC4A7A1 strlen with a baked string pointer);
    # retry up to three attempts.  Each failed attempt's log is preserved so a
    # retried PASS never hides the failure evidence.
    for ($attempt = 1; $attempt -le 3 -and -not $ok; $attempt++) {
        $attempts = $attempt
        if (Test-Path $outFile) { Remove-Item $outFile -Force }
        $runOut = & powershell @argList | Out-String
        Start-Sleep -Milliseconds 1500   # stdout file lags process exit
        $text = ''
        if (Test-Path $outFile) { $text = Get-Content $outFile -Raw }
        $attemptOk = ($text -match $pattern) -and ($text -notmatch '\[probe\] fault code=') -and ($text -notmatch '\[FATAL\]')
        $survOk = $true
        if ($survive) {
            $survOk = ($runOut -match 'exited=False') -and ($text -notmatch '\[comerror\]') -and ($text -notmatch '\[engine\] exit')
            $attemptOk = $attemptOk -and $survOk
        }
        if (-not $attemptOk) {
            Copy-Item $outFile (Join-Path $ResDir ($name + ".attempt$attempt.out")) -Force -ErrorAction SilentlyContinue
        }
        Copy-Item $outFile (Join-Path $ResDir ($name + '.out')) -Force -ErrorAction SilentlyContinue
        $ok = $attemptOk
        $detail = if ($text -match $pattern) { 'marker ok' } else { 'missing: ' + $pattern }
        if ($text -match '\[probe\] fault code=') { $detail += ', unhandled fault' }
        if (-not $survOk) { $detail += ', died early or Com_Error' }
        if (-not $ok -and $attempt -lt 3) {
            $detail += ' (retrying)'
            Start-Sleep -Milliseconds 1200
        }
    }
    if ($ok -and $attempts -gt 1) { $detail += " (pass on attempt $attempts)" }
    Add-Result $name $ok $detail
}

# single player: engine boot + live movement
Run-Live 'live_basic' @{ '-Live' = $true; '-CmdFile' = 'build\turn.bin' } `
    '\[live\] step=64[\s\S]*state=1'

# two players: client0 kills client1, client1 respawns, ps2 is resynced
Run-Live 'live_2p_respawn' @{ '-Live' = $true; '-TwoP' = $true;
    '-CmdFile' = 'build\fire.bin'; '-CmdFile2' = 'build\idle.bin' } `
    'ps2 synced to \(-?[0-9]+ -?[0-9]+ -?[0-9]+\)'

# jump button decoded from the usercmd stream + host vertical physics
Run-Live 'live_jump' @{ '-Live' = $true; '-JumpWire' = $true;
    '-CmdFile' = 'build\jump.bin' } `
    '\[jumphost\] launch'

# time limit -> intermission -> round 2 with full resync
Run-Live 'live_round' @{ '-Live' = $true; '-TwoP' = $true;
    '-CmdFile' = 'build\walk0.bin'; '-CmdFile2' = 'build\idle.bin';
    '-LiveTimeLimit' = '3000' } `
    'round 2 started: resync'

# score limit -> game over (simulation freezes)
Run-Live 'live_score' @{ '-Live' = $true; '-TwoP' = $true;
    '-CmdFile' = 'build\fire.bin'; '-CmdFile2' = 'build\idle.bin';
    '-LiveScoreLimit' = '1' } `
    'score limit reached: team 0 wins'

# 2P snapshot entity segment: both players encoded (> single-entity length)
Run-Live 'live_snap_ents' @{ '-Live' = $true; '-TwoP' = $true;
    '-SnapEnts' = $true; '-CmdFile' = 'build\idle.bin';
    '-CmdFile2' = 'build\idle.bin' } `
    '\[snap\] step=\d+ len=1[1-9][0-9]' 10

# game over -> automatic new match, both engine states resynced
Run-Live 'live_restart' @{ '-Live' = $true; '-TwoP' = $true;
    '-CmdFile' = 'build\fire.bin'; '-CmdFile2' = 'build\idle.bin';
    '-LiveScoreLimit' = '1'; '-LiveRestart' = '1500' } `
    'match restarted \(round 1\)' 14

# four simulated clients: heap playerStates + 4-entity snapshot
Run-Live 'live_clients4' @{ '-Live' = $true; '-Clients' = '4';
    '-SnapEnts' = $true; '-CmdFile' = 'build\idle.bin' } `
    'extra clients: total=4[\s\S]*\[snap\] step=\d+ len=143[\s\S]*\[snap\] c=3 step=\d+ len=144' 10

# eight simulated clients (README claims 2..8): exactly 8 entities (len=198;
# 4 clients = 143, 2P = 115 -- one entity adds 14-15 bytes).
Run-Live 'live_clients8' @{ '-Live' = $true; '-Clients' = '8';
    '-SnapEnts' = $true; '-CmdFile' = 'build\idle.bin' } `
    'extra clients: total=8[\s\S]*\[live\] online[^\r\n]*clients=8[\s\S]*\[snap\] step=\d+ len=198[\s\S]*\[snap\] c=7 step=\d+ len=199' 12

# host stance: crouch height 40 + engine maxspeed 0.65
Run-Live 'live_crouch' @{ '-Live' = $true; '-ExtraBtns' = '0';
    '-CmdFile' = 'build\crouch.bin' } `
    'stance -> 2[\s\S]*tgt=40' 8

# host stance: prone height 11 + engine maxspeed 0.2
Run-Live 'live_prone' @{ '-Live' = $true; '-ExtraBtns' = '0';
    '-CmdFile' = 'build\prone.bin' } `
    'stance -> 3[\s\S]*tgt=11' 8

# in-process map change (OL_SV_REMAP): second SV_Map replaces the entity lump
Run-Live 'live_remap' @{ '-Live' = $true; '-MapName' = 'mp_firingrange';
    '-Remap' = 'mp_killhouse_sh'; '-CmdFile' = 'build\idle.bin' } `
    "switching 'mp_firingrange' -> 'mp_killhouse_sh'[\s\S]*\[remap\] second SV_Map returned level=[0-9A-F]+ ents=[0-9A-F]+ readable=1[\s\S]*\[live\] step=64[^\r\n]*state=1" 40 -survive

# delayed rotation: switch only after the live loop has been running
Run-Live 'live_remap_delayed' @{ '-Live' = $true; '-MapName' = 'mp_firingrange';
    '-Remap' = 'mp_killhouse_sh'; '-RemapAfterMs' = '6000'; '-CmdFile' = 'build\idle.bin' } `
    "\[live\] step=64[\s\S]*switching 'mp_firingrange' -> 'mp_killhouse_sh'[\s\S]*\[live\] step=64" 50 -survive

# Real rotation (default since 2026-12-08): shutdown -> release old map's
# zones via 0x49F4D0(idx,0) + slot-name clear -> load new map.  The third
# load must be a genuine re-read: no host map_ents record, no CM halt, live
# loop keeps stepping, process alive at the end, no Com_Error.
$noFallback = '(?![\s\S]*(restored from record|using host map_ents record|CM not reloaded))'
Run-Live 'live_remap_aba' @{ '-Live' = $true; '-MapName' = 'mp_firingrange';
    '-Remap' = 'mp_killhouse_sh,mp_firingrange'; '-CmdFile' = 'build\idle.bin' } `
    "^$noFallback[\s\S]*old map 'mp_killhouse_sh': [1-9] zone\(s\) released[\s\S]*second SV_Map returned level=[0-9A-F]+ ents=[0-9A-F]+ readable=1[\s\S]*\[live\] step=640" 45 -survive

# A->B->C and a 4-switch rotation need IIPS maps; the setup script is the
# sanctioned cache writer and is a no-op when the .ff is already extracted.
foreach ($m in 'mp_nuked', 'mp_dome') {
    & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'setup_iips_cache.ps1') -Map $m | Out-Null
}
Run-Live 'live_remap_abc' @{ '-Live' = $true; '-IipsCache' = $true; '-MapName' = 'mp_firingrange';
    '-Remap' = 'mp_killhouse_sh,mp_nuked'; '-CmdFile' = 'build\idle.bin' } `
    "^$noFallback[\s\S]*switching 'mp_killhouse_sh' -> 'mp_nuked'[\s\S]*second SV_Map returned level=[0-9A-F]+ ents=[0-9A-F]+ readable=1[\s\S]*\[live\] step=640" 45 -survive
Run-Live 'live_remap_rot4' @{ '-Live' = $true; '-IipsCache' = $true; '-MapName' = 'mp_firingrange';
    '-Remap' = 'mp_killhouse_sh,mp_nuked,mp_dome,mp_firingrange'; '-CmdFile' = 'build\idle.bin' } `
    "^$noFallback[\s\S]*switching 'mp_dome' -> 'mp_firingrange' \(3/4\)[\s\S]*second SV_Map returned level=[0-9A-F]+ ents=[0-9A-F]+ readable=1[\s\S]*\[live\] step=1280" 75 -survive

# navigation graph + bots: client0 and clients 2..3 are driven by the graph.
# Assertions: the graph is non-empty, and client0's Y changes between the two
# step=64 prints (proves movement; a standing bot keeps the same origin).
# HANDOFF §12.68: the graph used to be built from the POST-filter lump, so
# every map with >1900 entities (all node_* dropped) got 0 nodes.
Run-Live 'live_nav_bots' @{ '-Live' = $true; '-Clients' = '4'; '-Bots' = $true;
    '-CmdFile' = 'build\idle.bin' } `
    "\[nav\] graph: [1-9]\d* node\(s\)[\s\S]*\[live\] step=64[^\r\n]*origin=\([^\r\n]*\)[\s\S]*\[live\] step=64[^\r\n]*origin=\([^\r\n]*\)" 25

# HANDOFF §12.68 gap: a >1900-entity map (node_* filtered from the lump).
# The graph must be built from the ORIGINAL lump: >=1000 nodes (1831 measured).
& powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'setup_iips_cache.ps1') -Map 'mp_highrise' | Out-Null
Run-Live 'live_nav_bots_highrise' @{ '-Live' = $true; '-IipsCache' = $true; '-MapName' = 'mp_highrise';
    '-Clients' = '4'; '-Bots' = $true; '-CmdFile' = 'build\idle.bin' } `
    "\[nav\] graph: [1-9]\d{3,} node\(s\)[\s\S]*\[live\] step=64[^\r\n]*origin=\([^\r\n]*\)[\s\S]*\[live\] step=64[^\r\n]*origin=\([^\r\n]*\)" 30

# second map: mp_killhouse_sh loads its zone/CM and the live loop moves
Run-Live 'live_killhouse' @{ '-Live' = $true; '-MapName' = 'mp_killhouse_sh';
    '-CmdFile' = 'build\walk.bin' } `
    "map identity overridden: 'mp_killhouse_sh'[\s\S]*\[live\] step=64" 10

# optional: IIPS-extracted maps served from build\iips_cache (creates a
# temporary junction under COD OL\main and removes it at the end)
if ($Iips) {
    Run-Live 'live_iips_nuked' @{ '-Live' = $true; '-IipsCache' = $true;
        '-MapName' = 'mp_nuked'; '-CmdFile' = 'build\walk.bin' } `
        "map identity overridden: 'mp_nuked'[\s\S]*\[live\] step=64" 10
    Run-Live 'live_iips_dome' @{ '-Live' = $true; '-IipsCache' = $true;
        '-MapName' = 'mp_dome'; '-CmdFile' = 'build\walk.bin' } `
        "map identity overridden: 'mp_dome'[\s\S]*\[live\] step=64" 10
    # biggest map: >2046 entities (node_* filtered) + Com_Error inside SV_Map
    Run-Live 'live_iips_highrise' @{ '-Live' = $true; '-IipsCache' = $true;
        '-MapName' = 'mp_highrise'; '-CmdFile' = 'build\walk.bin' } `
        "map identity overridden: 'mp_highrise'[\s\S]*\[live\] step=64" 14
    # former 0x2D290000-dependency map, now loads (9173 brushes)
    Run-Live 'live_iips_cargoship' @{ '-Live' = $true; '-IipsCache' = $true;
        '-MapName' = 'mp_cargoship'; '-CmdFile' = 'build\walk.bin' } `
        "map identity overridden: 'mp_cargoship'[\s\S]*\[live\] step=64" 14
    # DLC map, loads from the IIPS cache
    Run-Live 'live_iips_boomtown' @{ '-Live' = $true; '-IipsCache' = $true;
        '-MapName' = 'mp_boomtown'; '-CmdFile' = 'build\walk.bin' } `
        "map identity overridden: 'mp_boomtown'[\s\S]*\[live\] step=64" 14
}

# --- boot stability ----------------------------------------------------------
# The Com_Init soundalias/DB race (HANDOFF §12.52) only shows up when boots
# run back to back: one probe occasionally died at 0xC4A7A1.  Twelve rapid
# boots with a bogus map (fast exit after Com_Init) must all reach SV_Map
# without a fault.  This is the permanent guard for that fix.
$bootN = 12
$bootFaults = 0
for ($bi = 1; $bi -le $bootN; ++$bi) {
    $blog = "regress_bootstress_$bi"
    $bout = Join-Path $Build ($blog + '.out')
    # Never let a previous run's log satisfy this iteration.
    if (Test-Path $bout) { Remove-Item $bout -Force }
    & powershell -NoProfile -ExecutionPolicy Bypass -File $RunProbe `
        -Seconds 8 -Log $blog -MapName mp_zz_nonexistent | Out-Null
    if (-not (Test-Path $bout)) { $bootFaults++; continue }
    $bt = Get-Content $bout -Raw
    # Positive marker: the boot reached the SV_Map/zone-load stage, not just
    # "did not crash".  A silent early exit must count as a failure.
    $reached = $bt -match '\[svdrive\] dvars set: mapname=mp_zz_nonexistent'
    if (-not $reached -or $bt -match '\[probe\] fault code=') { $bootFaults++ }
}
Add-Result 'boot_stress' ($bootFaults -eq 0) ("$bootN boots, faults=$bootFaults")

# --- summary ----------------------------------------------------------------
$failed = @($results | Where-Object { $_.Result -eq 'FAIL' }).Count
$table = ($results | Format-Table -AutoSize | Out-String)
$summary = $table + "total=$($results.Count) failed=$failed"
$summary | Set-Content -Path (Join-Path $ResDir 'SUMMARY.txt') -Encoding UTF8
Write-Output $summary

if ($Iips) {
    $setup = Join-Path $PSScriptRoot 'setup_iips_cache.ps1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $setup -Remove | Out-Null
    Write-Output "iips: junction removed"
}

if ($failed -gt 0) { exit 1 }
exit 0

