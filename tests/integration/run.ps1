param([string]$FfmpegPath, [string]$SevenZipPath, [string]$SacdComponent, [string]$AacSource, [string]$CueFixerComponent)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
& (Join-Path $root 'scripts/build.ps1') -Target foo_quark_integration | Out-Host
if (!$FfmpegPath) { $FfmpegPath = (Get-Command ffmpeg.exe -ErrorAction SilentlyContinue).Source }
if (!$FfmpegPath) { throw 'FFmpeg is required to generate the synthetic audio fixture.' }

$session = 'test-host-integration' + [guid]::NewGuid().ToString('N').Substring(0, 8)
$portable = & (Join-Path $root 'scripts/setup-test-host.ps1') -Folder $session -SevenZipPath $SevenZipPath
$player = Join-Path $portable 'foobar2000.exe'
$profile = Join-Path $portable 'profile'
$bootstrap = Start-Process -FilePath $player -ArgumentList '/quiet' -WorkingDirectory $portable -WindowStyle Hidden -PassThru
if (!$bootstrap.WaitForExit(15000)) { Stop-Process -InputObject $bootstrap; throw 'Portable profile setup timed out.' }
if ($bootstrap.ExitCode -ne 0) { throw 'Portable profile setup failed.' }
$component = Join-Path $profile 'user-components-x64/foo_quark'
New-Item -ItemType Directory -Path $component -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $root 'build/release/integration/foo_quark.dll') -Destination $component
New-Item -ItemType File -Path (Join-Path $profile 'fixture-enable') | Out-Null
if ($CueFixerComponent) {
    $module = (Resolve-Path -LiteralPath $CueFixerComponent).Path
    if ((Split-Path -Leaf $module) -ne 'foo_cuefixer.dll') { throw 'Select the installed x64 foo_cuefixer.dll.' }
    $cueFixer = Join-Path $profile 'user-components-x64/foo_cuefixer'
    New-Item -ItemType Directory -Path $cueFixer -Force | Out-Null
    Copy-Item -LiteralPath $module -Destination $cueFixer
}
if ($SacdComponent) {
    $module = (Resolve-Path -LiteralPath $SacdComponent).Path
    if ((Split-Path -Leaf $module) -ne 'foo_input_sacd.dll') { throw 'Select the x64 foo_input_sacd.dll.' }
    $sacd = Join-Path $profile 'user-components-x64/foo_input_sacd'
    New-Item -ItemType Directory -Path $sacd -Force | Out-Null
    Copy-Item -LiteralPath $module -Destination $sacd
}

$fixture = Join-Path $profile 'fixture.flac'
$cover = Join-Path $profile 'cover.png'
& $FfmpegPath -nostdin -loglevel error -y -f lavfi -i 'color=c=teal:s=48x48' -frames:v 1 -threads:v 1 $cover
if ($LASTEXITCODE -ne 0) { throw 'Could not synthesize the cover fixture.' }
$externalArt = Join-Path $profile 'external-art.png'
& $FfmpegPath -nostdin -loglevel error -y -f lavfi -i 'color=c=coral:s=64x64' -frames:v 1 -threads:v 1 $externalArt
if ($LASTEXITCODE -ne 0) { throw 'Could not synthesize the directory cover fixture.' }
$signal = 'aevalsrc=if(lt(t\,2)\,0\,0.2*sin(2*PI*733*t)):s=96000:d=4'
& $FfmpegPath -nostdin -loglevel error -y -f lavfi -i $signal -i $cover -map 0:a -map 1:v `
    -c:v copy -disposition:v attached_pic -sample_fmt s32 -bits_per_raw_sample 24 `
    -metadata title=QuarkIntegrationFixture -metadata album=BackingAlbum -metadata artist=BackingArtist $fixture
if ($LASTEXITCODE -ne 0) { throw 'Could not synthesize the integration FLAC fixture.' }
foreach ($test in @(@('cbr.mp3', '-b:a', '192k'), @('vbr.mp3', '-q:a', '2'))) {
    $audio = Join-Path $profile $test[0]
    & $FfmpegPath -nostdin -loglevel error -y -f lavfi -i 'sine=frequency=733:sample_rate=44100:duration=2.2' `
        -c:a libmp3lame $test[1] $test[2] -write_xing 1 -id3v2_version 3 -metadata title=Fixture -metadata artist=FixtureArtist -metadata album=FixtureAlbum $audio
    if ($LASTEXITCODE -ne 0) { throw "Could not generate $audio." }
}
& $FfmpegPath -nostdin -loglevel error -y -f lavfi -i 'sine=frequency=733:sample_rate=352800:duration=2.2' `
    -c:a pcm_s24le -metadata title=Fixture -metadata artist=FixtureArtist -metadata album=FixtureAlbum (Join-Path $profile 'hires.wav')
if ($LASTEXITCODE -ne 0) { throw 'Could not generate the 352800 Hz PCM fixture.' }
@'
TITLE "Fixture local cue"
PERFORMER "Local artist"
FILE "hires.wav" WAVE
  TRACK 01 AUDIO
    TITLE "Local first"
    INDEX 01 00:00:00
  TRACK 02 AUDIO
    TITLE "Local second"
    INDEX 01 00:01:00
'@ | Set-Content -LiteralPath (Join-Path $profile 'local.cue') -Encoding ascii
$aac = Join-Path $profile 'aac.m4a'
if ($AacSource) {
    Copy-Item -LiteralPath $AacSource -Destination $aac
} else {
    & $FfmpegPath -nostdin -loglevel error -y -f lavfi -i 'sine=frequency=733:sample_rate=44100:duration=2.2' `
        -c:a aac -b:a 128k -movflags +faststart $aac
    if ($LASTEXITCODE -ne 0) { throw 'Could not generate the MP4/AAC fixture.' }
}

$marker = Join-Path $profile 'integration-result.txt'
$expectations = @('PASS cloud listing*', 'PASS restart*', 'PASS foobox projection*', 'PASS foobox restart*')
try { for ($stage = 0; $stage -lt $expectations.Count; $stage++) {
    if ($stage -eq 2) {
        # A marker enables the native projection in the synthetic profile.
        $fixtureScripts = Join-Path $profile 'foobox/script/foo_quark'
        New-Item -ItemType Directory -Path $fixtureScripts -Force | Out-Null
        New-Item -ItemType File -Path (Join-Path $fixtureScripts 'manager.js') | Out-Null
    }
    Set-Content -LiteralPath (Join-Path $profile 'integration-stage.txt') -Encoding ascii -Value $stage
    if (Test-Path -LiteralPath $marker) { Remove-Item -LiteralPath $marker }
    $instance = Start-Process -FilePath $player -ArgumentList '/hide' -WorkingDirectory $portable -WindowStyle Hidden -PassThru
    try {
        $deadline = [DateTime]::UtcNow.AddSeconds(15)
        while (!(Test-Path -LiteralPath $marker) -and !$instance.HasExited -and [DateTime]::UtcNow -lt $deadline) {
            Start-Sleep -Milliseconds 100
        }
        if (!$instance.HasExited) {
            Start-Process -FilePath $player -ArgumentList '/exit' -WorkingDirectory $portable -WindowStyle Hidden | Out-Null
        }
        if (!$instance.WaitForExit(20000)) { throw "Portable player timed out. Directory: $portable" }
        if ($instance.ExitCode -ne 0) { throw "Portable player returned $($instance.ExitCode). Directory: $portable" }
        if (!(Test-Path -LiteralPath $marker)) { throw "Integration DLL did not write its marker. Directory: $portable" }
        $message = Get-Content -LiteralPath $marker -Raw
        if ($message -notlike $expectations[$stage]) { throw "$message Directory: $portable" }
        Write-Output $message.Trim()
    } finally {
        if (!$instance.HasExited) { Stop-Process -InputObject $instance }
    }
} } finally {
    if ($AacSource) { Remove-Item -LiteralPath $aac }
}
