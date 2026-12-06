param([switch]$SkipBuild, [string]$Toolchain = 'C:\msys64\ucrt64')
$ErrorActionPreference = 'Stop'
$client = Split-Path $PSScriptRoot -Parent
if (!$SkipBuild) { & (Join-Path $client 'build.ps1') -Toolchain $Toolchain }
# Intentionally no MSYS2 in PATH: exercise the packaged DLL closure.
$oldPath = $env:PATH
try {
    $env:PATH = "$env:WINDIR\System32;$env:WINDIR"
    & (Join-Path $Toolchain 'bin\ctest.exe') --test-dir (Join-Path $client 'build') --output-on-failure
    if ($LASTEXITCODE) { throw 'Client tests failed' }
    & (Join-Path $client 'build\phonectl-client.exe') --help
    if ($LASTEXITCODE) { throw '--help failed' }
} finally { $env:PATH = $oldPath }
