# test.sh for Windows: build core-tests (build.ps1, the build pool), then run the tests through the machine-wide test
# pool (one test run at a time).
#
#   powershell -ExecutionPolicy Bypass -File tools\build\test.ps1                                   # all, MSVC
#   powershell -ExecutionPolicy Bypass -File tools\build\test.ps1 -Compiler mingw                   # all, MinGW
#   powershell -ExecutionPolicy Bypass -File tools\build\test.ps1 --gtest_filter=HostTls*          # core-tests only
#
# Without arguments: the test-parallel target (scripts/run-tests-parallel.ps1): core-tests in GoogleTest shards, one
# per logical processor, beside the other test programs (unreal-qt-tests, unreal-asm-tests, ...); a process still
# running after UNREAL_TEST_TIMEOUT seconds (900; 3600 with UNREAL_LONG_TESTS=1) is killed and named. With arguments:
# core-tests.exe with them, one process. Plain core-tests.exe with no filter runs all 12k tests in one process with no
# time limit, about ten times slower than the shards (MinGW: 429-461 s against 42-56 s, tools/build/README.md): use
# this script. The build phase and the test phase take their pools one after the other, never nested. The exit status
# is the tests' (or the build's when it fails).
[CmdletBinding(PositionalBinding = $false)]
param(
    [ValidateSet("msvc", "mingw")]
    [string]$Compiler = "msvc",
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$TestArgs = @()
)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "winbuild.ps1")

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).ProviderPath
$c = Get-UnrealCompiler $Compiler
$BuildDir = if ($env:BUILD_DIR) { $env:BUILD_DIR } else { Join-Path $Root "cmake-build-agent-$Compiler" }

# Without this the test binary can be stale (plain build.ps1 builds `all`, which leaves core-tests out)
& (Join-Path $PSScriptRoot "build.ps1") -Compiler $Compiler core-tests
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }

$slot = Enter-UnrealPool "test" 1
try {
    if ($TestArgs.Count) {
        $path0 = $env:PATH
        try {
            $env:PATH = "$($c.Path);$path0"   # the compiler's runtime DLLs (MinGW)
            & (Join-Path $BuildDir "bin\core-tests.exe") @TestArgs
            exit $LASTEXITCODE
        }
        finally { $env:PATH = $path0 }
    }
    $jobs = [Math]::Max(1, [int]([Environment]::ProcessorCount / 2))
    exit (Invoke-UnrealInCompilerEnv $c "cmake --build `"$BuildDir`" -j $jobs --target test-parallel 2>&1")
}
finally {
    Exit-UnrealPool $slot
}
