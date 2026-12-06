param([string]$Toolchain = 'C:\msys64\ucrt64', [switch]$Sequential = ($env:CODEX_SANDBOX_NETWORK_DISABLED -eq '1'))
$ErrorActionPreference = 'Stop'
$oldPath = $env:PATH
$oldPkgConfig = $env:PKG_CONFIG_PATH
try {
    $bin = Join-Path $Toolchain 'bin'
    $env:PATH = "$bin;$oldPath"
    $env:PKG_CONFIG_PATH = Join-Path $Toolchain 'lib\pkgconfig'
    $build = Join-Path $PSScriptRoot 'build'
    $configure = @('-S', $PSScriptRoot, '-B', $build, '-G', 'Ninja', "-DCMAKE_CXX_COMPILER=$bin/g++.exe", "-DCMAKE_MAKE_PROGRAM=$bin/ninja.exe", '-DCMAKE_BUILD_TYPE=RelWithDebInfo', '-DBUILD_TESTING=ON')
    if ($Sequential) {
        # Restricted Windows sandboxes may block Ninja's subprocess named pipes.
        # Still use CMake's Ninja graph, but execute its topologically ordered
        # commands directly. Actual compilation/linking below verifies the compiler.
        $configure += @('-DCMAKE_CXX_COMPILER_WORKS=TRUE', '-DCMAKE_CXX_ABI_COMPILED=TRUE', '-DCMAKE_SIZEOF_VOID_P=8', "-DCMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES=$($Toolchain.Replace('\','/'))/include")
    }
    & "$bin\cmake.exe" @configure
    if ($LASTEXITCODE) { throw 'CMake configure failed' }
    if ($Sequential) {
        $compilation = & "$bin\ninja.exe" -C $build -t compdb
        if ($LASTEXITCODE) { throw 'Cannot read Ninja compilation graph' }
        foreach ($entry in ($compilation | ConvertFrom-Json)) {
            if ($entry.output) {
                $parent = Split-Path (Join-Path $build $entry.output) -Parent
                [IO.Directory]::CreateDirectory($parent) | Out-Null
            }
        }
        $commands = & "$bin\ninja.exe" -C $build -t commands all
        if ($LASTEXITCODE) { throw 'Cannot read Ninja command graph' }
        Push-Location $build
        try {
            foreach ($command in $commands) {
                & $env:ComSpec /d /s /c $command
                if ($LASTEXITCODE) { throw "Build command failed: $command" }
            }
        } finally { Pop-Location }
    } else {
        & "$bin\cmake.exe" --build $build --parallel 4
        if ($LASTEXITCODE) { throw 'Build failed' }
    }
    # Resolve the complete import closure, including transitive FFmpeg/SDL/GCC DLLs.
    # Only copy imports present in ucrt64/bin; Windows system DLLs stay in System32.
    $seen = @{}
    $copied = 0
    $pending = [System.Collections.Generic.Queue[string]]::new()
    foreach ($name in @('phonectl-client.exe', 'client-tests.exe', 'loopback-smoke.exe')) {
        $pending.Enqueue((Join-Path $build $name))
    }
    while ($pending.Count) {
        $file = $pending.Dequeue()
        $imports = & "$bin\objdump.exe" -p $file
        if ($LASTEXITCODE) { throw "objdump failed: $file" }
        foreach ($line in $imports) {
            if ($line -match 'DLL Name:\s*(\S+)') {
                $dll = $Matches[1]
                if ($seen.ContainsKey($dll.ToLowerInvariant())) { continue }
                $seen[$dll.ToLowerInvariant()] = $true
                $source = Join-Path $bin $dll
                if (Test-Path -LiteralPath $source) {
                    $destination = Join-Path $build $dll
                    # Skip identical DLLs: a running client keeps them locked, and copying over them would fail the build.
                    $current = Get-Item -LiteralPath $destination -ErrorAction SilentlyContinue
                    $origin = Get-Item -LiteralPath $source
                    if ($null -eq $current -or $current.Length -ne $origin.Length -or $current.LastWriteTimeUtc -ne $origin.LastWriteTimeUtc) {
                        Copy-Item -LiteralPath $source -Destination $destination
                    }
                    ++$copied
                    $pending.Enqueue($destination)
                } elseif (!(Test-Path -LiteralPath (Join-Path $env:WINDIR "System32\$dll")) -and $dll -notmatch '^(api-ms-|ext-ms-)') {
                    throw "Unresolved runtime DLL: $dll (imported by $file)"
                }
            }
        }
    }
    Write-Host "Built $build\phonectl-client.exe; copied $copied runtime DLLs ($($seen.Count) imports resolved)."
} finally {
    $env:PATH = $oldPath
    $env:PKG_CONFIG_PATH = $oldPkgConfig
}
