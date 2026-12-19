param(
    [string]$Step = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $Root "build"

if (-not (Test-Path -LiteralPath $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir | Out-Null
}

$OutExe = Join-Path $BuildDir "test_m1.exe"

Write-Host "[BUILD] Compiling MiniBuf Milestone 1..."
& gcc -std=c99 -Wall -Wextra -g `
    "-I$(Join-Path $Root 'include')" `
    (Join-Path $Root "src/mb_pool.c") `
    (Join-Path $Root "src/mb_desc.c") `
    (Join-Path $Root "src/mb_buf.c") `
    (Join-Path $Root "tests/test_m1.c") `
    -o $OutExe

if ($LASTEXITCODE -ne 0) {
    Write-Host "[BUILD] Failed with exit code $LASTEXITCODE" -ForegroundColor Red
    exit $LASTEXITCODE
}

Write-Host "[RUN] Executing test_m1.exe $Step"
if ($Step -ne "") {
    & $OutExe $Step
} else {
    & $OutExe
}
exit $LASTEXITCODE
