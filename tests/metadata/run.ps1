param(
    [Parameter(Mandatory)][string]$PortableTemplate,
    [Parameter(Mandatory)][string]$ProbeDll,
    [string]$FFmpeg = 'ffmpeg.exe'
)

$ErrorActionPreference = 'Stop'
$template = (Resolve-Path -LiteralPath $PortableTemplate).Path
$probe = Get-Item -LiteralPath $ProbeDll
if ($probe.Name -ne 'foo_quark_cue_probe.dll') { throw 'Expected foo_quark_cue_probe.dll.' }
if (!(Test-Path -LiteralPath (Join-Path $template 'portable_mode_enabled'))) {
    throw 'The template must be a portable foobar2000 installation.'
}
if (Get-Process foobar2000 -ErrorAction SilentlyContinue) {
    throw 'Close foobar2000 before starting this isolated test.'
}

$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$sandbox = Join-Path $root ('build/metadata-test-' + [guid]::NewGuid().ToString('N'))
$profile = Join-Path $sandbox 'profile'
$component = Join-Path $profile 'user-components-x64/foo_quark_cue_probe'
New-Item -ItemType Directory -Path $component -Force | Out-Null
Get-ChildItem -LiteralPath $template -File -Force | Where-Object {
    $_.Name -in 'foobar2000.exe', 'portable_mode_enabled' -or $_.Extension -eq '.dll'
} | Copy-Item -Destination $sandbox
foreach ($part in @('components', 'doc', 'icons', 'runtime', 'themes')) {
    $source = Join-Path $template $part
    if (Test-Path -LiteralPath $source) { Copy-Item -LiteralPath $source -Destination $sandbox -Recurse }
}
Copy-Item -LiteralPath $probe.FullName -Destination $component

$cue = @'
PERFORMER "Cue Fixture Artist"
TITLE "Cue Fixture Album"
FILE "external.flac" WAVE
  TRACK 01 AUDIO
    TITLE "Silent First"
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    TITLE "Tone Second"
    INDEX 01 00:02:00
'@
Set-Content -LiteralPath (Join-Path $profile 'external.cue') -Value $cue -Encoding ascii
$cover = Join-Path $sandbox 'cover.png'
$audio = Join-Path $profile 'external.flac'
$embedded = Join-Path $profile 'embedded.flac'
& $FFmpeg -hide_banner -loglevel error -y -f lavfi -i 'color=c=blue:s=120x120:d=1' -frames:v 1 -threads 1 $cover
if ($LASTEXITCODE -ne 0) { throw 'PNG generation failed.' }
& $FFmpeg -hide_banner -loglevel error -y -f lavfi -i 'aevalsrc=if(gte(t\,2)\,0.2*sin(2*PI*997*t)\,0):s=96000:d=4' -c:a flac -sample_fmt s32 $audio
if ($LASTEXITCODE -ne 0) { throw 'FLAC generation failed.' }
& $FFmpeg -hide_banner -loglevel error -y -i $audio -i $cover -map 0:a -map 1:v -codec copy -disposition:v attached_pic -metadata "CUESHEET=$cue" $embedded
if ($LASTEXITCODE -ne 0) { throw 'FLAC embedding failed.' }

$binary = Join-Path $sandbox 'foobar2000.exe'
$marker = Join-Path $profile 'metadata-result.txt'
if (Get-Process foobar2000 -ErrorAction SilentlyContinue) {
    throw 'Another foobar2000 process started before test launch.'
}
$process = Start-Process -FilePath $binary -WorkingDirectory $sandbox -WindowStyle Hidden -PassThru
try {
    $watch = [Diagnostics.Stopwatch]::StartNew()
    while ($watch.Elapsed.TotalSeconds -lt 25 -and !$process.HasExited) {
        if (Test-Path -LiteralPath $marker) {
            $result = Get-Content -LiteralPath $marker -Raw
            if ($result -match 'relative_path_parse calls=\d+') { break }
        }
        Start-Sleep -Milliseconds 200
    }
    Write-Output "Test directory $sandbox"
    Write-Output $result
    if (!$result -or $result -match 'FAIL' -or $result -notmatch 'PASS native CUE tags/subsongs/offsets embedded.flac' -or
        $result -notmatch 'PASS native front cover PNG' -or $result -notmatch 'PASS native CUE tags/subsongs/offsets external.cue') {
        throw 'Native metadata/CUE probe failed.'
    }
} finally {
    if (!$process.HasExited -and $process.Path -eq $binary) {
        $process.CloseMainWindow() | Out-Null
        if (!$process.WaitForExit(4000)) { Stop-Process -InputObject $process }
    }
}
