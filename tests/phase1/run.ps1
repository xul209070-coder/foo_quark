param([string]$FfmpegPath, [string]$SevenZipPath)

$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$buildScript = Join-Path $root 'scripts/build.ps1'
& $buildScript -SmokeOnly | Out-Host

if (!$FfmpegPath) { $FfmpegPath = (Get-Command ffmpeg.exe -ErrorAction SilentlyContinue).Source }
if (!$FfmpegPath) { throw 'Supply -FfmpegPath to generate the synthetic FLAC fixture.' }

$setupScript = Join-Path $root 'scripts/setup-test-host.ps1'
$testHost = & $setupScript -Folder 'test-host-phase1' -SevenZipPath $SevenZipPath
$exe = Join-Path $testHost 'foobar2000.exe'
if (Get-Process foobar2000 -ErrorAction SilentlyContinue | Where-Object Path -eq $exe) {
    throw 'The isolated SDK smoke host is already running.'
}

$profilePath = Join-Path $testHost 'profile'
$smokeComponent = Join-Path $profilePath 'user-components-x64/foo_quark_sdk_smoke'
New-Item -ItemType Directory -Path $smokeComponent -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $root 'build/release/bin/foo_quark_sdk_smoke.dll') -Destination $smokeComponent -Force

$resultFile = Join-Path $profilePath 'phase1-result.txt'
$runFlag = Join-Path $profilePath 'running'
foreach ($stale in @($resultFile, $runFlag)) {
    if (Test-Path -LiteralPath $stale) { Remove-Item -LiteralPath $stale }
}

$fixture = Join-Path $profilePath 'probe.flac'
$signal = 'aevalsrc=if(lt(t\,2)\,0\,0.2*sin(2*PI*733*t)):s=96000:d=4'
& $FfmpegPath -nostdin -loglevel error -y -f lavfi -i $signal -sample_fmt s32 `
    -bits_per_raw_sample 24 -metadata title=PhaseOneFixture $fixture
if ($LASTEXITCODE -ne 0) { throw 'Could not synthesize the FLAC fixture.' }

$started = Start-Process -FilePath $exe -ArgumentList '/quiet' -WorkingDirectory $testHost -WindowStyle Hidden -PassThru
try {
    if (!$started.WaitForExit(15000)) { throw 'The isolated test host timed out.' }
    if ($started.ExitCode -ne 0) { throw "The isolated host returned exit code $($started.ExitCode)." }
    if (!(Test-Path -LiteralPath $resultFile)) { throw 'The SDK smoke component did not write a result.' }
    $result = Get-Content -LiteralPath $resultFile -Raw
    if ($result -notlike 'PASS*') { throw $result }
    Write-Output $result.Trim()
} finally {
    if (!$started.HasExited) { Stop-Process -InputObject $started }
}
