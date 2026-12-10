#
# run-tests-parallel.ps1 - Execute GTest tests with parallel sharding (Windows)
#
# Uses GTest's built-in sharding mechanism to split tests across multiple
# processes, achieving ~3x speedup on 4-core machines (37s -> 12s).
#
# How it works:
#   - GTEST_TOTAL_SHARDS tells GTest the total number of parallel runners
#   - GTEST_SHARD_INDEX tells each runner which subset of tests to run
#   - GTest automatically distributes tests evenly across shards
#
# Usage:
#   .\scripts\run-tests-parallel.ps1                              # Default binary, auto shards
#   .\scripts\run-tests-parallel.ps1 .\build\bin\core-tests.exe   # Explicit path, auto shards
#   .\scripts\run-tests-parallel.ps1 -Shards 16                   # Explicit shard count
#   .\scripts\run-tests-parallel.ps1 -Binary core-tests.exe -With asm-tests.exe,disk-tests.exe -WithSharded qt-tests.exe
#
# Other test programs run at the same time as the shards (-With: one process each; -WithSharded: each in
# UNREAL_SIDE_SHARDS GoogleTest shards, default 8; comma-separated, as powershell -File passes one string). They ran
# one after the other before the shards: 25-28 s of a ~50 s run on Windows (2026-11-29), more than the shards.
#
# Shards default to auto-detection: the logical processor count reported by
# Windows (NUMBER_OF_PROCESSORS). Overshooting slightly is harmless - the OS
# timeslices the extra shards - so no efficiency-class weighting is applied.
#
# A process still running after UNREAL_TEST_TIMEOUT seconds (default 900; 3600 with UNREAL_LONG_TESTS=1) is killed
# and the run fails naming it "timed out" (the bash runner also prints its threads' stacks; Windows has no stock tool).
#
# Requirements:
#   - Tests must be isolated (no shared global state between tests)
#   - Tests must not write to fixed temp file paths
#

param(
    [string]$Binary = ".\build\bin\core-tests.exe",
    [int]$Shards = 0,
    [string]$With = "",
    [string]$WithSharded = ""
)
$SideOne = @($With -split ',' | Where-Object { $_ })
$SideSharded = @($WithSharded -split ',' | Where-Object { $_ })
$SideShards = [int]$env:UNREAL_SIDE_SHARDS
if ($SideShards -lt 1) { $SideShards = 8 }

# Auto-detect shard count from the logical processor count when not specified
if ($Shards -le 0) {
    $Shards = [int]$env:NUMBER_OF_PROCESSORS
    if ($Shards -lt 1) { $Shards = 1 }
    Write-Host "Auto-detected $Shards shards from logical processor count"
}

# Validate binary exists
if (-not (Test-Path $Binary)) {
    Write-Error "Test binary not found: $Binary"
    Write-Host ""
    Write-Host "Build with:"
    Write-Host "  cmake --build build --target core-tests"
    exit 1
}

# Resolve to a fully-qualified, dot-free path. .NET Process.Start derives the
# child's executable path by string concatenation, so a "./"-containing -Binary
# would leak "." segments into _NSGetExecutablePath/argv[0]-based test path
# helpers on any platform.
[Environment]::CurrentDirectory = (Get-Location).ProviderPath
$Binary = [System.IO.Path]::GetFullPath($Binary)

Write-Host "=========================================="
Write-Host "Running $Shards-way parallel tests"
Write-Host "Binary: $Binary"
Write-Host "=========================================="

# Shards split the tests by the times of the previous run (core/tests/_helpers/testschedule.h): the binary reads
# $env:UNREAL_TEST_TIMES\current and writes $env:UNREAL_TEST_TIMES\next, which becomes current once every shard
# wrote its file. Default: test-times beside the binary (the build folder); UNREAL_TEST_TIMES=off deals by count
$Times = $env:UNREAL_TEST_TIMES
if (-not $Times) { $Times = Join-Path (Split-Path -Parent $Binary) "test-times" }
$TimesNext = Join-Path $Times "next"
$TimesCurrent = Join-Path $Times "current"
if ($Times -ne "off" -and (Test-Path $TimesNext)) { Remove-Item -Recurse -Force $TimesNext }

# Launch all shards in parallel as direct child processes (no Start-Job:
# jobs spawn a whole powershell.exe per shard, buffer output and lose exit codes).
# Each process gets its own GTEST_SHARD_INDEX; console output is inherited and
# live, exactly like the bash variant. No CreateNoWindow: with it a child's output
# never reached a redirected stdout (the cmake --build / CI log stayed empty).
#
# Each process also writes a GoogleTest XML report to test-results beside the binary
# (unless GTEST_OUTPUT is set): the summary below names the failed tests of a failed
# process, which 70 interleaved outputs hide
$Results = Join-Path (Split-Path -Parent $Binary) "test-results"
$WriteXml = -not $env:GTEST_OUTPUT
if ($WriteXml) {
    if (Test-Path $Results) { Remove-Item -Recurse -Force $Results }
    New-Item -ItemType Directory -Force $Results | Out-Null
}
function Set-Report($Psi, [string]$Name) {
    if ($WriteXml) {
        $Psi.EnvironmentVariables['GTEST_OUTPUT'] = "xml:" + (Join-Path $Results (($Name -replace '[^A-Za-z0-9._-]', '_') + ".xml"))
    }
}
$shardInfo = @()
# The other test programs first (their slowest share is longer than a core-tests shard). Only core-tests deals its
# shards by the recorded times: the others must not write shard files there
function Start-Side([string]$Path, [string]$Name, [int]$Total, [int]$Index) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = [System.IO.Path]::GetFullPath($Path)
    $psi.UseShellExecute = $false
    if ($psi.EnvironmentVariables.ContainsKey('UNREAL_TEST_TIMES')) { $psi.EnvironmentVariables.Remove('UNREAL_TEST_TIMES') }
    if ($Total -gt 0) {
        $psi.EnvironmentVariables['GTEST_TOTAL_SHARDS'] = "$Total"
        $psi.EnvironmentVariables['GTEST_SHARD_INDEX'] = "$Index"
    }
    Set-Report $psi $Name
    try {
        $proc = [System.Diagnostics.Process]::Start($psi)
    } catch {
        Write-Error "Failed to launch ${Name}: $($_.Exception.Message)"
        exit 1
    }
    return New-Object PSObject -Property @{ Index = $Name; Proc = $proc }
}
foreach ($side in $SideOne) {
    $shardInfo += Start-Side $side ([System.IO.Path]::GetFileName($side)) 0 0
}
foreach ($side in $SideSharded) {
    for ($i = 0; $i -lt $SideShards; $i++) {
        $shardInfo += Start-Side $side "$([System.IO.Path]::GetFileName($side)) shard $i/$($SideShards-1)" $SideShards $i
    }
}
for ($i = 0; $i -lt $Shards; $i++) {
    Write-Host "Starting shard $i/$($Shards-1)..."
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Binary
    $psi.UseShellExecute = $false
    $psi.EnvironmentVariables['GTEST_TOTAL_SHARDS'] = "$Shards"
    $psi.EnvironmentVariables['GTEST_SHARD_INDEX'] = "$i"
    Set-Report $psi "core-tests shard $i"
    if ($Times -ne "off") {
        $psi.EnvironmentVariables['UNREAL_TEST_TIMES'] = $Times
    } elseif ($psi.EnvironmentVariables.ContainsKey('UNREAL_TEST_TIMES')) {
        $psi.EnvironmentVariables.Remove('UNREAL_TEST_TIMES')
    }

    try {
        $proc = [System.Diagnostics.Process]::Start($psi)
    } catch {
        Write-Error "Failed to launch shard ${i}: $($_.Exception.Message)"
        exit 1
    }
    $shardInfo += New-Object PSObject -Property @{ Index = $i; Proc = $proc }
}

# A hung test held the run until somebody killed it: past UNREAL_TEST_TIMEOUT seconds every process still running is
# killed and the run fails naming it (2026-12-09, a machine parked for good after a lost stop)
$timeout = if ($env:UNREAL_TEST_TIMEOUT) { [int]$env:UNREAL_TEST_TIMEOUT } elseif ($env:UNREAL_LONG_TESTS -eq '1') { 3600 } else { 900 }
$deadline = (Get-Date).AddSeconds($timeout)

# Wait for every shard and track its exit code (nonzero = failed or crashed)
$failedShards = @()
$failedLines = @()
foreach ($shard in $shardInfo) {
    $left = [int][Math]::Max(0, ($deadline - (Get-Date)).TotalMilliseconds)
    if (-not $shard.Proc.WaitForExit($left)) {
        $name = if ($shard.Index -is [int]) { "core-tests shard $($shard.Index)" } else { $shard.Index }
        Write-Host "$name still running after $timeout s: killed"
        # The process and what it started (taskkill /T: Process.Kill(true) needs .NET Core, not Windows PowerShell)
        & taskkill.exe /F /T /PID $shard.Proc.Id | Out-Null
        $shard.Proc.WaitForExit()
        $failedShards += $shard.Index
        $failedLines += "${name}: timed out after $timeout s"
        $shard.Proc.Dispose()
        continue
    }
    $shard.Proc.WaitForExit()  # the output streams too (the timed wait returns at the exit)
    if ($shard.Proc.ExitCode -ne 0) {
        $failedShards += $shard.Index
        $name = if ($shard.Index -is [int]) { "core-tests shard $($shard.Index)" } else { $shard.Index }
        Write-Host "$name FAILED with exit code $($shard.Proc.ExitCode)"
        $failedLines += "$name (exit code $($shard.Proc.ExitCode)):"
        $xmlPath = Join-Path $Results (($name -replace '[^A-Za-z0-9._-]', '_') + ".xml")
        if (-not $WriteXml) {
            $failedLines += "  (no report: GTEST_OUTPUT was set)"
        } elseif (-not (Test-Path $xmlPath)) {
            # GoogleTest writes the report at the end: none means a crash or an exit in the middle of a test
            $failedLines += "  no report: the process crashed or exited before the end"
        } else {
            $failed = @(([xml](Get-Content -Raw $xmlPath)).SelectNodes('//testcase[failure]'))
            if ($failed.Count -eq 0) { $failedLines += "  no failed test in the report (failed outside a test)" }
            foreach ($case in $failed) {
                # The message starts with file:line, then the failed expectation
                $message = (@($case.SelectSingleNode('failure').GetAttribute('message') -split "`n" | Where-Object { $_.Trim() }) | Select-Object -First 5) -join ' | '
                $failedLines += "  $($case.GetAttribute('classname')).$($case.GetAttribute('name')): $message"
            }
        }
    }
    $shard.Proc.Dispose()
}

# A shard that crashed wrote no times: keep the previous ones
if ($Times -ne "off" -and (Test-Path $TimesNext) -and
    @(Get-ChildItem -Path $TimesNext -Filter "shard-*.txt").Count -eq $Shards) {
    if (Test-Path $TimesCurrent) { Remove-Item -Recurse -Force $TimesCurrent }
    Move-Item $TimesNext $TimesCurrent
}

Write-Host "=========================================="
if ($failedShards.Count -gt 0) {
    Write-Host "$($failedShards.Count) FAILED:"
    foreach ($line in $failedLines) { Write-Host $line }
    Write-Host "=========================================="
    exit 1
}
Write-Host "All $Shards shards complete."
Write-Host "=========================================="
exit 0
