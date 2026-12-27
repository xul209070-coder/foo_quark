#Requires -Version 7.0
param(
    [Parameter(Mandatory)][Alias('ProfilePath')][string]$Profile,
    [ValidateSet('Install', 'Rollback')][string]$Action = 'Install',
    [string]$Dll,
    [string]$Backup
)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$profilePath = (Resolve-Path -LiteralPath $Profile).Path.TrimEnd('\')
$primary = $profilePath -eq (Join-Path $env:APPDATA 'foobar2000-v2')
$playerRoot = Split-Path -Parent $profilePath
if ($primary) {
    $installation = Get-ItemProperty -LiteralPath 'HKCU:\Software\foobar2000' -ErrorAction SilentlyContinue
    $playerRoot = if ($installation.InstallDir) { $installation.InstallDir } else { Join-Path $env:ProgramFiles 'foobar2000' }
} elseif ((Split-Path -Leaf $profilePath) -ne 'profile' -or
    !(Test-Path -LiteralPath (Join-Path $playerRoot 'portable_mode_enabled') -PathType Leaf)) {
    throw 'Select the main foobar2000-v2 profile or a portable foobar2000 profile.'
}
$player = Join-Path $playerRoot 'foobar2000.exe'
if (!(Test-Path -LiteralPath $player -PathType Leaf) -or
    !(Test-Path -LiteralPath (Join-Path $profilePath 'configuration/foo_uie_jsplitter.dll.cfg') -PathType Leaf)) {
    throw 'The target must be an existing foobox profile with JSplitter configured.'
}

function Assert-Closed {
    $open = Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object { !$_.Path -or $_.Path -eq $player }
    if ($open) { throw 'Close the selected foobar2000 instance before applying this change.' }
}

function Assert-PlainPath([string]$Path) {
    $item = $Path
    while ($item) {
        if (Test-Path -LiteralPath $item) {
            if ((Get-Item -LiteralPath $item -Force).Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) {
                throw "Unexpected symbolic link or junction: $item"
            }
        }
        $item = Split-Path -Parent $item
    }
}

function Get-Sha([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return '' }
    return (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
}

function Get-LibraryVersion([string]$Path) {
    if (!(Test-Path -LiteralPath $Path -PathType Leaf)) { return 0 }
    Assert-PlainPath $Path
    foreach ($suffix in @('-wal', '-shm', '-journal')) {
        if (Test-Path -LiteralPath ($Path + $suffix)) {
            throw 'SQLite recovery sidecars are present. Close the target player normally before updating.'
        }
    }
    $stream = [IO.File]::OpenRead($Path)
    try {
        $header = [byte[]]::new(100)
        if ($stream.Read($header, 0, $header.Length) -ne $header.Length -or
            [Text.Encoding]::ASCII.GetString($header, 0, 15) -cne 'SQLite format 3' -or
            [BitConverter]::ToString($header, 68, 4) -cne '46-51-52-4B') {
            throw 'The target foo_quark library header is invalid.'
        }
        return [Convert]::ToUInt32([BitConverter]::ToString($header, 60, 4).Replace('-', ''), 16)
    } finally { $stream.Dispose() }
}

function Copy-Atomic([string]$Source, [string]$Destination) {
    $directory = Split-Path -Parent $Destination
    New-Item -ItemType Directory -Path $directory -Force | Out-Null
    $temp = Join-Path $directory ('.foo-quark-' + [guid]::NewGuid().ToString('N') + '.tmp')
    try {
        # A regular stream copy inherits protection from the destination directory.
        $inputStream = [IO.File]::OpenRead($Source)
        try {
            $outputStream = [IO.File]::Create($temp)
            try { $inputStream.CopyTo($outputStream) } finally { $outputStream.Dispose() }
        } finally { $inputStream.Dispose() }
        [IO.File]::Move($temp, $Destination, $true)
    } finally {
        if (Test-Path -LiteralPath $temp) { Remove-Item -LiteralPath $temp }
    }
}

function Get-ProfileHashes([string]$Path) {
    Get-ChildItem -LiteralPath $Path -Recurse -File -Force | ForEach-Object {
        if ($_.Attributes.HasFlag([IO.FileAttributes]::ReparsePoint)) { throw "Unexpected linked profile file: $($_.FullName)" }
        [pscustomobject]@{ Relative = $_.FullName.Substring($Path.Length + 1); SHA256 = Get-Sha $_.FullName }
    } | Sort-Object Relative
}

function Confirm-Backup([string]$Staged) {
    $parent = Join-Path $env:LOCALAPPDATA 'foo_quark-backups'
    if ($Staged) {
        $saved = (Resolve-Path -LiteralPath $Staged).Path.TrimEnd('\')
        if (!$saved.StartsWith($parent + '\', [StringComparison]::OrdinalIgnoreCase)) {
            throw 'The pre-update full backup must be located in the private foo_quark-backups directory.'
        }
        if (Test-Path -LiteralPath (Join-Path $saved 'foobar2000-v2') -PathType Container) {
            $saved = Join-Path $saved 'foobar2000-v2'
        }
    } else {
        $label = (Get-Date -Format 'yyyyMMdd-HHmmss') + '-foobox-' + [guid]::NewGuid().ToString('N').Substring(0, 8)
        $saved = Join-Path $parent "$label/foobar2000-v2"
        New-Item -ItemType Directory -Path $saved -Force | Out-Null
        & robocopy.exe $profilePath $saved /E /COPY:DAT /DCOPY:DAT /XJ /R:1 /W:1 /NFL /NDL /NJH /NJS /NP | Out-Host
        if ($LASTEXITCODE -ge 8) { throw 'Could not back up the primary foobar2000 profile.' }
    }
    Assert-PlainPath $saved
    $hashes = @(Get-ProfileHashes $saved)
    if (Compare-Object @(Get-ProfileHashes $profilePath) $hashes -Property Relative,SHA256) {
        throw 'The full backup does not match the closed profile. Make a fresh backup.'
    }
    $hashes | Export-Csv -LiteralPath (Join-Path (Split-Path -Parent $saved) 'sha256.csv') -NoTypeInformation
    return $saved
}

$relative = [ordered]@{
    'foo_quark.dll' = 'user-components-x64/foo_quark/foo_quark.dll'
    'workspace.js' = 'foobox/script/foo_quark/workspace.js'
    'manager.js' = 'foobox/script/foo_quark/manager.js'
    'manager-search.js' = 'foobox/script/foo_quark/manager-search.js'
    'WSHplaylist.js' = 'foobox/script/foo_quark/WSHplaylist.js'
    'playlist.js' = 'foobox/script/foo_quark/playlist.js'
    'browser-dock.js' = 'foobox/script/foo_quark/browser-dock.js'
    'cache-progress.js' = 'foobox/script/foo_quark/cache-progress.js'
    'jsspm.js' = 'foobox/script/js_panels/jsspm.js'
    'jsplaylist.js' = 'foobox/script/js_panels/jsplaylist.js'
    'infoArt.js' = 'foobox/script/js_panels/infoArt.js'
    'splitterh.js' = 'foobox/script/js_common/splitterh.js'
    'splitterv.js' = 'foobox/script/js_common/splitterv.js'
    'splitterve.js' = 'foobox/script/js_common/splitterve.js'
    'splitterESLProp.js' = 'foobox/script/js_common/splitterESLProp.js'
    'bottombar.js' = 'foobox/script/js_panels/bottombar.js'
}
$metadata = Join-Path $profilePath 'foo_quark'
$installed = Join-Path $metadata 'foobox-install.json'
$pending = Join-Path $metadata 'foobox-pending.json'
$sourcePins = [ordered]@{
    'jsspm.js' = 'CD8D1FD07A5BD1415A861FEDE35FE49923A653B5FDDA830CDAA398B236D52C3F'
    'jsplaylist.js' = 'D7B127BF2555B27F4FD3EA309CE2FE4449F2ACB2E43440F7071C63C4A62E886C'
    'infoArt.js' = '587A3478B4CFAB7450091256C6CD1418F92CC91702BE8017CE87B5042A6B582D'
    'search.js' = '5411515E93336CB6F10F53AA2EF10354C7F4EDE93B890415A485FA92070DD304'
    'WSHplaylist.js' = '59D4069901890CE5CBC275D33E14A4E00A289455CAD46FF0538B337CA7B57E09'
    'splitterh.js' = 'B3B3B8E265215939377F8E402785EF211C96613F568A738B877DEBB589CC3A9C'
    'splitterv.js' = '6F0403F0D85E30F54F0FE157A9337B632F6C7B8A8805339ED5A5ED1C2C0B81EC'
    'splitterve.js' = '59A640B6E79F2EBFB7EDFD17183CD62E8F8391E82C747028E74CC976857DDE50'
    'splitterESLProp.js' = '627DD5D5D73D230C6B682638C68041127A95C0C336C62BE27F9019E4D4DAD15F'
    'bottombar.js' = 'BCD2A2C23F52619E2B5F2B6109E9F2E96F1D5F72F123A3DE5507BD16A93493B5'
}
$inputs = [ordered]@{
    'jsspm.js' = $relative['jsspm.js']
    'jsplaylist.js' = $relative['jsplaylist.js']
    'infoArt.js' = $relative['infoArt.js']
    'search.js' = 'foobox/script/js_panels/search.js'
    'WSHplaylist.js' = 'foobox/script/js_panels/jsplaylist/WSHplaylist.js'
    'splitterh.js' = $relative['splitterh.js']
    'splitterv.js' = $relative['splitterv.js']
    'splitterve.js' = $relative['splitterve.js']
    'splitterESLProp.js' = $relative['splitterESLProp.js']
    'bottombar.js' = $relative['bottombar.js']
}

function Resolve-RestorePoint([string]$Id) {
    if ($Id -notmatch '^[a-f0-9]{32}$') { throw 'Invalid foobox restore point identifier.' }
    $path = Join-Path $metadata "foobox-restore/$Id"
    Assert-PlainPath $path
    return $path
}

function Restore-Files($Journal) {
    $original = Resolve-RestorePoint $Journal.id
    foreach ($name in $relative.Keys) {
        $target = Join-Path $profilePath $relative[$name]
        $old = [string]$Journal.before.$name
        $new = [string]$Journal.after.$name
        if ((Get-Sha (Join-Path $original $name)) -ne $old -or (Get-Sha $target) -notin @($old, $new)) {
            throw "Restore point or target changed: $name. Backups: $original"
        }
    }
    foreach ($name in $relative.Keys) {
        $target = Join-Path $profilePath $relative[$name]
        if ($Journal.before.$name) {
            Copy-Atomic (Join-Path $original $name) $target
        } elseif (Test-Path -LiteralPath $target -PathType Leaf) {
            Remove-Item -LiteralPath $target
        }
    }
}

Assert-Closed
foreach ($file in ($relative.Values + $inputs.Values)) { Assert-PlainPath (Join-Path $profilePath $file) }
Assert-PlainPath $installed
Assert-PlainPath $pending

# The lock is dedicated to this profile and is automatically released on process exit.
$lockDirectory = Join-Path $env:LOCALAPPDATA 'foo_quark-backups/locks'
New-Item -ItemType Directory -Path $lockDirectory -Force | Out-Null
$hasher = [Security.Cryptography.SHA256]::Create()
try {
    $bytes = [Text.Encoding]::UTF8.GetBytes($profilePath.ToUpperInvariant())
    $profileKey = [BitConverter]::ToString($hasher.ComputeHash($bytes)).Replace('-', '')
} finally {
    $hasher.Dispose()
}
$lock = [IO.File]::Open((Join-Path $lockDirectory "$profileKey.lock"), 'OpenOrCreate', 'ReadWrite', 'None')
try {
    if (Test-Path -LiteralPath $pending -PathType Leaf) {
        $interrupted = Get-Content -LiteralPath $pending -Raw | ConvertFrom-Json
        if ($interrupted.version -ne 1) { throw 'Unrecognized interrupted foobox update record.' }
        $finalHash = Get-Sha $installed
        if ($interrupted.manifest_after -ne $finalHash -or $interrupted.manifest_before -eq $finalHash) {
            Restore-Files $interrupted
        }
        Remove-Item -LiteralPath $pending
    }

    $manifest = $null
    $previousFiles = @{}
    if (Test-Path -LiteralPath $installed -PathType Leaf) {
        $manifest = Get-Content -LiteralPath $installed -Raw | ConvertFrom-Json
        if ($manifest.version -ne 1) { throw 'Unrecognized installed foobox version record.' }
        $baseline = Resolve-RestorePoint $manifest.original
        $manifest.files.psobject.Properties | ForEach-Object { $previousFiles[$_.Name] = [string]$_.Value }
        foreach ($name in $relative.Keys) {
            if (!$previousFiles.ContainsKey($name)) {
                $expected = if ($sourcePins.Contains($name)) { $sourcePins[$name] } else { '' }
                if ((Get-Sha (Join-Path $profilePath $relative[$name])) -ne $expected) {
                    throw "New adapter target differs from the original: $name"
                }
                continue
            }
            if ((Get-Sha (Join-Path $profilePath $relative[$name])) -ne $manifest.files.$name -or
                (Get-Sha (Join-Path $baseline $name)) -ne [string]$manifest.baseline.$name) {
                throw "Foobox adapter file changed outside the installer: $name. Backups: $baseline"
            }
        }
    }

    if ($Action -eq 'Rollback' -and !$manifest) { throw 'No installed foobox adapter record exists.' }
    if ($Action -eq 'Install' -and !$manifest) {
        foreach ($name in $relative.Keys | Where-Object { $_ -ne 'foo_quark.dll' -and !$inputs.Contains($_) }) {
            if (Test-Path -LiteralPath (Join-Path $profilePath $relative[$name])) { throw "Foobox bridge path already exists: $name" }
        }
    }

    $backupPath = $null
    if ($primary -or $Backup) { $backupPath = Confirm-Backup $Backup }
    $transaction = [guid]::NewGuid().ToString('N')
    $current = Resolve-RestorePoint $transaction
    New-Item -ItemType Directory -Path $current -Force | Out-Null
    $before = [ordered]@{}
    foreach ($name in $relative.Keys) {
        $target = Join-Path $profilePath $relative[$name]
        $before[$name] = Get-Sha $target
        if ($before[$name]) {
            $saved = Join-Path $current $name
            Copy-Atomic $target $saved
            if ((Get-Sha $saved) -ne $before[$name]) { throw "Could not verify original $name." }
        }
    }

    $prepared = $baseline
    $preparedManifest = Join-Path $current 'installed.json'
    $after = [ordered]@{}
    if ($Action -eq 'Install') {
        $node = (Get-Command node.exe -ErrorAction SilentlyContinue).Source
        if (!$node) { throw 'Node.js is required to generate the foobox adapter.' }
        if (!$Dll) { $Dll = Join-Path $root 'build/release/bin/foo_quark.dll' }
        $Dll = (Resolve-Path -LiteralPath $Dll).Path
        if ((Split-Path -Leaf $Dll) -ne 'foo_quark.dll') { throw 'The DLL filename must be foo_quark.dll.' }
        $dllFile = [IO.File]::OpenRead($Dll)
        try {
            $pe = [IO.BinaryReader]::new($dllFile)
            $dllFile.Position = 0x3c
            $dllFile.Position = $pe.ReadInt32()
            if ($pe.ReadUInt32() -ne 0x4550 -or $pe.ReadUInt16() -ne 0x8664) { throw 'The selected DLL must be built for x64.' }
        } finally { $dllFile.Dispose() }
        $libraryVersion = Get-LibraryVersion (Join-Path $metadata 'library.sqlite3')
        $dllSchema = if ([Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes($Dll)).Contains(
            "foo_quark_library_schema_v5`0")) { 5 } else { 4 }
        if ($libraryVersion -gt $dllSchema) {
            throw "Selected DLL cannot open the v$libraryVersion library. Restore the matching snapshot before downgrading."
        }

        $files = [ordered]@{}
        foreach ($name in $inputs.Keys) {
            $files[$name] = Join-Path $profilePath $inputs[$name]
            if ($previousFiles.ContainsKey($name) -and $inputs[$name] -eq $relative[$name]) {
                $files[$name] = Join-Path $baseline $name
            }
            if ((Get-Sha $files[$name]) -ne $sourcePins[$name]) { throw "Unsupported foobox script version: $name" }
        }

        $module = Join-Path $root 'foobox'
        $prepared = Join-Path $current 'prepared'
        New-Item -ItemType Directory -Path $prepared -Force | Out-Null
        & $node (Join-Path $module 'patch-manager.cjs') $files['jsspm.js'] (Join-Path $prepared 'jsspm.js') `
            $files['search.js'] (Join-Path $prepared 'manager-search.js') | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Could not generate the foobox playlist manager.' }
        & $node (Join-Path $module 'patch-playlist.cjs') $files['jsplaylist.js'] $files['WSHplaylist.js'] `
            (Join-Path $prepared 'jsplaylist.js') (Join-Path $prepared 'WSHplaylist.js')
        if ($LASTEXITCODE -ne 0) { throw 'Could not generate the foobox center playlist panel.' }
        & $node (Join-Path $module 'patch-info.cjs') $files['infoArt.js'] (Join-Path $prepared 'infoArt.js')
        if ($LASTEXITCODE -ne 0) { throw 'Could not generate the foobox album art panel.' }
        & $node (Join-Path $module 'patch-browser-cache.cjs') $files['splitterh.js'] $files['bottombar.js'] `
            (Join-Path $prepared 'splitterh.js') (Join-Path $prepared 'bottombar.js')
        if ($LASTEXITCODE -ne 0) { throw 'Could not generate the foobox browser and cache panels.' }
        foreach ($name in @('splitterv.js', 'splitterve.js')) {
            & $node (Join-Path $module 'patch-browser-cache.cjs') --vertical $files[$name] (Join-Path $prepared $name)
            if ($LASTEXITCODE -ne 0) { throw "Could not normalize vertical foobox splitter: $name" }
        }
        & $node (Join-Path $module 'patch-browser-cache.cjs') --lyrics $files['splitterESLProp.js'] (Join-Path $prepared 'splitterESLProp.js')
        if ($LASTEXITCODE -ne 0) { throw 'Could not normalize the lyrics and properties splitter.' }
        foreach ($name in @('workspace.js', 'manager.js', 'playlist.js', 'browser-dock.js', 'cache-progress.js')) {
            Copy-Atomic (Join-Path $module $name) (Join-Path $prepared $name)
        }
        foreach ($script in (Get-ChildItem -LiteralPath $prepared -Filter '*.js' -File)) {
            # This JSplitter release interprets scripts without a BOM in the local code page.
            $utf8Bom = [Text.UTF8Encoding]::new($true)
            [IO.File]::WriteAllText($script.FullName, [IO.File]::ReadAllText($script.FullName), $utf8Bom)
            & $node --check $script.FullName
            if ($LASTEXITCODE -ne 0) { throw "Invalid generated script: $($script.Name)" }
        }
        Copy-Atomic $Dll (Join-Path $prepared 'foo_quark.dll')
    }

    foreach ($name in $relative.Keys) {
        $after[$name] = if ($Action -eq 'Rollback' -and !$previousFiles.ContainsKey($name)) {
            $before[$name]
        } else { Get-Sha (Join-Path $prepared $name) }
    }
    if ($Action -eq 'Rollback') { $after['foo_quark.dll'] = $before['foo_quark.dll'] }
    if ($Action -eq 'Install') {
        $original = if ($manifest) { $manifest.original } else { $transaction }
        $originalHashes = if ($manifest) { $manifest.baseline } else { $before }
        if ($manifest -and $previousFiles.Count -lt $relative.Count) {
            $original = [guid]::NewGuid().ToString('N')
            $originalDir = Resolve-RestorePoint $original
            $originalHashes = [ordered]@{}
            foreach ($name in $relative.Keys) {
                $sourceDir = if ($previousFiles.ContainsKey($name)) { $baseline } else { $current }
                $source = Join-Path $sourceDir $name
                $originalHashes[$name] = Get-Sha $source
                if ($originalHashes[$name]) { Copy-Atomic $source (Join-Path $originalDir $name) }
            }
        }
        @{ version = 1; original = $original; baseline = $originalHashes; files = $after } |
            ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $preparedManifest -Encoding utf8
    }
    $journal = [pscustomobject]@{
        version = 1; id = $transaction; before = $before; after = $after
        manifest_before = Get-Sha $installed; manifest_after = Get-Sha $preparedManifest
    }
    $preparedJournal = Join-Path $current 'pending.json'
    $journal | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath $preparedJournal -Encoding utf8
    Assert-Closed
    Copy-Atomic $preparedJournal $pending
    try {
        foreach ($name in $relative.Keys) {
            $target = Join-Path $profilePath $relative[$name]
            if ((Get-Sha $target) -ne $before[$name]) { throw "Target changed while staging: $name" }
            if ($after[$name] -eq $before[$name]) { continue }
            if ($after[$name]) {
                Copy-Atomic (Join-Path $prepared $name) $target
            } elseif ($before[$name]) {
                Remove-Item -LiteralPath $target
            }
            if ((Get-Sha $target) -ne $after[$name]) { throw "Updated file did not verify: $name" }
        }
        if ($Action -eq 'Install') { Copy-Atomic $preparedManifest $installed }
        else { Remove-Item -LiteralPath $installed }
    } catch {
        $failure = $_
        Restore-Files $journal
        Remove-Item -LiteralPath $pending
        throw $failure
    }
    Remove-Item -LiteralPath $pending
    Write-Output "foobox $Action completed for $profilePath"
    if ($backupPath) { Write-Output "Full backup at $backupPath" }
} finally {
    $lock.Dispose()
}
