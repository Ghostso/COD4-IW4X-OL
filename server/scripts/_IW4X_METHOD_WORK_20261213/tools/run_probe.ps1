# Launch the CODOL dedicated probe with the standard environment and kill it
# after N seconds.  Usage:
#   powershell -ExecutionPolicy Bypass -File tools\run_probe.ps1 -Seconds 30 -Log probe_x
#     [-CmdFile build\turn.bin] [-Key 1234ABCD] [-Live] [-Dummy] [-CmTrace] [-Pm]
#     [-Hit] [-SnapEnts] [-SkipFrame1]
param(
    [int]$Seconds = 30,
    [string]$Log = 'probe_run',
    [string]$CmdFile = '',
    [string]$Key = '1234ABCD',
    [switch]$Live,
    [switch]$Dummy,
    [switch]$CmTrace,
    [switch]$Pm,
    [switch]$Hit,
    [switch]$SnapEnts,
    [int]$SnapPmType = -1,
    [switch]$Jump,
    [switch]$Jump2,
    [switch]$JumpTest,
    [switch]$JumpHost,
    [switch]$JumpWire,
    [switch]$JumpPm0,
    [switch]$TwoP,
    [string]$CmdFile2 = '',
    [switch]$SkipFrame1,
    [int]$LiveTimeLimit = 0,
    [int]$LiveScoreLimit = 0,
    [int]$LiveRestart = 0,
    [int]$Clients = 0,
    [string]$ExtraBtns = '',
    [string]$ForceStance = '',
    [string]$MapName = '',
    [switch]$IipsCache,
    [switch]$SpawnCensus,
    [string]$Remap = '',
    [int]$RemapAfterMs = 0,
    [switch]$Bots,
    [int]$Bridge = 0,
    [switch]$TestDamage,
    [string]$Mode = '--probe'
)

$Project = Split-Path -Parent $PSScriptRoot
# Game body sits next to this project directory (avoid non-ASCII literals here:
# Windows PowerShell 5 reads this file in the ANSI codepage when saved as UTF-8).
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Out = Join-Path $Project "build\$Log.out"
$Err = Join-Path $Project "build\$Log.err"

$env:OL_FIXA='1'; $env:OL_NOMODAL='1'; $env:OL_NO_TRACE='1'; $env:OL_SKIP_UI='1'
$env:OL_SVDRIVE='1'; $env:OL_NO_CFRAME='1'; $env:OL_SV_ZONE='1'
$env:OL_SV_NOZONESET='1'; $env:OL_SV_ZONEQUEUE='1'; $env:OL_SV_POKE='1'
$env:OL_SV_TICK='1'; $env:OL_SV_STATE='3'; $env:OL_SV_FAKECLI='1'
$env:OL_FAKE_DRIVE='1'; $env:OL_SV_MAIN='1'; $env:OL_SV_CLIP='1'
$env:OL_PROBE_LOG = Join-Path $Project "build\$Log.txt"
$env:OL_PM_CMDFILE = ''; $env:OL_PM_KEY = ''
$env:OL_LIVE=''; $env:OL_LIVE_DUMMY=''; $env:OL_CM_TEST=''; $env:OL_CM_TRACE_MAIN=''
$env:OL_PM_TEST=''; $env:OL_HIT_TEST=''; $env:OL_SNAP_ENTS=''; $env:OL_SKIP_FRAME1=''; $env:OL_SNAP_PMTYPE=''; $env:OL_JUMP=''; $env:OL_JUMP2=''; $env:OL_JUMPTEST=''; $env:OL_JUMPHOST=''; $env:OL_JUMP_PMTYPE0=''; $env:OL_LIVE_2P=''; $env:OL_PM_CMDFILE2=''; $env:OL_LIVE_TIMELIMIT=''; $env:OL_LIVE_SCORELIMIT=''; $env:OL_LIVE_RESTART=''; $env:OL_LIVE_CLIENTS=''; $env:OL_EXTRA_BTNS=''; $env:OL_FORCE_STANCE=''; $env:OL_SV_ZONE_NAME=''; $env:OL_IIPS_CACHE=''; $env:OL_SPAWN_CENSUS=''; $env:OL_SV_REMAP=''; $env:OL_SV_REMAP_AFTER_MS=''; $env:OL_BOTS=''; $env:OL_BRIDGE=''

if ($CmdFile) {
    $cmdPath = Join-Path $Project $CmdFile
    if (-not (Test-Path $cmdPath) -and -not (Test-Path $CmdFile)) {
        Write-Output "run_probe: cmd file not found: $CmdFile"
        exit 4
    }
    $env:OL_PM_CMDFILE = $cmdPath; $env:OL_PM_KEY = $Key
}
if ($Live) { $env:OL_LIVE='1' }
if ($Dummy) { $env:OL_LIVE_DUMMY='1' }
if ($SnapEnts) { $env:OL_SNAP_ENTS='1' }
if ($SnapPmType -ge 0) { $env:OL_SNAP_PMTYPE = "$SnapPmType" }
if ($Jump) { $env:OL_JUMP='1' }
if ($Jump2) { $env:OL_JUMP2='1' }
if ($JumpTest) { $env:OL_JUMP2='1'; $env:OL_JUMPTEST='1' }
if ($JumpHost) { $env:OL_JUMP2='1'; $env:OL_JUMPHOST='1' }
if ($JumpWire) { $env:OL_JUMPHOST='1' }   # jump bit comes from the usercmd stream
if ($JumpPm0) { $env:OL_JUMP='1'; $env:OL_JUMP_PMTYPE0='1' }
if ($TwoP) { $env:OL_LIVE_2P='1' }
if ($CmdFile2) { $env:OL_PM_CMDFILE2 = Join-Path $Project $CmdFile2 }
if ($LiveTimeLimit -gt 0) { $env:OL_LIVE_TIMELIMIT = "$LiveTimeLimit" }
if ($LiveScoreLimit -gt 0) { $env:OL_LIVE_SCORELIMIT = "$LiveScoreLimit" }
if ($LiveRestart -gt 0) { $env:OL_LIVE_RESTART = "$LiveRestart" }
if ($Clients -gt 0) { $env:OL_LIVE_CLIENTS = "$Clients" }
if ($ExtraBtns) { $env:OL_EXTRA_BTNS = $ExtraBtns }
if ($ForceStance) { $env:OL_FORCE_STANCE = $ForceStance }
if ($MapName) { $env:OL_SV_ZONE_NAME = $MapName }
if ($Remap) { $env:OL_SV_REMAP = $Remap }
if ($RemapAfterMs -gt 0) { $env:OL_SV_REMAP_AFTER_MS = "$RemapAfterMs" }
if ($Bots) { $env:OL_BOTS = '1' }
if ($Bridge -gt 0) { $env:OL_BRIDGE = "$Bridge" }
if ($TestDamage) { $env:OL_BRIDGE_TEST_DAMAGE = "1" } else { Remove-Item Env:OL_BRIDGE_TEST_DAMAGE -ErrorAction SilentlyContinue }
if ($IipsCache) { $env:OL_IIPS_CACHE = '1' }
if ($SpawnCensus) { $env:OL_SPAWN_CENSUS = '1' }
if ($SkipFrame1) { $env:OL_SKIP_FRAME1='1' }
if ($CmTrace -or $Pm -or $Hit) {
    if ($Pm -or $Hit) { $env:OL_CM_TEST='1'; $env:OL_SV_CLIP='1' }
    if ($CmTrace) { $env:OL_CM_TEST='1'; $env:OL_CM_TRACE_MAIN='1' }
    if ($Pm) { $env:OL_PM_TEST='1' }
    if ($Hit) { $env:OL_HIT_TEST='1' }
}

if ($IipsCache) {
    # Ensure the zcache junction and the extracted <map>.ff exist (the setup
    # script is the sanctioned writer; it only creates a junction + cache).
    if (-not $MapName) {
        Write-Output "run_probe: -IipsCache requires -MapName"
    } else {
        $setup = Join-Path $PSScriptRoot 'setup_iips_cache.ps1'
        & powershell -NoProfile -ExecutionPolicy Bypass -File $setup -Map $MapName | Out-Null
        if ($LASTEXITCODE -ne 0) {
            Write-Output "run_probe: IIPS cache setup failed for '$MapName' (exit $LASTEXITCODE)"
            exit 3
        }
    }
}

Push-Location $GameDir
$sw = [Diagnostics.Stopwatch]::StartNew()
$p = Start-Process -FilePath (Join-Path $Project 'build\bin\codol_dedi.exe') `
    -ArgumentList $Mode -RedirectStandardOutput $Out -RedirectStandardError $Err -PassThru
$p.WaitForExit($Seconds * 1000) | Out-Null
$p.Refresh()
$exited = $p.HasExited
$ec = if ($exited) { try { $p.ExitCode } catch { 'n/a' } } else { $null }
if (-not $exited) { Stop-Process -Id $p.Id -Force }
Pop-Location
Write-Output "$Log exited=$exited exitcode=$ec elapsed=$($sw.ElapsedMilliseconds)ms out=$Out"
