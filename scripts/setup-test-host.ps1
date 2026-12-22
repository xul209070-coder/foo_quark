param(
    [string]$SevenZipPath,
    [ValidatePattern('^test-host(-[a-zA-Z0-9]+)?$')][string]$Folder = 'test-host'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$localDir = Join-Path $root '.local'
New-Item -ItemType Directory -Path $localDir -Force | Out-Null
$testHost = Join-Path $localDir $Folder
$marker = Join-Path $testHost 'portable_mode_enabled'
$exe = Join-Path $testHost 'foobar2000.exe'

if ((Test-Path -LiteralPath $testHost) -and (Get-Item -LiteralPath $testHost).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
    throw "Test host directory is a junction or symbolic link: $testHost"
}
if ((Test-Path -LiteralPath $marker) -and (Test-Path -LiteralPath $exe)) {
    if ((Get-Item -LiteralPath $exe).VersionInfo.ProductVersion -ne '2.25.8.0') {
        throw "Unexpected foobar2000 version in $testHost"
    }
    Write-Output $testHost
    return
}

if (!$SevenZipPath) {
    $bundledExtractor = Join-Path $localDir '7zip/official/7z.exe'
    if (Test-Path -LiteralPath $bundledExtractor) {
        $SevenZipPath = $bundledExtractor
    } else {
        $SevenZipPath = (Get-Command 7z.exe -ErrorAction SilentlyContinue).Source
    }
}
if (!$SevenZipPath) { throw 'Supply -SevenZipPath to 7-Zip 26.06 x64 or newer.' }

$source = 'https://www.foobar2000.org/downloads/foobar2000-x64_v2.25.8.exe'
$installer = Join-Path $localDir 'foobar2000-x64_v2.25.8.exe'
$sha256 = 'E7BA9B6C7D6B080551D239F4A428154F3F2C107FA8576B2AB48DC4B258ED1F9B'
if (!(Test-Path -LiteralPath $installer) -or (Get-FileHash -LiteralPath $installer).Hash -ne $sha256) {
    $download = "$installer.download"
    & curl.exe --fail --location --silent --show-error --retry 2 --max-time 60 --output $download $source
    if ($LASTEXITCODE -ne 0) { throw "Download failed: $source" }
    if ((Get-FileHash -LiteralPath $download).Hash -ne $sha256) { throw 'Host installer SHA-256 mismatch.' }
    Move-Item -LiteralPath $download -Destination $installer -Force
}

New-Item -ItemType Directory -Path $testHost -Force | Out-Null
& $SevenZipPath x -tNsis -y "-o$testHost" $installer '-x!$PLUGINSDIR' | Out-Host
if ($LASTEXITCODE -gt 1 -or !(Test-Path -LiteralPath $exe) -or
    (Get-Item -LiteralPath $exe).VersionInfo.ProductVersion -ne '2.25.8.0') {
    throw 'Could not extract foobar2000 2.25.8 x64 from its installer.'
}
New-Item -ItemType File -Path $marker -Force | Out-Null
Write-Output $testHost
