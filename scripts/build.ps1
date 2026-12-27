param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [string]$ToolchainRoot = $env:FOO_QUARK_TOOLCHAIN_ROOT,
    [string]$CMakePath,
    [ValidateRange(1, 32)][int]$Parallel = 6,
    [string[]]$Target,
    [switch]$Test,
    [switch]$Fresh,
    [switch]$SmokeOnly,
    [switch]$NoPackage
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$build = Join-Path $root ("build/" + $Configuration.ToLowerInvariant())
$publicTools = Join-Path $PSScriptRoot '../.local/tools'
if ($SmokeOnly -and $Target) { throw 'Specify -SmokeOnly or -Target.' }

& (Join-Path $PSScriptRoot 'setup-dev.ps1')

$savedPath = $env:PATH
$savedInclude = $env:INCLUDE
$savedLib = $env:LIB
try {
    if (!$ToolchainRoot -and !(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        $localToolchain = Join-Path $root '.local/msvc'
        if (Test-Path -LiteralPath (Join-Path $localToolchain 'VC/Tools/MSVC')) {
            $ToolchainRoot = $localToolchain
        } elseif (Test-Path -LiteralPath (Join-Path $publicTools 'msvc/VC/Tools/MSVC')) {
            $ToolchainRoot = Join-Path $publicTools 'msvc'
        }
    }
    $compilerArgs = @()
    if ($ToolchainRoot) {
        $vc = Get-ChildItem -LiteralPath (Join-Path $ToolchainRoot 'VC/Tools/MSVC') -Directory |
            Where-Object { Test-Path -LiteralPath (Join-Path $_.FullName 'bin/Hostx64/x64/cl.exe') } |
            Sort-Object { [version]$_.Name } | Select-Object -Last 1
        $kits = Join-Path $ToolchainRoot 'Windows Kits/10'
        $kit = Get-ChildItem -LiteralPath (Join-Path $kits 'Include') -Directory |
            Where-Object { Test-Path -LiteralPath (Join-Path $kits "bin/$($_.Name)/x64/rc.exe") } |
            Sort-Object { [version]$_.Name } | Select-Object -Last 1
        if (!$vc -or !$kit) { throw 'The portable x64 MSVC compiler or Windows SDK is incomplete.' }
        $vcBin = Join-Path $vc.FullName 'bin/Hostx64/x64'
        $kitBin = Join-Path $kits "bin/$($kit.Name)/x64"
        $env:PATH = "$vcBin;$kitBin;$savedPath"
        $env:INCLUDE = ((Join-Path $vc.FullName 'include'),
            (Join-Path $kit.FullName 'ucrt'), (Join-Path $kit.FullName 'shared'),
            (Join-Path $kit.FullName 'um'), (Join-Path $kit.FullName 'winrt'),
            (Join-Path $kit.FullName 'cppwinrt')) -join ';'
        $env:LIB = ((Join-Path $vc.FullName 'lib/x64'),
            (Join-Path $kits "Lib/$($kit.Name)/ucrt/x64"),
            (Join-Path $kits "Lib/$($kit.Name)/um/x64")) -join ';'
        $compilerArgs += "-DCMAKE_RC_COMPILER=$((Join-Path $kitBin 'rc.exe').Replace('\', '/'))"
        $compilerArgs += "-DCMAKE_MT=$((Join-Path $kitBin 'mt.exe').Replace('\', '/'))"
    }

    if (!$CMakePath) {
        $cmakeCommand = Get-Command cmake.exe -CommandType Application -TotalCount 1 -ErrorAction SilentlyContinue
        if ($cmakeCommand) {
            $CMakePath = $cmakeCommand.Source
        } else {
            $CMakePath = Join-Path $publicTools 'cmake/bin/cmake.exe'
        }
    }
    if (!(Test-Path -LiteralPath $CMakePath) -or !(Get-Command ninja.exe -ErrorAction SilentlyContinue) -or
        !(Get-Command cl.exe -ErrorAction SilentlyContinue)) {
        throw 'Use a VS 2022 x64 Native Tools prompt with CMake 3.24+ and Ninja, or set FOO_QUARK_TOOLCHAIN_ROOT and pass -CMakePath.'
    }

    $targets = @('foo_quark')
    if ($SmokeOnly) { $targets = @('foo_quark_sdk_smoke') }
    if ($Target) { $targets = $Target }
    if ($Test -and !$Target -and !$SmokeOnly) { $targets = @('all') }
    if ($Fresh) { $compilerArgs += '--fresh' }
    & $CMakePath -S $root -B $build -G Ninja "-DCMAKE_BUILD_TYPE=$Configuration" @compilerArgs
    if ($LASTEXITCODE -ne 0) { throw 'CMake configuration failed.' }
    & $CMakePath --build $build --target @targets --parallel $Parallel
    if ($LASTEXITCODE -ne 0) { throw 'Compilation or linking failed.' }
    if ($Test) {
        $ctest = Join-Path (Split-Path -Parent $CMakePath) 'ctest.exe'
        if (!(Test-Path -LiteralPath $ctest)) {
            $ctest = (Get-Command ctest.exe -CommandType Application -TotalCount 1 -ErrorAction Stop).Source
        }
        & $ctest --test-dir $build --output-on-failure --no-tests=error
        if ($LASTEXITCODE -ne 0) { throw 'CTest failed.' }
    }
} finally {
    $env:PATH = $savedPath
    $env:INCLUDE = $savedInclude
    $env:LIB = $savedLib
}

$dll = Join-Path $build 'bin/foo_quark.dll'
if ($SmokeOnly) {
    Write-Output (Join-Path $build 'bin/foo_quark_sdk_smoke.dll')
    return
}
if ($Target) {
    Write-Output $build
    return
}
if ($NoPackage -or $Configuration -ne 'Release') {
    Write-Output $dll
    return
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
$dist = Join-Path $root 'dist'
New-Item -ItemType Directory -Path $dist -Force | Out-Null
$package = Join-Path $dist 'foo_quark-v0.4.6-beta.fb2k-component'
$temporary = Join-Path $dist ('.foo_quark-' + [guid]::NewGuid().ToString('N') + '.tmp')
try {
    $zip = [System.IO.Compression.ZipFile]::Open($temporary, [System.IO.Compression.ZipArchiveMode]::Create)
    try {
        [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $dll, 'x64/foo_quark.dll') | Out-Null
        $licenses = @{
            'licenses/GPL-3.0.txt' = 'LICENSE'
            'licenses/third-party-notices.txt' = 'THIRD_PARTY_NOTICES.md'
            'licenses/COPYRIGHT.txt' = 'COPYRIGHT'
            'licenses/foobar2000-sdk.txt' = 'licenses/foobar2000-sdk.txt'
            'licenses/pfc.txt' = 'licenses/pfc.txt'
            'licenses/nlohmann-json-MIT.txt' = 'licenses/nlohmann-json-MIT.txt'
        }
        foreach ($entry in ($licenses.Keys | Sort-Object)) {
            $source = Join-Path $root $licenses[$entry]
            [System.IO.Compression.ZipFileExtensions]::CreateEntryFromFile($zip, $source, $entry) | Out-Null
        }
    } finally {
        $zip.Dispose()
    }
    Move-Item -LiteralPath $temporary -Destination $package -Force
} finally {
    if (Test-Path -LiteralPath $temporary) { Remove-Item -LiteralPath $temporary }
}

Get-FileHash -LiteralPath $package -Algorithm SHA256
