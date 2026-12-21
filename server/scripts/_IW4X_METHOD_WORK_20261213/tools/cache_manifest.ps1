# Manifest / integrity / cleanup for the IIPS zone cache (build\iips_cache).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File tools\cache_manifest.ps1
#       -> writes build\iips_cache\MANIFEST.csv (+ summary on stdout)
#   powershell ... tools\cache_manifest.ps1 -Verify
#       -> recompute hashes and report entries whose bytes changed / went missing
#   powershell ... tools\cache_manifest.ps1 -Clean -WhatIf
#       -> list cache entries that no IIPS .ifs can produce (stale), without deleting
#   powershell ... tools\cache_manifest.ps1 -Clean
#       -> delete those stale entries (never touches the retail install)
#
# The cache is derived data: every <map>.ff must be reproducible from exactly one
# .ifs in COD OL\IIPS\IIPSDownload.  This tool records that provenance and can
# prove the cache is still what the extractor would produce (hash match).
param(
    [switch]$Verify,
    [switch]$Clean,
    [switch]$WhatIf,
    [string]$Out = ''
)

$Project = Split-Path -Parent $PSScriptRoot
$GameDir = Join-Path (Split-Path -Parent $Project) 'COD OL'
$Iips = Join-Path $GameDir 'IIPS\IIPSDownload'
$Cache = Join-Path $Project 'build\iips_cache'
if (-not $Out) { $Out = Join-Path $Cache 'MANIFEST.csv' }

if (-not (Test-Path $Cache)) { Write-Output "cache_manifest: no cache at $Cache"; exit 2 }

function Get-Token([string]$name) {
    if ($name -match '^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?(.+?)_V\d+(?:\.\d+)?\.ifs$') {
        return $Matches[1]
    }
    return $null
}

# Same selection rule as setup_iips_cache.ps1 / test_iips_maps.ps1.
function Find-Source([string]$map) {
    $pat = '^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?' + [regex]::Escape($map) + '_V\d'
    $cands = Get-ChildItem $Iips -Filter ("ff_*{0}_V*.ifs" -f $map) -ErrorAction SilentlyContinue |
        Where-Object { $_.Name -notmatch '\.\d+\.ifs$' }
    $ifs = $cands | Where-Object { $_.Name -match $pat } |
        Sort-Object Length -Descending | Select-Object -First 1
    if (-not $ifs) { $ifs = $cands | Sort-Object Length -Descending | Select-Object -First 1 }
    return $ifs
}

$files = Get-ChildItem $Cache -Filter '*.ff' -File | Sort-Object Name

if ($Clean -and -not (Test-Path $Iips)) {
    # Without the source directory every entry looks stale; deleting the whole
    # cache (several GB of derived data) would be the wrong response.
    Write-Output "cache_manifest: IIPS source dir missing ($Iips); refusing to -Clean"
    exit 3
}

if ($Clean) {
    # Name/source only: hashing 3 GB just to find stale entries would be wasteful.
    $stale = @()
    foreach ($f in $files) {
        $map = [System.IO.Path]::GetFileNameWithoutExtension($f.Name)
        if (-not (Find-Source $map)) { $stale += $f }
    }
    if (-not $stale.Count) { Write-Output "cache_manifest: no stale entries"; exit 0 }
    $failed = 0
    foreach ($f in $stale) {
        if ($WhatIf) { Write-Output "would remove $($f.Name) ($($f.Length) B)" }
        else {
            try {
                Remove-Item $f.FullName -Force -ErrorAction Stop
                Write-Output "removed $($f.Name)"
            } catch {
                Write-Output "failed to remove $($f.Name): $($_.Exception.Message)"
                $failed++
            }
        }
    }
    if ($WhatIf) { Write-Output "cache_manifest: $($stale.Count) stale (dry run)" }
    if ($failed) { exit 1 }
    exit 0
}

$rows = @()
$stale = @()
foreach ($f in $files) {
    $map = [System.IO.Path]::GetFileNameWithoutExtension($f.Name)
    $src = Find-Source $map
    $sha = (Get-FileHash $f.FullName -Algorithm SHA256).Hash
    $row = [pscustomobject]@{
        Map      = $map
        Size     = $f.Length
        SHA256   = $sha
        Source   = if ($src) { $src.Name } else { '' }
        SrcSize  = if ($src) { $src.Length } else { 0 }
        Modified = $f.LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss')
    }
    $rows += $row
    if (-not $src) { $stale += $f }
}

if ($Verify) {
    if (-not (Test-Path $Out)) { Write-Output "cache_manifest: no manifest at $Out (run without -Verify first)"; exit 3 }
    $old = Import-Csv $Out
    $oldMap = @{}
    foreach ($r in $old) { $oldMap[$r.Map] = $r }
    $bad = 0
    foreach ($r in $rows) {
        $o = $oldMap[$r.Map]
        if (-not $o) { Write-Output "NEW      $($r.Map)"; $bad++; continue }
        if ($o.SHA256 -ne $r.SHA256) { Write-Output "CHANGED  $($r.Map)"; $bad++ }
    }
    foreach ($k in $oldMap.Keys) {
        if (-not ($rows | Where-Object { $_.Map -eq $k })) { Write-Output "MISSING  $k"; $bad++ }
    }
    Write-Output "cache_manifest: verify $($rows.Count) entries, $bad difference(s)"
    if ($bad) { exit 1 }
    exit 0
}

$rows | Export-Csv $Out -NoTypeInformation -Encoding UTF8
$total = ($rows | Measure-Object Size -Sum).Sum
Write-Output ("cache_manifest: {0} maps, {1:N1} MB, stale={2}, -> {3}" -f `
    $rows.Count, ($total / 1MB), $stale.Count, $Out)
foreach ($f in $stale) { Write-Output "  stale: $($f.Name) (no matching IIPS .ifs)" }
