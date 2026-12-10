#requires -Version 5.1
<#
.SYNOPSIS
    Build a portable Windows folder and ZIP for CappedWeather.

.DESCRIPTION
    Runs windeployqt on the built CappedWeather.exe, closes over the non-system
    runtime DLLs (Qt, netCDF, HDF5, codecs), then adds LICENSE, README,
    the GLSL shader sources, and the small runtime data subset. Every required
    item is checked after assembly: a package that is missing the executable,
    Qt6Core.dll, platforms/qwindows.dll, a TLS plugin, shaders, data, or the
    license fails instead of being published.

    Output:
      <OutputDir>/CappedWeather-<version>-Windows-AMD64/       portable folder
      <OutputDir>/CappedWeather-<version>-Windows-AMD64.zip    release asset

.PARAMETER BuildDir
    CMake build directory (default: build).

.PARAMETER Config
    Build configuration to package (default: Release).

.PARAMETER QtRoot
    Qt kit root containing bin/windeployqt.exe
    (default: C:/Qt/6.8.3/msvc2022_64).

.PARAMETER OutputDir
    Directory for the portable folder and ZIP (default: dist).

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File packaging/windows-bundle.ps1 `
        -BuildDir build -QtRoot C:/Qt/6.8.3/msvc2022_64
#>
[CmdletBinding()]
param(
    [string]$BuildDir = "build",
    [ValidateSet("Release", "RelWithDebInfo", "MinSizeRel", "Debug")]
    [string]$Config = "Release",
    [string]$QtRoot = "C:/Qt/6.8.3/msvc2022_64",
    [string]$OutputDir = "dist"
)

$ErrorActionPreference = "Stop"
Set-StrictMode -Version Latest

function Fail([string]$Message) {
    Write-Error "windows-bundle: $Message"
    exit 1
}

function Assert-File([string]$Path, [string]$What) {
    if (-not (Test-Path -LiteralPath $Path -PathType Leaf)) {
        Fail "missing ${What}: $Path"
    }
}

function Assert-Dir([string]$Path, [string]$What) {
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) {
        Fail "missing ${What}: $Path"
    }
}

$repoRoot = Split-Path -Parent $PSScriptRoot
$cmakeLists = Join-Path $repoRoot "CMakeLists.txt"
Assert-File $cmakeLists "CMakeLists.txt"

$versionMatch = Select-String -LiteralPath $cmakeLists `
    -Pattern '^project\(CappedWeather VERSION ([0-9]+\.[0-9]+\.[0-9]+)' |
    Select-Object -First 1
if (-not $versionMatch) {
    Fail "could not read project version from CMakeLists.txt"
}
$version = $versionMatch.Matches[0].Groups[1].Value
$artifactBase = "CappedWeather-$version-Windows-AMD64"

if (-not [System.IO.Path]::IsPathRooted($BuildDir)) {
    $BuildDir = Join-Path $repoRoot $BuildDir
}
if (-not [System.IO.Path]::IsPathRooted($OutputDir)) {
    $OutputDir = Join-Path $repoRoot $OutputDir
}
if (-not (Test-Path -LiteralPath $BuildDir -PathType Container)) {
    Fail "build directory does not exist: $BuildDir"
}

# --- locate the built executable -------------------------------------------
$exeCandidates = @(
    (Join-Path $BuildDir "$Config/CappedWeather.exe"),
    (Join-Path $BuildDir "CappedWeather.exe"),
    (Join-Path $BuildDir "bin/$Config/CappedWeather.exe"),
    (Join-Path $BuildDir "bin/CappedWeather.exe")
)
$exe = $null
foreach ($candidate in $exeCandidates) {
    if (Test-Path -LiteralPath $candidate -PathType Leaf) {
        $exe = (Resolve-Path -LiteralPath $candidate).Path
        break
    }
}
if (-not $exe) {
    $found = @(Get-ChildItem -LiteralPath $BuildDir -Filter CappedWeather.exe -File -Recurse -ErrorAction SilentlyContinue |
        Sort-Object FullName -Descending)
    if ($found.Count -gt 0) {
        $exe = $found[0].FullName
    }
}
if (-not $exe) {
    Fail "CappedWeather.exe was not found under $BuildDir"
}
Write-Host "Executable : $exe"

# --- windeployqt ------------------------------------------------------------
$windeployqt = Join-Path $QtRoot "bin/windeployqt.exe"
if (-not (Test-Path -LiteralPath $windeployqt -PathType Leaf)) {
    $cmd = Get-Command windeployqt.exe -ErrorAction SilentlyContinue
    if ($cmd) {
        $windeployqt = $cmd.Source
    } else {
        Fail "windeployqt.exe not found under $QtRoot/bin and not on PATH"
    }
}
Write-Host "windeployqt: $windeployqt"

# windeployqt only deploys the MSVC runtime when VCINSTALLDIR is visible, which
# a plain PowerShell session does not have. Find the VS install first and set it
# so the compiler-runtime pass works; the redist copy below is the backstop.
$vsInstall = $null
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
    $vsInstall = & $vswhere -latest -products * `
        -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
        -property installationPath
}
if ($vsInstall) {
    $env:VCINSTALLDIR = Join-Path $vsInstall "VC"
    Write-Host "VCINSTALLDIR: $env:VCINSTALLDIR"
}

if (-not (Test-Path -LiteralPath $OutputDir -PathType Container)) {
    New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
}
$stage = Join-Path $OutputDir $artifactBase
$zipPath = Join-Path $OutputDir "$artifactBase.zip"
if (Test-Path -LiteralPath $stage) {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
if (Test-Path -LiteralPath $zipPath) {
    Remove-Item -LiteralPath $zipPath -Force
}
New-Item -ItemType Directory -Path $stage -Force | Out-Null

$stageExe = Join-Path $stage "CappedWeather.exe"
Copy-Item -LiteralPath $exe -Destination $stageExe -Force

& $windeployqt --release --no-translations --compiler-runtime --dir $stage $stageExe
if ($LASTEXITCODE -ne 0) {
    Fail "windeployqt failed with exit code $LASTEXITCODE"
}

# TLS plugins are copied by windeployqt on most kits, but Qt 6.8 moves plugin
# sets around; copy them explicitly if the deploy pass skipped the folder.
$tlsDir = Join-Path $stage "tls"
New-Item -ItemType Directory -Path $tlsDir -Force | Out-Null
$qtTls = Join-Path $QtRoot "plugins/tls"
if (Test-Path -LiteralPath $qtTls -PathType Container) {
    Get-ChildItem -LiteralPath $qtTls -Filter *.dll -File | ForEach-Object {
        # Debug plugin builds carry a trailing "d" before .dll and are dead
        # weight (or worse, confusing to plugin loaders) in a release package.
        if ($Config -ne "Debug" -and $_.Name -match 'd\.dll$') { return }
        $dest = Join-Path $tlsDir $_.Name
        if (-not (Test-Path -LiteralPath $dest)) {
            Copy-Item -LiteralPath $_.FullName -Destination $dest -Force
        }
    }
}

# MSVC runtime backstop: copy the VC redist CRT next to the exe even when
# windeployqt could not see VCINSTALLDIR. The target machine is not assumed to
# have the Visual C++ redistributable installed.
if ($env:VCINSTALLDIR) {
    $redistRoot = Join-Path $env:VCINSTALLDIR "Redist/MSVC"
    if (Test-Path -LiteralPath $redistRoot -PathType Container) {
        $crt = Get-ChildItem -LiteralPath $redistRoot -Directory |
            Sort-Object Name -Descending |
            ForEach-Object { Join-Path $_.FullName "x64" } |
            ForEach-Object { Get-ChildItem -LiteralPath $_ -Directory -Filter "Microsoft.VC*.CRT" -ErrorAction SilentlyContinue } |
            Select-Object -First 1
        if ($crt) {
            Get-ChildItem -LiteralPath $crt.FullName -Filter *.dll -File | ForEach-Object {
                Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $stage $_.Name) -Force
            }
        }
    }
}

# --- close over non-system runtime DLLs ------------------------------------
function Find-Dumpbin {
    $cmd = Get-Command dumpbin.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio/Installer/vswhere.exe"
    if (Test-Path -LiteralPath $vswhere -PathType Leaf) {
        $vsPath = & $vswhere -latest -products * `
            -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 `
            -property installationPath
        if ($vsPath) {
            $tools = Get-ChildItem -LiteralPath (Join-Path $vsPath "VC/Tools/MSVC") -Directory `
                -ErrorAction SilentlyContinue | Sort-Object Name -Descending
            foreach ($tool in $tools) {
                $candidate = Join-Path $tool.FullName "bin/Hostx64/x64/dumpbin.exe"
                if (Test-Path -LiteralPath $candidate -PathType Leaf) {
                    return $candidate
                }
            }
        }
    }
    return $null
}

$dumpbin = Find-Dumpbin
if (-not $dumpbin) {
    Fail "dumpbin.exe not found (install the MSVC x64 toolchain or run from a developer prompt)"
}
Write-Host "dumpbin    : $dumpbin"

$vcpkgRoot = $env:VCPKG_INSTALLATION_ROOT
if (-not $vcpkgRoot) { $vcpkgRoot = "C:/vcpkg" }
$searchDirs = @(
    $stage,
    (Join-Path $QtRoot "bin"),
    (Join-Path $vcpkgRoot "installed/x64-windows/bin"),
    (Join-Path $vcpkgRoot "installed/x64-windows/debug/bin"),
    (Split-Path -Parent $exe)
)
foreach ($entry in ($env:PATH -split ';')) {
    if ($entry -and (Test-Path -LiteralPath $entry -PathType Container)) {
        $searchDirs += $entry
    }
}
$searchDirs = $searchDirs | Select-Object -Unique
$windowsRoot = [System.IO.Path]::GetFullPath((Join-Path $env:WINDIR "")).TrimEnd('\') + '\'

# DLLs owned by Windows itself (or universal CRT/API sets) are never copied;
# the target machine supplies them. Anything else missing from the package and
# from the search path is a hard failure below.
$systemDlls = @(
    "advapi32.dll", "bcrypt.dll", "cabinet.dll", "combase.dll", "comctl32.dll",
    "comdlg32.dll", "crypt32.dll", "d2d1.dll", "d3d11.dll", "d3d12.dll",
    "dwmapi.dll", "dxgi.dll", "gdi32.dll", "gdiplus.dll", "imm32.dll",
    "iphlpapi.dll", "kernel32.dll", "mpr.dll", "msimg32.dll", "msvcrt.dll",
    "netapi32.dll", "normaliz.dll", "ole32.dll", "oleaut32.dll", "opengl32.dll",
    "powrprof.dll", "propsys.dll", "rpcrt4.dll", "secur32.dll", "setupapi.dll",
    "shcore.dll", "shell32.dll", "shlwapi.dll", "user32.dll", "userenv.dll",
    "uxtheme.dll", "version.dll", "winmm.dll", "winspool.drv", "ws2_32.dll",
    "wsock32.dll", "wtsapi32.dll"
)
$systemDllSet = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($name in $systemDlls) { [void]$systemDllSet.Add($name) }

function Get-Dependents([string]$Image) {
    $output = & $dumpbin /nologo /dependents $Image 2>&1
    if ($LASTEXITCODE -ne 0) {
        Fail "dumpbin failed on $Image"
    }
    foreach ($line in $output) {
        if ($line -match '^\s+([A-Za-z0-9_.\-]+\.dll)\s*$') {
            $Matches[1]
        }
    }
}

function Find-Dll([string]$Name) {
    foreach ($dir in $searchDirs) {
        $candidate = Join-Path $dir $Name
        if (Test-Path -LiteralPath $candidate -PathType Leaf) {
            # Never take a runtime from the host Windows directory: those are
            # OS components supplied by the target machine, and copying one
            # drags its own dependency closure in behind it.
            $full = [System.IO.Path]::GetFullPath($candidate)
            if ($full.StartsWith($windowsRoot, [System.StringComparison]::OrdinalIgnoreCase)) {
                continue
            }
            return $candidate
        }
    }
    return $null
}

$stagePrefix = (Resolve-Path -LiteralPath $stage).Path.TrimEnd('\') + '\'
$queue = New-Object 'System.Collections.Generic.Queue[string]'
$seen = New-Object 'System.Collections.Generic.HashSet[string]' ([System.StringComparer]::OrdinalIgnoreCase)
foreach ($image in @(Get-ChildItem -LiteralPath $stage -Filter *.dll -File) + @(Get-ChildItem -LiteralPath $stage -Filter *.exe -File)) {
    if ($seen.Add($image.FullName)) { $queue.Enqueue($image.FullName) }
}

while ($queue.Count -gt 0) {
    $image = $queue.Dequeue()
    foreach ($dep in (Get-Dependents $image)) {
        if ($dep -match '^(api-ms-|ext-ms-)') { continue }
        $staged = Join-Path $stage $dep
        if (Test-Path -LiteralPath $staged -PathType Leaf) {
            if ($seen.Add($staged)) { $queue.Enqueue($staged) }
            continue
        }
        if ($systemDllSet.Contains($dep)) { continue }
        $systemCandidate = Join-Path $env:WINDIR "System32/$dep"
        if (Test-Path -LiteralPath $systemCandidate -PathType Leaf) {
            # Imported from the OS (including delay-load entries): the target
            # Windows install owns it, so it is not a package dependency.
            continue
        }
        $source = Find-Dll $dep
        if (-not $source) {
            Fail "runtime dependency $dep (needed by $(Split-Path -Leaf $image)) was not found in the build tree, $QtRoot/bin, vcpkg, or PATH"
        }
        $dest = Join-Path $stage $dep
        Copy-Item -LiteralPath $source -Destination $dest -Force
        Write-Host "runtime    : $dep <- $source"
        if ($seen.Add($dest)) { $queue.Enqueue($dest) }
    }
}

# --- application payload: license, readme, shaders, data -------------------
$license = Join-Path $repoRoot "LICENSE"
$readme = Join-Path $repoRoot "README.md"
Assert-File $license "LICENSE"
Assert-File $readme "README.md"
Copy-Item -LiteralPath $license -Destination (Join-Path $stage "LICENSE") -Force
Copy-Item -LiteralPath $readme -Destination (Join-Path $stage "README.md") -Force

$shaderSrc = Join-Path $repoRoot "src/app/shaders"
Assert-Dir $shaderSrc "shader source directory"
$shaderDest = Join-Path $stage "shaders"
New-Item -ItemType Directory -Path $shaderDest -Force | Out-Null
Get-ChildItem -LiteralPath $shaderSrc -File |
    Where-Object { $_.Extension -in @(".vert", ".frag", ".comp") } |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination $shaderDest -Force }

$dataDest = Join-Path $stage "data"
New-Item -ItemType Directory -Path (Join-Path $dataDest "verification") -Force | Out-Null
New-Item -ItemType Directory -Path (Join-Path $dataDest "rotation_cases") -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $repoRoot "data/README.md") `
    -Destination (Join-Path $dataDest "README.md") -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "data/verification/cases.json") `
    -Destination (Join-Path $dataDest "verification/cases.json") -Force
Get-ChildItem -LiteralPath (Join-Path $repoRoot "data/verification") -Filter "*-warnings.geojson" -File |
    ForEach-Object { Copy-Item -LiteralPath $_.FullName -Destination (Join-Path $dataDest "verification") -Force }
Copy-Item -LiteralPath (Join-Path $repoRoot "data/rotation_cases/cases.json") `
    -Destination (Join-Path $dataDest "rotation_cases/cases.json") -Force
Copy-Item -LiteralPath (Join-Path $repoRoot "docs/release-notes-v1.0.0.md") `
    -Destination (Join-Path $stage "RELEASE-NOTES.md") -Force

# --- fail-closed package contract -----------------------------------------
Assert-File (Join-Path $stage "CappedWeather.exe") "CappedWeather.exe"
Assert-File (Join-Path $stage "Qt6Core.dll") "Qt6Core.dll"
Assert-File (Join-Path $stage "platforms/qwindows.dll") "Qt platform plugin platforms/qwindows.dll"
$tlsPlugins = @(Get-ChildItem -LiteralPath (Join-Path $stage "tls") -Filter "*.dll" -File -ErrorAction SilentlyContinue)
if ($tlsPlugins.Count -eq 0) {
    Fail "no TLS plugin in tls/ (qschannelbackend.dll, qopensslbackend.dll, or qcertonlybackend.dll)"
}
Assert-File (Join-Path $stage "shaders/volume.vert") "shader source shaders/volume.vert"
Assert-File (Join-Path $stage "shaders/volume.frag") "shader source shaders/volume.frag"
Assert-File (Join-Path $stage "data/verification/cases.json") "data/verification/cases.json"
Assert-File (Join-Path $stage "data/rotation_cases/cases.json") "data/rotation_cases/cases.json"
Assert-File (Join-Path $stage "LICENSE") "LICENSE"
Assert-File (Join-Path $stage "README.md") "README.md"
if (-not (Test-Path -LiteralPath (Join-Path $stage "netcdf.dll") -PathType Leaf)) {
    Fail "netcdf.dll was not bundled; build with netCDF-C enabled and vcpkg installed"
}
if (-not (Test-Path -LiteralPath (Join-Path $stage "hdf5.dll") -PathType Leaf)) {
    Fail "hdf5.dll was not bundled; build with HDF5 enabled and vcpkg installed"
}
if (-not (Test-Path -LiteralPath (Join-Path $stage "msvcp140.dll") -PathType Leaf)) {
    Fail "msvcp140.dll was not bundled; install the MSVC x64 redistributable or run from a VS developer prompt"
}
if (-not (Test-Path -LiteralPath (Join-Path $stage "vcruntime140.dll") -PathType Leaf)) {
    Fail "vcruntime140.dll was not bundled; install the MSVC x64 redistributable or run from a VS developer prompt"
}

# --- zip -------------------------------------------------------------------
$files = @(Get-ChildItem -LiteralPath $stage -File -Recurse)
Compress-Archive -Path $stage -DestinationPath $zipPath -CompressionLevel Optimal
if (-not (Test-Path -LiteralPath $zipPath -PathType Leaf)) {
    Fail "ZIP was not created: $zipPath"
}

$hash = (Get-FileHash -LiteralPath $zipPath -Algorithm SHA256).Hash
Write-Host ""
Write-Host "Portable folder: $stage"
Write-Host "ZIP            : $zipPath"
Write-Host "SHA256         : $hash"
Write-Host ("Contents       : {0} files, {1:N1} MB" -f $files.Count, (($files | Measure-Object Length -Sum).Sum / 1MB))
Write-Host "Required files : CappedWeather.exe, Qt6Core.dll, platforms/qwindows.dll, tls/*.dll, shaders/volume.{vert,frag}, data/verification/cases.json, data/rotation_cases/cases.json, LICENSE"
