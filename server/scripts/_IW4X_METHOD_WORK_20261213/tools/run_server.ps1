# Launch the CODOL dedicated server (host) for one map and keep it running.
# This is the "double-click" entry point: it reads dedicated.cfg (next to this
# project), prepares the map (IIPS cache when needed), sets the headless
# environment the host expects, starts codol_dedi.exe and waits until it exits
# (Ctrl+C stops it).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_server.ps1
#   powershell ... tools\run_server.ps1 -Map mp_killhouse_sh -Live
#   powershell ... tools\run_server.ps1 -Map mp_highrise -IipsCache -Live
#   powershell ... tools\run_server.ps1 -Cfg my_server.cfg
param(
    [string]$Map = '',
    [string]$Cfg = '',
    [switch]$IipsCache,
    [switch]$Live,
    [string]$CmdFile = '',
    [string]$Log = ''
)

$Project = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Exe = Join-Path $Project 'build\bin\codol_dedi.exe'
if (-not (Test-Path $Exe)) {
    Write-Output "run_server: missing $Exe (run tools\rebuild.cmd first)"
    exit 2
}

# --- dedicated.cfg (key = value, '#' comments) -------------------------------
$conf = @{}
$cfgPath = if ($Cfg) { $Cfg } else { Join-Path $Project 'dedicated.cfg' }
if ($Cfg -and -not (Test-Path $cfgPath)) {
    # A relative -Cfg is resolved against the project, not the caller's cwd.
    $alt = Join-Path $Project $Cfg
    if (Test-Path $alt) { $cfgPath = $alt }
}
if (Test-Path $cfgPath) {
    Get-Content $cfgPath | ForEach-Object {
        $line = $_.Trim()
        if (-not $line -or $line.StartsWith('#')) { return }
        # Drop an inline comment: '#' at the start of a word.
        $hash = [regex]::Match($line, '\s#')
        if ($hash.Success) { $line = $line.Substring(0, $hash.Index).Trim() }
        $i = $line.IndexOf('=')
        if ($i -gt 0) {
            $k = $line.Substring(0, $i).Trim()
            $v = $line.Substring($i + 1).Trim()
            if ($k) { $conf[$k] = $v }
        }
    }
}
$useLive = [bool]$Live
$useIips = [bool]$IipsCache
if (-not $Map) { $Map = if ($conf['map']) { $conf['map'] } else { 'mp_firingrange' } }
if (-not $CmdFile) { $CmdFile = if ($conf['cmd_file']) { $conf['cmd_file'] } else { 'build\idle.bin' } }
if (-not $Log) { $Log = if ($conf['log']) { $conf['log'] } else { 'server' } }
if (-not $Live -and $conf['live'] -eq '1') { $useLive = $true }
if (-not $IipsCache -and $conf['iips_cache'] -eq '1') { $useIips = $true }

# Headless server environment (same set the probe/regression use).
$env:OL_FIXA='1'; $env:OL_NOMODAL='1'; $env:OL_NO_TRACE='1'; $env:OL_SKIP_UI='1'
$env:OL_SVDRIVE='1'; $env:OL_NO_CFRAME='1'; $env:OL_SV_ZONE='1'
$env:OL_SV_NOZONESET='1'; $env:OL_SV_ZONEQUEUE='1'; $env:OL_SV_POKE='1'
$env:OL_SV_TICK='1'; $env:OL_SV_STATE='3'; $env:OL_SV_FAKECLI='1'
$env:OL_FAKE_DRIVE='1'; $env:OL_SV_MAIN='1'; $env:OL_SV_CLIP='1'
$env:OL_LIVE=''; $env:OL_LIVE_2P=''; $env:OL_LIVE_CLIENTS=''; $env:OL_PM_CMDFILE=''
$env:OL_SV_ZONE_NAME=$Map
$env:OL_PROBE_LOG = Join-Path $Project "build\$Log.txt"

if ($useLive) {
    $env:OL_LIVE='1'
    $cmd = Join-Path $Project $CmdFile
    if (Test-Path $cmd) {
        $env:OL_PM_CMDFILE = $cmd
        $env:OL_PM_KEY = if ($conf['cmd_key']) { $conf['cmd_key'] } else { '1234ABCD' }
    }
    else { Write-Output "run_server: cmd_file not found: $cmd (live loop without usercmds)" }
}
if ($conf['remap']) { $env:OL_SV_REMAP = $conf['remap'] }
if ($conf['remap_after']) { $env:OL_SV_REMAP_AFTER_MS = $conf['remap_after'] }

$junction = $false
if ($useIips) {
    $setup = Join-Path $PSScriptRoot 'setup_iips_cache.ps1'
    & powershell -NoProfile -ExecutionPolicy Bypass -File $setup -Map $Map | Out-Null
    if ($LASTEXITCODE -ne 0) {
        Write-Output "run_server: IIPS cache setup failed for '$Map' (exit $LASTEXITCODE)"
        exit 3
    }
    $junction = $true
    # Without this the engine keeps the empty zone prefix and looks for
    # main\<map>.ff even though the zone only exists in zcache\.
    $env:OL_IIPS_CACHE = '1'
}

# Validate the map source (native main\*.ff or the IIPS cache).
$native = Join-Path $GameDir ('main\' + $Map + '.ff')
$cached = Join-Path $Project ('build\iips_cache\' + $Map + '.ff')
if (-not (Test-Path $native) -and -not (Test-Path $cached)) {
    Write-Output "run_server: map '$Map' not found in COD OL\main or build\iips_cache"
    if (-not $useIips) { Write-Output "run_server: the map may be IIPS-only; retry with -IipsCache" }
    if ($junction) { & powershell -NoProfile -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot 'setup_iips_cache.ps1') -Remove | Out-Null }
    exit 3
}

Write-Output "run_server: map=$Map live=$useLive iips=$useIips log=$($env:OL_PROBE_LOG)"
Push-Location $GameDir
$p = Start-Process -FilePath $Exe -ArgumentList '--server' -PassThru -NoNewWindow
$serverExit = 0
try {
    $p.WaitForExit()
    $serverExit = $p.ExitCode
} finally {
    if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
    if ($junction) {
        $setup = Join-Path $PSScriptRoot 'setup_iips_cache.ps1'
        & powershell -NoProfile -ExecutionPolicy Bypass -File $setup -Remove | Out-Null
    }
    Pop-Location
}
exit $serverExit

