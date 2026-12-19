# Keep the Windows host's master cache current: ccache-master.sh for Windows, with MSVC and MinGW. The worktree
# <main checkout>\scratch\wt-ccache-master follows github/master and is built with both compilers (all + core-tests,
# the gate's options); its own ccache, <worktree>\scratch\ccache, is the master cache. A task worktree of the same main
# checkout (scratch\wt-<task>) finds it by itself at configure (cmake/Ccache.cmake) and hits it with the same options
# (tools/build/README.md, "Compiler cache"). Run it after a landing, from any checkout of the host; when master has not
# moved since its last build it returns at once.
#
#   powershell -ExecutionPolicy Bypass -File tools\build\ccache-master.ps1            # fetch master, build if it moved
#   powershell -ExecutionPolicy Bypass -File tools\build\ccache-master.ps1 -Status    # where it is, cache size
#
# The worktree belongs to this script, not to a task: it is never removed and holds no edits (a checkout is forced).
# Its cache is 40 GiB, trimmed by ccache itself, least recently used first. One run at a time (a named mutex).
# The main checkout's remote for GitHub is named github, as on the other build hosts.
param(
    [switch]$Status,
    [string]$Ccache = "C:\Tools\ccache\ccache.exe",
    [string]$VcVars = "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
    [string]$QtMsvc = "C:\Qt\6.9.3\msvc2022_64",
    [string]$QtMingw = "C:\Qt\6.9.3\mingw_64",
    [string]$Mingw = "C:\msys64\mingw64\bin",
    # Not Visual Studio's bundled ninja: it costs about 12 ms of its one thread per cache hit (README, "Compiler cache")
    [string]$MsvcNinja = "C:\Qt\Tools\Ninja\ninja.exe"
)
$ErrorActionPreference = "Stop"
# The main checkout of the checkout this script came from (a worktree's common .git is the main checkout's)
$gitCommon = git -C $PSScriptRoot rev-parse --path-format=absolute --git-common-dir
if ($LASTEXITCODE -ne 0) { throw "not in a git checkout: $PSScriptRoot" }
$gitCommon = $gitCommon -replace '/', '\'
$Main = Split-Path -Parent $gitCommon
$Worktree = Join-Path $Main "scratch\wt-ccache-master"
$cache = Join-Path $Worktree "scratch\ccache"
$stamp = Join-Path $Worktree "scratch\ccache-master.built"

if ($Status) {
    if (Test-Path $Worktree) {
        $built = if (Test-Path $stamp) { (Get-Content $stamp).Substring(0, 9) } else { "never" }
        "worktree: $Worktree at $(git -C $Worktree rev-parse --short HEAD), built: $built"
        & $Ccache -d $cache -s | Select-String "Cache size"
    } else { "no master worktree: $Worktree" }
    exit 0
}

$mutex = New-Object System.Threading.Mutex($false, "Global\unreal-ng-ccache-master")
if (-not $mutex.WaitOne(0)) {
    "another ccache-master run is building; waiting"
    [void]$mutex.WaitOne()
}
try {
    git -C $Main fetch -q github master
    if ($LASTEXITCODE -ne 0) { throw "fetch of github master failed in $Main" }
    $target = git -C $Main rev-parse github/master
    if (-not (Test-Path (Join-Path $Worktree ".git"))) {
        git -C $Main worktree add -q --detach $Worktree $target
        if ($LASTEXITCODE -ne 0) { throw "worktree add failed: $Worktree" }
    }
    # The stamp names the CMake version too: after a CMake update the cache of the same SHA misses (ccache-master.sh)
    $built = "$target $(& cmake --version 2>$null | Select-Object -First 1)"
    if ((Test-Path $stamp) -and (Get-Content $stamp) -eq $built) {
        "master cache current at $($target.Substring(0, 9))"
        exit 0
    }
    git -C $Worktree checkout -q --force --detach $target
    if ($LASTEXITCODE -ne 0) { throw "checkout of $target failed in $Worktree" }
    # Submodules from the main checkout's copies where it has them, as tools/build/submodules.sh does (seconds, not a
    # network clone); the objects are copied (--dissociate)
    $paths = git -C $Worktree config -f .gitmodules --get-regexp '\.path$' | ForEach-Object { ($_ -split ' ', 2)[1] }
    foreach ($p in $paths) {
        $ref = Join-Path $gitCommon "modules\$p"
        $refArgs = if (Test-Path (Join-Path $ref "HEAD")) { @("--reference", $ref, "--dissociate") } else { @() }
        git -C $Worktree -c protocol.file.allow=always submodule update -q --init --recursive --force @refArgs -- $p
        if ($LASTEXITCODE -ne 0) { throw "submodule update failed: $p" }
    }
    New-Item -ItemType Directory -Force (Join-Path $Worktree "scratch") | Out-Null

    # The options of a gate build (build.sh passes lines; the Windows gate configures the same by hand)
    $common = "-G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_QT_APPS=ON -DTESTS=ON -DENABLE_PYTHON_AUTOMATION=OFF " +
              "-DTRANTOR_USE_TLS=none -DBUILD_C-ARES=OFF -DUNREAL_DEBUG_INFO=lines -DUNREAL_CCACHE_SIZE=40G " +
              "-DUNREAL_CCACHE_PROGRAM=$($Ccache -replace '\\', '/')"
    $compilers = @(
        @{ Name = "msvc"; Path = "$QtMsvc\bin"; Prefix = $QtMsvc; Extra = "-DCMAKE_MAKE_PROGRAM=$($MsvcNinja -replace '\\', '/')" },
        @{ Name = "mingw"; Path = "$Mingw;$QtMingw\bin"; Prefix = $QtMingw; Extra = "" }
    )
    $path0 = $env:PATH
    $jobs = [Environment]::ProcessorCount
    $start = Get-Date
    foreach ($c in $compilers) {
        $dir = Join-Path $Worktree "b-$($c.Name)"
        $log = Join-Path $Worktree "scratch\ccache-master-$($c.Name).log"
        $env:PATH = "$($c.Path);$path0"
        # A new build folder on every build, as a new worktree has (ccache-master.sh): an old one keeps what CMake found
        # at its first configure (a compiler, an SDK), and after a compiler update the objects ninja does not rebuild
        # are never stored under the new compiler's key
        if (Test-Path $dir) { Remove-Item -Recurse -Force $dir }
        $configure = "cmake -S `"$Worktree`" -B `"$dir`" $common -DCMAKE_PREFIX_PATH=$($c.Prefix -replace '\\', '/') $($c.Extra)"
        $build = "cmake --build `"$dir`" -j $jobs --target all core-tests"
        $cmd = "$configure > `"$log`" 2>&1 && $build >> `"$log`" 2>&1"
        if ($c.Name -eq "msvc") { $cmd = "call `"$VcVars`" >nul && $cmd" }
        cmd /c $cmd
        $rc = $LASTEXITCODE
        $env:PATH = $path0
        if ($rc -ne 0) {
            Get-Content $log -Tail 20
            throw "$($c.Name) build failed (rc $rc), log $log"
        }
    }
    # The builds pass max_size on each compile; the cache's own config says the same for ccache -s (-Status)
    & $Ccache -d $cache -M 40G | Out-Null
    Set-Content -Path $stamp -Value $built
    "master cache at $($target.Substring(0, 9)), built in $([int]((Get-Date) - $start).TotalSeconds) s"
}
finally {
    $mutex.ReleaseMutex()
}
