# Build codol_dedi.exe and pack the embedded engine image.
param(
    [string]$Configuration = "Release",
    [switch]$NoRun
)
$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$cmake = "E:\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if (-not (Test-Path $cmake)) {
    $cmd = Get-Command cmake -ErrorAction SilentlyContinue
    if (-not $cmd) { throw "cmake not found" }
    $cmake = $cmd.Source
}
$build = Join-Path $root "build"
if (-not (Test-Path (Join-Path $build "CMakeCache.txt"))) {
    & $cmake -S $root -B $build -G "Visual Studio 17 2022" -A Win32
    if ($LASTEXITCODE -ne 0) { exit 1 }
}
& $cmake --build $build --config $Configuration
if ($LASTEXITCODE -ne 0) { exit 1 }

$exe = Join-Path $build "$Configuration\codol_dedi.exe"
if (-not (Test-Path $exe)) { throw "build output missing: $exe" }
$img = Join-Path $root "engine_319_clean.bin"
if (-not (Test-Path $img)) {
    python -X utf8 (Join-Path $root "tools\make_engine_image.py")
    if ($LASTEXITCODE -ne 0) { exit 1 }
}
$hostExe = $exe
$out = Join-Path $build "bin\codol_dedi.exe"
python -X utf8 (Join-Path $root "tools\merge_host.py") --engine $img --host $hostExe --out $out
if ($LASTEXITCODE -ne 0) { exit 1 }

if (-not $NoRun) {
    & $out --selfcheck
    exit $LASTEXITCODE
}
