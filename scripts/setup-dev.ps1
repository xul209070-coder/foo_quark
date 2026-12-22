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

$sdkDir = Join-Path $localDir 'sdk-2026-12-03'
$sdkArchive = Join-Path $localDir 'SDK-2026-12-03.7z'
if (!(Test-Path -LiteralPath (Join-Path $sdkDir 'foobar2000/SDK/foobar2000_SDK.vcxproj'))) {
    Get-Archive 'https://www.foobar2000.org/downloads/SDK-2026-12-03.7z' $sdkArchive `
        '76C028CA824EF3FFD8F1339EA98C9CCEEBFCE7F47AA5416AE0CDEE7277E26150'
    New-Item -ItemType Directory -Path $sdkDir -Force | Out-Null
    & tar.exe -xf $sdkArchive -C $sdkDir
    if ($LASTEXITCODE -ne 0) { throw 'Could not unpack foobar2000 SDK' }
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
