# build.sh for Windows: configure when needed, build with the gate's options through the machine-wide build pool, list
# the warnings at the end.
#
#   powershell -ExecutionPolicy Bypass -File tools\build\build.ps1                      # everything, MSVC
#   powershell -ExecutionPolicy Bypass -File tools\build\build.ps1 core-tests           # one target
#   powershell -ExecutionPolicy Bypass -File tools\build\build.ps1 -Compiler mingw      # MinGW
#
# The build folder is cmake-build-agent-<compiler> in the checkout (BUILD_DIR overrides it), configured with the options
# of the host's master cache (tools/build/winbuild.ps1): a new worktree compiles only what differs from master. The
# configure runs when the files, the options or CMake changed since the last one, as in build.sh (UNREAL_CONFIGURE=1
# forces it, UNREAL_NO_CONFIGURE=1 skips it); its output goes to <build folder>\configure.log, shown when it fails.
# UNREAL_CMAKE_ARGS adds options (space-separated; a variant gets its own BUILD_DIR). Half the logical processors
# (UNREAL_JOBS), below-normal priority: the host is a workstation too. At most 2 builds at once on the machine, as
# slot.sh does on Linux and macOS; a third queues.
#
# The warnings the build printed are listed at the end, each once, without the host noise in warnings-ignore.txt
# (listwarnings.py's rules). The exit status is ninja's. The CI lint checks (bash) run in build.sh and in CI, not here.
[CmdletBinding(PositionalBinding = $false)]
param(
    [ValidateSet("msvc", "mingw")]
    [string]$Compiler = "msvc",
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$Targets = @()
)
$ErrorActionPreference = "Stop"
. (Join-Path $PSScriptRoot "winbuild.ps1")

$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).ProviderPath
$c = Get-UnrealCompiler $Compiler
$BuildDir = if ($env:BUILD_DIR) { $env:BUILD_DIR } else { Join-Path $Root "cmake-build-agent-$Compiler" }
$jobs = if ($env:UNREAL_JOBS) { [int]$env:UNREAL_JOBS } else { [Math]::Max(1, [int]([Environment]::ProcessorCount / 2)) }
# The compiler and ninja inherit it
(Get-Process -Id $PID).PriorityClass = [System.Diagnostics.ProcessPriorityClass]::BelowNormal

Update-UnrealSubmodules $Root

# Configure when needed: the fingerprint of the options, CMake, the submodules' commits and the names of all tracked and
# new files (build.sh's), next to the hash of the CMake cache it left
$configureArgs = Get-UnrealConfigureArgs $c
if ($env:UNREAL_CMAKE_ARGS) { $configureArgs = "$configureArgs $env:UNREAL_CMAKE_ARGS" }
$stamp = Join-Path $BuildDir "configure.stamp"
$cache = Join-Path $BuildDir "CMakeCache.txt"
function Get-TextHash([string]$Text) {
    $sha = [System.Security.Cryptography.SHA256]::Create()
    return [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($Text))) -replace '-', ''
}
$fingerprint = ""
$files = git -C $Root ls-files -co --exclude-standard 2>$null
if ($LASTEXITCODE -eq 0 -and $files) {
    $sorted = [string[]]$files
    [Array]::Sort($sorted, [StringComparer]::Ordinal)
    $submodules = git -C $Root config -f .gitmodules --get-regexp '\.path$' | ForEach-Object {
        $p = ($_ -split ' ', 2)[1]; "$p $(git -C (Join-Path $Root $p) rev-parse HEAD 2>$null)" }
    $fingerprint = Get-TextHash ((@($configureArgs, (cmake --version | Select-Object -First 1)) + $submodules + $sorted) -join "`n")
}
$configure = $env:UNREAL_CONFIGURE -eq "1" -or -not $fingerprint -or -not (Test-Path (Join-Path $BuildDir "build.ninja")) -or
             -not (Test-Path $stamp) -or -not (Test-Path $cache) -or
             (Get-Content $stamp) -ne "$fingerprint $((Get-FileHash $cache).Hash)"
if ($env:UNREAL_NO_CONFIGURE -eq "1") { $configure = $false }

$slot = Enter-UnrealPool "build" 2
try {
    if ($configure) {
        New-Item -ItemType Directory -Force $BuildDir | Out-Null
        if (Test-Path $stamp) { Remove-Item $stamp }
        $log = Join-Path $BuildDir "configure.log"
        $rc = Invoke-UnrealInCompilerEnv $c "cmake -S `"$Root`" -B `"$BuildDir`" $configureArgs > `"$log`" 2>&1"
        if ($rc -ne 0) {
            Get-Content $log
            Write-Host "build.ps1: configure failed (rc $rc), log $log"
            exit $rc
        }
        if ($fingerprint) { Set-Content -Path $stamp -Value "$fingerprint $((Get-FileHash $cache).Hash)" }
    }

    # The build's output as it comes; the warnings, each once, at the end (listwarnings.py's patterns)
    $warningRe = [regex]'(?<![\w-])warning(?:: | [A-Z]+\d+: ?)'
    $ignore = @(Get-Content (Join-Path $PSScriptRoot "warnings-ignore.txt") |
                Where-Object { $_.Trim() -and -not $_.Trim().StartsWith('#') } | ForEach-Object { [regex]$_.Trim() })
    $warnings = New-Object System.Collections.Generic.List[string]
    $seen = New-Object System.Collections.Generic.HashSet[string]
    $onLine = {
        param($line)
        Write-Host $line
        if ($line -match '^ninja: ' -or -not $warningRe.IsMatch($line)) { return }
        foreach ($p in $ignore) { if ($p.IsMatch($line)) { return } }
        if ($seen.Add($line)) { $warnings.Add($line) }
    }
    $targetArgs = ($Targets | ForEach-Object { "`"$_`"" }) -join ' '
    $rc = Invoke-UnrealInCompilerEnv $c "cmake --build `"$BuildDir`" -j $jobs $(if ($targetArgs) { "--target $targetArgs" }) 2>&1" $onLine
    if ($warnings.Count) {
        Write-Host "== $($warnings.Count) warning$(if ($warnings.Count -ne 1) { 's' }) (fix before the commit; host noise goes to tools/build/warnings-ignore.txt):"
        $warnings | ForEach-Object { Write-Host $_ }
    }
    exit $rc
}
finally {
    Exit-UnrealPool $slot
}
