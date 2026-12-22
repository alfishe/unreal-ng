# What the Windows build scripts share (dot-sourced by build.ps1, test.ps1, ccache-master.ps1): where the tools are,
# the gate build's CMake options, the two compilers, the submodules and the machine-wide build / test pools. One place,
# so a task build and the master cache it reads (tools/build/README.md, "Compiler cache") never drift apart: a task
# build hits the master cache only with the same options.
#
# The tool locations are the Windows build host's; another machine sets the variables:
#   UNREAL_CCACHE_PROGRAM  ccache.exe                       (C:\Tools\ccache\ccache.exe)
#   UNREAL_VCVARS          vcvars64.bat of Visual Studio    (VS 2022 Enterprise)
#   UNREAL_QT_MSVC         Qt for MSVC                      (C:\Qt\6.9.3\msvc2022_64)
#   UNREAL_QT_MINGW        Qt for MinGW                     (C:\Qt\6.9.3\mingw_64)
#   UNREAL_MINGW_BIN       MSYS2's mingw64\bin              (C:\msys64\mingw64\bin)
#   UNREAL_MSVC_NINJA      ninja.exe for MSVC builds        (C:\Qt\Tools\Ninja\ninja.exe; not Visual Studio's own:
#                          about 12 ms of its one thread per cache hit, README "Compiler cache")

function Get-UnrealSetting([string]$Name, [string]$Default) {
    $value = [Environment]::GetEnvironmentVariable($Name)
    if ($value) { return $value }
    return $Default
}

$UnrealCcache = Get-UnrealSetting "UNREAL_CCACHE_PROGRAM" "C:\Tools\ccache\ccache.exe"
$UnrealVcVars = Get-UnrealSetting "UNREAL_VCVARS" "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
$UnrealQtMsvc = Get-UnrealSetting "UNREAL_QT_MSVC" "C:\Qt\6.9.3\msvc2022_64"
$UnrealQtMingw = Get-UnrealSetting "UNREAL_QT_MINGW" "C:\Qt\6.9.3\mingw_64"
$UnrealMingwBin = Get-UnrealSetting "UNREAL_MINGW_BIN" "C:\msys64\mingw64\bin"
$UnrealMsvcNinja = Get-UnrealSetting "UNREAL_MSVC_NINJA" "C:\Qt\Tools\Ninja\ninja.exe"

function ConvertTo-CmakePath([string]$Path) { return $Path -replace '\\', '/' }

# The gate build's options (build.sh passes the same debug info; the terminal debuggers keep their SDL3 window here,
# as the master cache was built). -DTESTS=ON: test.ps1 needs core-tests
function Get-UnrealGateArgs {
    return "-G Ninja -DCMAKE_BUILD_TYPE=Release -DBUILD_QT_APPS=ON -DTESTS=ON -DENABLE_PYTHON_AUTOMATION=OFF " +
           "-DTRANTOR_USE_TLS=none -DBUILD_C-ARES=OFF -DUNREAL_DEBUG_INFO=lines " +
           "-DUNREAL_CCACHE_PROGRAM=$(ConvertTo-CmakePath $UnrealCcache)"
}

# A compiler: its PATH entries (the compiler, Qt's DLLs for the tests), Qt's prefix, its own CMake options
function Get-UnrealCompiler([string]$Name) {
    switch ($Name) {
        "msvc" {
            return @{ Name = "msvc"; Path = "$UnrealQtMsvc\bin"; Prefix = $UnrealQtMsvc
                      Extra = "-DCMAKE_MAKE_PROGRAM=$(ConvertTo-CmakePath $UnrealMsvcNinja)" }
        }
        "mingw" {
            return @{ Name = "mingw"; Path = "$UnrealMingwBin;$UnrealQtMingw\bin"; Prefix = $UnrealQtMingw; Extra = "" }
        }
        default { throw "unknown compiler '$Name' (msvc or mingw)" }
    }
}

# The configure options of a compiler: the gate's, Qt's prefix and the compiler's own
function Get-UnrealConfigureArgs($Compiler) {
    return "$(Get-UnrealGateArgs) -DCMAKE_PREFIX_PATH=$(ConvertTo-CmakePath $Compiler.Prefix) $($Compiler.Extra)"
}

# Run a cmd.exe command line with the compiler's environment (MSVC: vcvars64 first; both: their PATH in front) and
# return its exit status. Each line of its output goes to $OnLine, or to the console as it comes. Redirect stderr in the
# command line itself (2>&1): Windows PowerShell turns a native program's stderr into error records
function Invoke-UnrealInCompilerEnv($Compiler, [string]$CommandLine, [scriptblock]$OnLine) {
    $path0 = $env:PATH
    try {
        $env:PATH = "$($Compiler.Path);$path0"
        if ($Compiler.Name -eq "msvc") { $CommandLine = "call `"$UnrealVcVars`" >nul && $CommandLine" }
        if ($OnLine) { cmd /c $CommandLine | ForEach-Object { & $OnLine $_ } }
        else { cmd /c $CommandLine | Out-Host }
        return $LASTEXITCODE
    }
    finally { $env:PATH = $path0 }
}

# The submodules a checkout lacks, from the main checkout's copies when it has them (tools/build/submodules.sh: seconds
# instead of a network clone; the objects are copied). -Force: every submodule, checked out again at the recorded commit
function Update-UnrealSubmodules([string]$Checkout, [switch]$Force) {
    $gitCommon = (git -C $Checkout rev-parse --path-format=absolute --git-common-dir) -replace '/', '\'
    if ($LASTEXITCODE -ne 0) { throw "not in a git checkout: $Checkout" }
    $paths = git -C $Checkout config -f .gitmodules --get-regexp '\.path$' | ForEach-Object { ($_ -split ' ', 2)[1] }
    foreach ($p in $paths) {
        if (-not $Force -and (Test-Path (Join-Path $Checkout "$p\.git"))) { continue }
        $ref = Join-Path $gitCommon "modules\$p"
        # @(...) keeps an array: an if expression unrolls a one-item array to a string, and a splatted string goes
        # in letter by letter (--force became "- - f o r c e")
        $refArgs = @(if (Test-Path (Join-Path $ref "HEAD")) { "--reference", $ref, "--dissociate" })
        if (-not $Force) { Write-Host "submodules: $p$(if ($refArgs) { ' (from the main checkout)' })" }
        $forceArg = @(if ($Force) { "--force" })
        git -C $Checkout -c protocol.file.allow=always submodule update -q --init --recursive @forceArg @refArgs -- $p
        if ($LASTEXITCODE -ne 0) { throw "submodule update failed: $p" }
    }
}

# A machine-wide pool of $Count slots (build: 2, test: 1, as slot.sh on Linux and macOS), across sessions (Global\).
# A slot is a named mutex: a process that dies frees its slot at once (an abandoned mutex), so a killed run never
# parks the machine. Returns the held mutex; Exit-UnrealPool releases it
function Enter-UnrealPool([string]$Pool, [int]$Count) {
    $slots = @(for ($i = 0; $i -lt $Count; $i++) { New-Object System.Threading.Mutex($false, "Global\unreal-ng-$Pool-$i") })
    $index = -1
    for ($i = 0; $i -lt $Count -and $index -lt 0; $i++) {
        try { if ($slots[$i].WaitOne(0)) { $index = $i } }
        catch [System.Threading.AbandonedMutexException] { $index = $i }
    }
    if ($index -lt 0) {
        Write-Host "$Pool pool: all $Count slot(s) busy, queued"
        try { $index = [System.Threading.WaitHandle]::WaitAny($slots) }
        catch [System.Threading.AbandonedMutexException] { $index = $_.Exception.MutexIndex }
    }
    for ($i = 0; $i -lt $Count; $i++) { if ($i -ne $index) { $slots[$i].Dispose() } }
    return $slots[$index]
}

function Exit-UnrealPool([System.Threading.Mutex]$Slot) {
    if ($Slot) {
        $Slot.ReleaseMutex()
        $Slot.Dispose()
    }
}
