<#
.SYNOPSIS
    Build 3D-Viewer on Windows (Debug and Release by default).

.PARAMETER Config
    Which configuration(s) to build: All (default), Debug, or Release.

.PARAMETER Check
    Run `3D-Viewer --check models` after building each configuration.

.PARAMETER Clean
    Rebuild targets from scratch (--clean-first), keeping the cached OCCT build.

.PARAMETER Reconfigure
    Force re-running the CMake configure step even if CMakeCache.txt exists.

.PARAMETER StaticRuntime
    Link statically against the MSVC runtime (-DSTATIC_RUNTIME=ON).
#>

[CmdletBinding()]
param(
    [ValidateSet('All', 'Debug', 'Release')]
    [string]$Config = 'All',
    [switch]$Check,
    [switch]$Clean,
    [switch]$Reconfigure,
    [switch]$StaticRuntime
)

$ErrorActionPreference = 'Stop'

$RootDir = $PSScriptRoot

function Import-VsDevEnv {
    if (Get-Command cl.exe -ErrorAction SilentlyContinue) {
        return
    }

    $vcvars = $null
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $installPath = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($installPath) {
            $candidate = Join-Path $installPath 'VC\Auxiliary\Build\vcvarsall.bat'
            if (Test-Path $candidate) {
                $vcvars = $candidate
            }
        }
    }

    if (-not $vcvars) {
        foreach ($year in @('2022', '2026', '2019')) {
            foreach ($edition in @('Community', 'Professional', 'Enterprise', 'BuildTools')) {
                $candidate = "C:\Program Files\Microsoft Visual Studio\$year\$edition\VC\Auxiliary\Build\vcvarsall.bat"
                if (Test-Path $candidate) {
                    $vcvars = $candidate
                    break
                }
            }
            if ($vcvars) { break }
        }
    }

    if (-not $vcvars) {
        throw 'Could not find Visual Studio C++ toolchain (vcvarsall.bat). Run from a 64-bit Developer Command Prompt or install Visual Studio C++ tools.'
    }

    Write-Host "Initializing Visual Studio x64 environment from $vcvars" -ForegroundColor Cyan
    $envLines = cmd /c "`"$vcvars`" x64 >nul && set"
    if ($LASTEXITCODE -ne 0) {
        throw "vcvarsall.bat failed with exit code $LASTEXITCODE"
    }
    foreach ($line in $envLines) {
        $eq = $line.IndexOf('=')
        if ($eq -gt 0) {
            $name = $line.Substring(0, $eq)
            $value = $line.Substring($eq + 1)
            [System.Environment]::SetEnvironmentVariable($name, $value, 'Process')
        }
    }
}

function Build-Config {
    param([string]$BuildType)

    $lower = $BuildType.ToLowerInvariant()
    $buildDir = Join-Path $RootDir "build-$lower"
    $cacheFile = Join-Path $buildDir 'CMakeCache.txt'

    Write-Host ""
    Write-Host "=== Building $BuildType ($buildDir) ===" -ForegroundColor Green

    $needsConfigure = $Reconfigure -or $StaticRuntime -or (-not (Test-Path $cacheFile))
    if ($needsConfigure) {
        $cmakeArgs = @(
            '-G', 'Ninja',
            '-S', $RootDir,
            '-B', $buildDir,
            "-DCMAKE_BUILD_TYPE=$BuildType"
        )
        if ($StaticRuntime) {
            $cmakeArgs += '-DSTATIC_RUNTIME=ON'
        }
        & cmake @cmakeArgs
        if ($LASTEXITCODE -ne 0) {
            throw "CMake configure failed for $BuildType (exit code $LASTEXITCODE)"
        }
    }

    $buildArgs = @('--build', $buildDir)
    if ($Clean) {
        $buildArgs += '--clean-first'
    }
    & cmake @buildArgs
    if ($LASTEXITCODE -ne 0) {
        throw "Build failed for $BuildType (exit code $LASTEXITCODE)"
    }

    $exe = Join-Path $buildDir 'src\3D-Viewer.exe'
    Write-Host "Built: $exe" -ForegroundColor Cyan

    if ($Check) {
        Write-Host "Running model checks ($BuildType)..." -ForegroundColor Yellow
        Push-Location $RootDir
        try {
            # Piping ensures PowerShell waits for GUI-subsystem (Release) executables and captures output
            & $exe --check models | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw "Model check failed for $BuildType (exit code $LASTEXITCODE)"
            }
        } finally {
            Pop-Location
        }
    }
}

Import-VsDevEnv

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    throw 'cmake not found in PATH.'
}
if (-not (Get-Command ninja -ErrorAction SilentlyContinue)) {
    throw 'ninja not found in PATH.'
}

$configs = switch ($Config) {
    'All'     { @('Debug', 'Release') }
    'Debug'   { @('Debug') }
    'Release' { @('Release') }
}

foreach ($cfg in $configs) {
    Build-Config -BuildType $cfg
}

Write-Host ""
Write-Host "Done." -ForegroundColor Green
