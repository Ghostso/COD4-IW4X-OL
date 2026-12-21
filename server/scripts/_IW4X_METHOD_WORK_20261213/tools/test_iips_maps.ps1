# Batch matrix: extract IIPS maps, load them through the zcache junction and
# classify SV_Map success.  Read-only on the retail install; temporary junction
# is removed at the end unless -KeepJunction is given.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\test_iips_maps.ps1
#   powershell ... tools\test_iips_maps.ps1 -Maps mp_nuked,mp_dome -Live
#   powershell ... tools\test_iips_maps.ps1 -All -KeepJunction
param(
    [string[]]$Maps = @('mp_nuked','mp_dome','mp_offshore','mp_mountain',
                        'mp_mogadishu_sh','mp_highrise','mp_afghan',
                        'mp_crash_tropical','mp_cross_fire','mp_overgrown'),
    [switch]$All,
    [switch]$Live,
    [switch]$KeepJunction,
    [int]$Seconds = 12
)

$Project = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Main = Join-Path $GameDir 'main'
$Iips = Join-Path $GameDir 'IIPS\IIPSDownload'
$Cache = Join-Path $Project 'build\iips_cache'
$Link = Join-Path $Main 'zcache'
$Extract = Join-Path $PSScriptRoot 'extract_ifs_ff.py'
$RunProbe = Join-Path $PSScriptRoot 'run_probe.ps1'
$OutDir = Join-Path $Project 'build\regress'
New-Item -ItemType Directory -Force $Cache, $OutDir | Out-Null

function Get-Token([string]$name) {
    if ($name -match '^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?(.+?)_V\d+(?:\.\d+)?\.ifs$') {
        return $Matches[1]
    }
    return $null
}

if (-not (Test-Path $Link)) {
    cmd /c mklink /J "$Link" "$Cache" | Out-Null
    if (-not (Test-Path $Link)) { Write-Output "cannot create junction $Link"; exit 2 }
}

if ($All) {
    $Maps = Get-ChildItem $Iips -Filter 'ff_*.ifs' |
        Where-Object { $_.Name -notmatch '\.\d+\.ifs$' } |
        ForEach-Object { Get-Token $_.Name } |
        Where-Object { $_ -match '^(mp|zm|za)_' } |
        Sort-Object -Unique
}

$rows = @()
if (-not (Test-Path $Iips)) {
    Write-Output "cannot enumerate $Iips"
    exit 2
}
try {
foreach ($m in $Maps) {
    $ff = Join-Path $Cache ($m + '.ff')
    if (-not (Test-Path $ff)) {
        # Prefer the exact-token .ifs over addon variants (see setup_iips_cache).
        $pat = '^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?' + [regex]::Escape($m) + '_V\d'
        $cands = Get-ChildItem $Iips -Filter ("ff_*{0}_V*.ifs" -f $m) |
            Where-Object { $_.Name -notmatch '\.\d+\.ifs$' }
        $ifs = $cands | Where-Object { $_.Name -match $pat } |
            Sort-Object Length -Descending | Select-Object -First 1
        if (-not $ifs) { $ifs = $cands | Sort-Object Length -Descending | Select-Object -First 1 }
        if (-not $ifs) { $rows += [pscustomobject]@{Map=$m;Result='NO-IFS';Brush='-';Spawns='-';Fault='-'}; continue }
        & python -X utf8 $Extract $ifs.FullName $Cache | Out-Null
    }
    $log = "iips_$m"
    $probeArgs = @('-NoProfile','-ExecutionPolicy','Bypass','-File',$RunProbe,
              '-Seconds',"$Seconds",'-Log',$log,'-MapName',$m,'-IipsCache')
    if ($Live) { $probeArgs += '-Live'; $probeArgs += '-CmdFile'; $probeArgs += 'build\walk.bin' }
    # Retry: a probe launched right after many others occasionally fails in
    # Com_Init (0xC4A7A1) or times out on a slow zone load.  Delete the old
    # log first so a failed launch can never be judged from stale output.
    $outFile = Join-Path (Join-Path $Project 'build') ($log + '.out')
    $text = ''
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        if (Test-Path $outFile) { Remove-Item $outFile -Force }
        & powershell @probeArgs | Out-Null
        $text = if (Test-Path $outFile) { Get-Content $outFile -Raw } else { '' }
        $faulty = ($text -match '\[probe\] fault code=') -or ($text -match '\[FATAL\]')
        $svOk = ($text -match 'SV_Map returned') -and (-not $faulty)
        # Live requires a step line at or beyond 64 (the loop prints every 64).
        $stepOk = @([regex]::Matches($text, '\[live\] step=(\d+)') |
            ForEach-Object { [int]$_.Groups[1].Value } |
            Where-Object { $_ -ge 64 }).Count -gt 0
        $liveOk = ($text -match '\[live\] online') -and $stepOk
        if ($svOk -and (-not $Live -or $liveOk)) { break }
        if ($attempt -lt 3) { Start-Sleep -Milliseconds 1200 }
    }
    Copy-Item $outFile (Join-Path $OutDir ($log + '.out')) -Force -ErrorAction SilentlyContinue
    $faulty = ($text -match '\[probe\] fault code=') -or ($text -match '\[FATAL\]')
    $stepOk = @([regex]::Matches($text, '\[live\] step=(\d+)') |
        ForEach-Object { [int]$_.Groups[1].Value } |
        Where-Object { $_ -ge 64 }).Count -gt 0
    $liveOk = ($text -match '\[live\] online') -and $stepOk
    $result = if ((-not $faulty) -and
                   $text -match '\[svmain\] main-thread SV_Map returned' -and
                   (-not $Live -or $liveOk)) { 'OK' }
              elseif ((-not $faulty) -and $text -match '\[svdrive\] host: SV_Map returned') { 'PARTIAL' }
              else { 'FAIL' }
    $brush = if ($text -match 'cm: brushN=(\d+)') { $Matches[1] } else { '-' }
    $spawn = if ($text -match '\[spawns\] (\d+) spawn points') { $Matches[1] } else { '-' }
    $fault = if ($text -match '\[probe\] fault code=0x[0-9A-F]+ at=(0x[0-9A-F]+)') { $Matches[1] } else { '-' }
    $rows += [pscustomobject]@{Map=$m;Result=$result;Brush=$brush;Spawns=$spawn;Fault=$fault}
    Write-Output ("{0,-20} {1,-8} brushes={2,-6} spawns={3,-4} fault={4} live={5}" -f $m,$result,$brush,$spawn,$fault,$liveOk)
}

} finally {
    if (-not $KeepJunction -and (Test-Path $Link)) {
        $it = Get-Item $Link -Force
        if (($it.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0) {
            cmd /c rmdir "$Link" | Out-Null
            if (Test-Path $Link) { Write-Output "warning: failed to remove junction $Link" }
            else { Write-Output "junction removed" }
        } else {
            Write-Output "warning: $Link is not a junction; left in place"
        }
    }
}

$table = ($rows | Format-Table -AutoSize | Out-String)
$table | Set-Content (Join-Path $OutDir 'iips_matrix.txt') -Encoding UTF8
$ok = @($rows | Where-Object { $_.Result -eq 'OK' }).Count
$bad = @($rows | Where-Object { $_.Result -ne 'OK' }).Count
Write-Output "`n$table"
Write-Output "OK=$ok total=$($rows.Count) matrix=build\regress\iips_matrix.txt"
if ($rows.Count -eq 0) { Write-Output "no maps tested"; exit 2 }
if ($bad -gt 0) { exit 1 }

