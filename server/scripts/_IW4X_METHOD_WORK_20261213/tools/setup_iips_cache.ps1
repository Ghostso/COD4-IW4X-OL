# Prepare a zone cache for maps that only exist as IIPS .ifs files.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\setup_iips_cache.ps1 -Map mp_nuked
#   powershell ... tools\setup_iips_cache.ps1 -Remove
#
# It extracts <map>.ff into build\iips_cache (read-only on IIPS) and creates a
# junction  COD OL\main\zcache -> build\iips_cache  so the engine can open
# "main\zcache\<map>.ff" without any file being copied into the game install.
# The host must be launched with --probe and OL_IIPS_CACHE=1 (-IipsCache).
param(
    [string]$Map = '',
    [switch]$Remove,
    [switch]$List
)

$Project = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Main = Join-Path $GameDir 'main'
$Iips = Join-Path $GameDir 'IIPS\IIPSDownload'
$Cache = Join-Path $Project 'build\iips_cache'
$Link = Join-Path $Main 'zcache'
$Extract = Join-Path $PSScriptRoot 'extract_ifs_ff.py'

New-Item -ItemType Directory -Force $Cache | Out-Null

function Test-IsJunction([string]$p) {
    if (-not (Test-Path $p)) { return $false }
    $it = Get-Item $p -Force
    return (($it.Attributes -band [IO.FileAttributes]::ReparsePoint) -ne 0)
}

if ($Remove) {
    if (-not (Test-Path $Link)) {
        Write-Output "no junction at $Link"; exit 0
    }
    if (-not (Test-IsJunction $Link)) {
        # Never rmdir a real directory the user created under COD OL\main.
        Write-Output "refusing to remove $Link (not a junction)"; exit 6
    }
    cmd /c rmdir "$Link" | Out-Null
    if (Test-Path $Link) { Write-Output "failed to remove junction $Link"; exit 7 }
    Write-Output "removed junction $Link"
    exit 0
}

if ($List) {
    Get-ChildItem $Cache -Filter '*.ff' | Select-Object Name,Length | Sort-Object Name |
        Format-Table -AutoSize
    Write-Output "junction: $(Test-Path $Link)  ($Link -> $Cache)"
    exit 0
}

# junction first (the host resolves "zcache\<name>.ff" relative to COD OL)
$created = $false
if (-not (Test-Path $Link)) {
    cmd /c mklink /J "$Link" "$Cache" | Out-Null
    if (-not (Test-Path $Link)) { Write-Output "failed to create junction $Link"; exit 2 }
    $created = $true
    Write-Output "junction created: $Link -> $Cache"
}

if (-not $Map) { Write-Output "no -Map given; junction ready"; exit 0 }

$dst = Join-Path $Cache ($Map + '.ff')
if (Test-Path $dst) {
    # Already extracted; still make sure the junction exposes it (a stale link
    # would later surface as an engine exit(-1) with main\<map>.ff err=2).
    $viaLink = Join-Path $Link ($Map + '.ff')
    if (-not (Test-Path $viaLink)) {
        if (Test-Path $Link) { cmd /c rmdir "$Link" | Out-Null }
        cmd /c mklink /J "$Link" "$Cache" | Out-Null
        $created = $true
        if (-not (Test-Path $viaLink)) {
            Write-Output "junction does not expose $Map.ff ($Link -> $Cache)"
            if ($created -and (Test-IsJunction $Link)) { cmd /c rmdir "$Link" | Out-Null }
            exit 5
        }
    }
    Write-Output "$Map already extracted ($dst)"; exit 0
}

# Prefer the .ifs whose token is exactly <map> (addon files such as
# ff_*_addon_<map>_V*.ifs also match the glob and can be larger; extracting an
# addon under the map's name would give the engine the wrong zone).
$pat = '^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?' + [regex]::Escape($Map) + '_V\d'
$cands = Get-ChildItem $Iips -Filter ("ff_*{0}_V*.ifs" -f $Map) |
    Where-Object { $_.Name -notmatch '\.\d+\.ifs$' }
$ifs = $cands | Where-Object { $_.Name -match $pat } |
    Sort-Object Length -Descending | Select-Object -First 1
if (-not $ifs) { $ifs = $cands | Sort-Object Length -Descending | Select-Object -First 1 }
if (-not $ifs) {
    Write-Output "no ff_*.ifs for map '$Map' in $Iips"
    if ($created -and (Test-IsJunction $Link)) { cmd /c rmdir "$Link" | Out-Null }
    exit 3
}
& python -X utf8 $Extract $ifs.FullName $Cache
$ec = $LASTEXITCODE
if ($ec -ne 0 -or -not (Test-Path $dst)) {
    Write-Output "extraction failed for $Map (extractor exit $ec)"
    if ($created -and (Test-IsJunction $Link)) { cmd /c rmdir "$Link" | Out-Null }
    exit 4
}

# Verify the engine will actually see the zone through the junction.  A stale
# or half-created link otherwise surfaces later as an engine exit(-1) with
# "main\<map>.ff err=2" even though the cache file exists.
$viaLink = Join-Path $Link ($Map + '.ff')
if (-not (Test-Path $viaLink)) {
    if (Test-Path $Link) { cmd /c rmdir "$Link" | Out-Null }
    cmd /c mklink /J "$Link" "$Cache" | Out-Null
    $created = $true
    if (-not (Test-Path $viaLink)) {
        Write-Output "junction does not expose $Map.ff ($Link -> $Cache)"
        if ($created -and (Test-IsJunction $Link)) { cmd /c rmdir "$Link" | Out-Null }
        exit 5
    }
}
Write-Output "extracted $($ifs.Name) -> $dst"
