param(
    [string]$Step = ""
)

$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $Root "build"

if (-not (Test-Path -LiteralPath $BuildDir)) {
    New-Item -ItemType Directory -Path $BuildDir | Out-Null
}

$CoreSrc = @(
    (Join-Path $Root "src/mb_pool.c"),
    (Join-Path $Root "src/mb_desc.c"),
    (Join-Path $Root "src/mb_buf.c"),
    (Join-Path $Root "src/mb_chain.c"),
    (Join-Path $Root "src/mb_share.c"),
    (Join-Path $Root "src/mb_access.c"),
    (Join-Path $Root "src/mb_ext.c"),
    (Join-Path $Root "src/mb_diag.c")
)
$IncFlag = @(
    "-I$(Join-Path $Root 'ports/host')",
    "-I$(Join-Path $Root 'include')"
)

function Invoke-BuildAndRun([string]$Name, [string]$TestFile, [string]$Arg = "") {
    $OutExe = Join-Path $BuildDir "$Name.exe"
    Write-Host "[BUILD] Compiling $Name..."
    & gcc -std=c99 -Wall -Wextra -g @IncFlag @CoreSrc (Join-Path $Root $TestFile) -o $OutExe
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[BUILD] $Name failed with exit code $LASTEXITCODE" -ForegroundColor Red
        exit $LASTEXITCODE
    }
    Write-Host "[RUN] Executing $Name.exe $Arg"
    if ($Arg -ne "") {
        & $OutExe $Arg | Out-Host
    } else {
        & $OutExe | Out-Host
    }
    return $LASTEXITCODE
}

if ($Step -in @("1", "2", "3")) {
    $rc = Invoke-BuildAndRun "test_m1" "tests/test_m1.c" $Step
    exit $rc
} elseif ($Step -in @("chain", "4")) {
    $rc = Invoke-BuildAndRun "test_m2_chain" "tests/test_m2_chain.c"
    exit $rc
} elseif ($Step -in @("share", "5")) {
    $rc = Invoke-BuildAndRun "test_m2_share" "tests/test_m2_share.c"
    exit $rc
} elseif ($Step -in @("access", "6")) {
    $rc = Invoke-BuildAndRun "test_m2_access" "tests/test_m2_access.c"
    exit $rc
} elseif ($Step -in @("diff", "7")) {
    $Trace = Join-Path $BuildDir "diff_trace.json"
    $rc = Invoke-BuildAndRun "test_m2_diff" "tests/test_m2_diff.c" $Trace
    exit $rc
} elseif ($Step -in @("ext", "8")) {
    $OutExe = Join-Path $BuildDir "test_m3_ext.exe"
    Write-Host "[BUILD] Compiling test_m3_ext (with MB_HOST_SIM_ISR)..."
    & gcc -std=c99 -Wall -Wextra -g -DMB_HOST_SIM_ISR @IncFlag @CoreSrc (Join-Path $Root "tests/test_m3_ext.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_m3_ext.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -in @("mt", "9")) {
    $OutExe = Join-Path $BuildDir "test_m3_mt.exe"
    Write-Host "[BUILD] Compiling test_m3_mt (with MB_HOST_PTHREAD + MB_HOST_SIM_ISR)..."
    & gcc -std=c99 -Wall -Wextra -g -pthread -DMB_HOST_PTHREAD -DMB_HOST_SIM_ISR @IncFlag @CoreSrc (Join-Path $Root "tests/test_m3_mt.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_m3_mt.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -in @("diag", "10")) {
    $OutExe = Join-Path $BuildDir "test_m3_diag.exe"
    Write-Host "[BUILD] Compiling test_m3_diag (with MB_HOST_SIM_ISR)..."
    & gcc -std=c99 -Wall -Wextra -g -DMB_HOST_SIM_ISR @IncFlag @CoreSrc (Join-Path $Root "tests/test_m3_diag.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_m3_diag.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -in @("e2e", "11")) {
    $OutExe = Join-Path $BuildDir "test_m3_e2e.exe"
    Write-Host "[BUILD] Compiling test_m3_e2e (with MB_HOST_SIM_ISR)..."
    & gcc -std=c99 -Wall -Wextra -g -DMB_HOST_SIM_ISR @IncFlag @CoreSrc (Join-Path $Root "tests/test_m3_e2e.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_m3_e2e.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -eq "easy") {
    $OutExe = Join-Path $BuildDir "test_easy.exe"
    Write-Host "[BUILD] Compiling test_easy (with src/mb_easy.c)..."
    & gcc -std=c99 -Wall -Wextra -g @IncFlag @CoreSrc (Join-Path $Root "src/mb_easy.c") (Join-Path $Root "tests/test_easy.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_easy.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -eq "dma") {
    $OutExe = Join-Path $BuildDir "test_dma_align.exe"
    Write-Host "[BUILD] Compiling test_dma_align (with MB_DMA_CACHE_LINE=32 + minibuf.h)..."
    & gcc -std=c99 -Wall -Wextra -g -DMB_DMA_CACHE_LINE=32 @IncFlag @CoreSrc (Join-Path $Root "src/mb_easy.c") (Join-Path $Root "tests/test_dma_align.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing test_dma_align.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} elseif ($Step -eq "all") {
    $allSteps = @("", "ext", "mt", "diag", "e2e", "easy", "dma")
    foreach ($s in $allSteps) {
        if ($s -eq "") { & $MyInvocation.MyCommand.Path } else { & $MyInvocation.MyCommand.Path $s }
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    $EasySrc = @($CoreSrc + (Join-Path $Root "src/mb_easy.c"))
    foreach ($ex in @("baremetal", "dma_rx")) {
        $OutExe = Join-Path $BuildDir "example_$ex.exe"
        Write-Host "[BUILD] Compiling example_$ex..."
        & gcc -std=c99 -Wall -Wextra -g @IncFlag @EasySrc (Join-Path $Root "examples/$ex.c") -o $OutExe
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
        Write-Host "[RUN] Executing example_$ex.exe"
        & $OutExe | Out-Host
        if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    }
    $OutExe = Join-Path $BuildDir "example_rtos_queue.exe"
    Write-Host "[BUILD] Compiling example_rtos_queue (with MB_HOST_PTHREAD)..."
    & gcc -std=c99 -Wall -Wextra -g -DMB_HOST_PTHREAD -pthread @IncFlag @EasySrc (Join-Path $Root "examples/rtos_queue.c") -o $OutExe
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    Write-Host "[RUN] Executing example_rtos_queue.exe"
    & $OutExe | Out-Host
    exit $LASTEXITCODE
} else {
    $rc1 = Invoke-BuildAndRun "test_m1" "tests/test_m1.c"
    $rc2 = Invoke-BuildAndRun "test_m2_chain" "tests/test_m2_chain.c"
    $rc3 = Invoke-BuildAndRun "test_m2_share" "tests/test_m2_share.c"
    $rc4 = Invoke-BuildAndRun "test_m2_access" "tests/test_m2_access.c"
    $rc5 = Invoke-BuildAndRun "test_m2_diff" "tests/test_m2_diff.c"
    if ($rc1 -ne 0) { exit $rc1 }
    if ($rc2 -ne 0) { exit $rc2 }
    if ($rc3 -ne 0) { exit $rc3 }
    if ($rc4 -ne 0) { exit $rc4 }
    exit $rc5
}
