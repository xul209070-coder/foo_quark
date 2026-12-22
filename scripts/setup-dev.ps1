$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$localDir = Join-Path $root '.local'
$deps = Join-Path $localDir 'deps'
New-Item -ItemType Directory -Path $deps -Force | Out-Null

function Get-Archive([string]$Uri, [string]$Path, [string]$Sha256) {
    if (!(Test-Path -LiteralPath $Path) -or (Get-FileHash -LiteralPath $Path).Hash -ne $Sha256) {
        $download = "$Path.download"
        & curl.exe --fail --location --silent --show-error --retry 2 --max-time 60 --output $download $Uri
        if ($LASTEXITCODE -ne 0) { throw "Download failed: $Uri" }
        if ((Get-FileHash -LiteralPath $download).Hash -ne $Sha256) { throw "Archive SHA-256 mismatch: $Uri" }
        Move-Item -LiteralPath $download -Destination $Path -Force
    }
}

function Find-SevenZip {
    foreach ($name in @('7z.exe', '7za.exe')) {
        $command = Get-Command $name -CommandType Application -TotalCount 1 -ErrorAction SilentlyContinue
        if ($command) { return $command.Source }
    }
    foreach ($directory in @($env:ProgramFiles, ${env:ProgramFiles(x86)})) {
        if (!$directory) { continue }
        $installed = Join-Path $directory '7-Zip/7z.exe'
        if (Test-Path -LiteralPath $installed -PathType Leaf) { return $installed }
    }
    $portable = Join-Path $localDir '7zip/official/7z.exe'
    if (Test-Path -LiteralPath $portable -PathType Leaf) { return $portable }
}

$sdkDir = Join-Path $localDir 'sdk-2026-12-03'
$sdkArchive = Join-Path $localDir 'SDK-2026-12-03.7z'
$sdkFiles = @('foobar2000/SDK/foobar2000_SDK.vcxproj', 'foobar2000/SDK/foobar2000.h',
    'foobar2000/shared/shared-x64.lib', 'pfc/pfc.vcxproj',
    'foobar2000/foobar2000_component_client/component_client.cpp')
if ($sdkFiles | Where-Object { !(Test-Path -LiteralPath (Join-Path $sdkDir $_) -PathType Leaf) }) {
    Get-Archive 'https://www.foobar2000.org/downloads/SDK-2026-12-03.7z' $sdkArchive `
        '76C028CA824EF3FFD8F1339EA98C9CCEEBFCE7F47AA5416AE0CDEE7277E26150'

    # Extract into a fresh directory so a failed tool cannot leave a usable-looking SDK.
    $staging = Join-Path $localDir ('sdk-extract-' + [guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $staging | Out-Null
    try {
        $sevenZip = Find-SevenZip
        if ($sevenZip) {
            Write-Output "Extracting foobar2000 SDK with 7-Zip"
            & $sevenZip x -y "-o$staging" $sdkArchive | Out-Host
        } else {
            $tar = Get-Command tar.exe -CommandType Application -TotalCount 1 -ErrorAction SilentlyContinue
            if (!$tar) { throw 'Install 7-Zip or add 7z.exe to PATH to extract the foobar2000 SDK.' }
            & $tar.Source -xf $sdkArchive -C $staging | Out-Host
        }
        if ($LASTEXITCODE -ne 0) {
            throw 'Could not unpack the foobar2000 SDK. Install 7-Zip with LZMA support or add its 7z.exe to PATH.'
        }
        foreach ($file in $sdkFiles) {
            if (!(Test-Path -LiteralPath (Join-Path $staging $file) -PathType Leaf)) {
                throw "The extracted foobar2000 SDK is incomplete (missing $file)."
            }
        }
        if (Test-Path -LiteralPath $sdkDir) {
            New-Item -ItemType Directory -Path $sdkDir -Force | Out-Null
            Get-ChildItem -LiteralPath $staging -Force |
                Copy-Item -Destination $sdkDir -Recurse -Force
        } else {
            [IO.Directory]::Move($staging, $sdkDir)
        }
    } finally {
        if (Test-Path -LiteralPath $staging) {
            $resolvedStage = (Resolve-Path -LiteralPath $staging).Path
            $resolvedLocal = (Resolve-Path -LiteralPath $localDir).Path
            if ((Split-Path -Parent $resolvedStage) -eq $resolvedLocal -and
                (Split-Path -Leaf $resolvedStage) -like 'sdk-extract-*') {
                Remove-Item -LiteralPath $resolvedStage -Recurse -Force
            }
        }
    }
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
function Expand-Entries([string]$Archive, [string]$Directory, [string]$Prefix, [string[]]$Files) {
    New-Item -ItemType Directory -Path $Directory -Force | Out-Null
    $zip = [System.IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        foreach ($file in $Files) {
            $entry = $zip.GetEntry("$Prefix$file")
            if (!$entry) { throw "Missing $Prefix$file in $Archive" }
            $destination = Join-Path $Directory $file
            [System.IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $destination, $true)
        }
    } finally {
        $zip.Dispose()
    }
}

$sqliteDir = Join-Path $deps 'sqlite'
if (!(Test-Path -LiteralPath (Join-Path $sqliteDir 'sqlite3.c')) -or
    !(Test-Path -LiteralPath (Join-Path $sqliteDir 'sqlite3.h'))) {
    $sqliteArchive = Join-Path $deps 'sqlite-amalgamation-3550000.zip'
    Get-Archive 'https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip' $sqliteArchive `
        'C3408626159420E3096FF78825648787EB92E3E1250ECBAE1EA096CFEB1FD782'
    Expand-Entries $sqliteArchive $sqliteDir 'sqlite-amalgamation-3550000/' @('sqlite3.c', 'sqlite3.h')
}

$jsonDir = Join-Path $deps 'include/nlohmann'
if (!(Test-Path -LiteralPath (Join-Path $jsonDir 'json.hpp')) -or
    !(Test-Path -LiteralPath (Join-Path $jsonDir 'LICENSE.MIT'))) {
    $jsonArchive = Join-Path $deps 'nlohmann-json-v3.12.0.zip'
    Get-Archive 'https://codeload.github.com/nlohmann/json/zip/refs/tags/v3.12.0' $jsonArchive `
        '34660B5E9A407195D55E8DA705ED26CC6D175CE5A6B1FB957E701FB4D5B04022'
    Expand-Entries $jsonArchive $jsonDir 'json-3.12.0/single_include/nlohmann/' @('json.hpp')
    Expand-Entries $jsonArchive $jsonDir 'json-3.12.0/' @('LICENSE.MIT')
}

Write-Output "foobar2000 SDK and C/C++ dependencies are ready in $localDir"
