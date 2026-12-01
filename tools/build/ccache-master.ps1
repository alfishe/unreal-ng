# Keep the Windows host's master cache current: the counterpart of ccache-master.sh for a host with clones instead of
# a main checkout. The clone C:\Projects\GitHub\unreal-ng-ccache-master follows github/master and is built with MSVC
# and with MinGW (all + core-tests, the gate's options); its own ccache, <clone>\scratch\ccache, is the master cache the
# task clones read: configure them with -DUNREAL_CCACHE_MASTER_DIR=C:/Projects/GitHub/unreal-ng-ccache-master/scratch/ccache
# and the same options (tools/build/README.md, "Compiler cache"). Run it after a landing, from any clone of the host;
# when master has not moved since its last build it returns at once.
#
#   powershell -ExecutionPolicy Bypass -File tools\build\ccache-master.ps1            # fetch master, build if it moved
#   powershell -ExecutionPolicy Bypass -File tools\build\ccache-master.ps1 -Status    # where it is, cache size
#
# The clone belongs to this script, not to a task: it is never removed and holds no edits (a checkout is forced).
# Its cache is 40 GiB, trimmed by ccache itself, least recently used first. One run at a time (a named mutex).
param(
    [switch]$Status,
    [string]$Clone = "C:\Projects\GitHub\unreal-ng-ccache-master",
    [string]$Ccache = "C:\Tools\ccache\ccache.exe",
    [string]$VcVars = "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat",
    [string]$QtMsvc = "C:\Qt\6.9.3\msvc2022_64",
    [string]$QtMingw = "C:\Qt\6.9.3\mingw_64",
    [string]$Mingw = "C:\msys64\mingw64\bin",
    # Not Visual Studio's bundled ninja: it costs about 12 ms of its one thread per cache hit (README, "Compiler cache")
    [string]$MsvcNinja = "C:\Qt\Tools\Ninja\ninja.exe"
)
$ErrorActionPreference = "Stop"
$cache = Join-Path $Clone "scratch\ccache"
$stamp = Join-Path $Clone "scratch\ccache-master.built"

if ($Status) {
    if (Test-Path $Clone) {
        $built = if (Test-Path $stamp) { (Get-Content $stamp).Substring(0, 9) } else { "never" }
        "clone: $Clone at $(git -C $Clone rev-parse --short HEAD), built: $built"
        & $Ccache -d $cache -s | Select-String "Cache size"
    } else { "no master clone: $Clone" }
    exit 0
}

$mutex = New-Object System.Threading.Mutex($false, "Global\unreal-ng-ccache-master")
if (-not $mutex.WaitOne(0)) {
    "another ccache-master run is building; waiting"
    [void]$mutex.WaitOne()
}
try {
    if (-not (Test-Path $Clone)) {
        # The repository this script came from
        $url = git -C $PSScriptRoot remote get-url origin
        git clone -q $url $Clone
        if ($LASTEXITCODE -ne 0) { throw "clone failed" }
    }
    git -C $Clone fetch -q origin master
    $target = git -C $Clone rev-parse FETCH_HEAD
    # The stamp names the CMake version too: after a CMake update the cache of the same SHA misses (ccache-master.sh)
    $built = "$target $(& cmake --version 2>$null | Select-Object -First 1)"
    if ((Test-Path $stamp) -and (Get-Content $stamp) -eq $built) {
        "master cache current at $($target.Substring(0, 9))"
        exit 0
    }
    git -C $Clone checkout -q --force --detach $target
    git -C $Clone submodule update -q --init --recursive --force
    New-Item -ItemType Directory -Force (Join-Path $Clone "scratch") | Out-Null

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
        $dir = Join-Path $Clone "b-$($c.Name)"
        $log = Join-Path $Clone "scratch\ccache-master-$($c.Name).log"
        $env:PATH = "$($c.Path);$path0"
        $configure = "cmake -S `"$Clone`" -B `"$dir`" $common -DCMAKE_PREFIX_PATH=$($c.Prefix -replace '\\', '/') $($c.Extra)"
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
