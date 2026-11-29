[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Tester,
    [string] $WorkDirectory = (Join-Path ([IO.Path]::GetTempPath()) ('radiomic-test-' + [Guid]::NewGuid().ToString('N')))
)

$ErrorActionPreference = 'Stop'
$testerPath = (Resolve-Path -LiteralPath $Tester).Path
$testPath = [IO.Path]::GetFullPath($WorkDirectory)
New-Item -ItemType Directory -Path $testPath | Out-Null
$inputPath = Join-Path $testPath 'marker.pcm'
$firstPath = Join-Path $testPath 'first.pcm'
$secondPath = Join-Path $testPath 'second.pcm'
$producer = $null
$recorders = @()

$sampleRate = 48000
$marker = [byte[]]::new($sampleRate * 2)
for ($i = 0; $i -lt $sampleRate; $i++) {
    $sample = if (($i % 50) -lt 25) { [int16] 8000 } else { [int16] (-8000) }
    $rawSample = [BitConverter]::GetBytes($sample)
    $marker[2 * $i] = $rawSample[0]
    $marker[2 * $i + 1] = $rawSample[1]
}
[IO.File]::WriteAllBytes($inputPath, $marker)

function Count-AudioSamples {
    param([byte[]] $Samples, [int] $StartSecond, [int] $EndSecond, [int] $Threshold)

    $count = 0
    for ($offset = $StartSecond * $sampleRate * 2; $offset -lt $EndSecond * $sampleRate * 2; $offset += 2) {
        if ([Math]::Abs([int] [BitConverter]::ToInt16($Samples, $offset)) -gt $Threshold) {
            $count++
        }
    }
    return $count
}

try {
    foreach ($file in @($firstPath, $secondPath)) {
        $recorders += Start-Process -FilePath $testerPath -ArgumentList @('record', ('"' + $file + '"'), '10') -NoNewWindow -PassThru
    }
    Start-Sleep -Milliseconds 1000
    $producer = Start-Process -FilePath $testerPath -ArgumentList @('produce', ('"' + $inputPath + '"'), 'loop') -NoNewWindow -PassThru
    Start-Sleep -Seconds 5
    if ($producer.HasExited) {
        throw "Producer exited before loss test with code $($producer.ExitCode)."
    }
    $producer.Kill()
    if (!$producer.WaitForExit(5000)) {
        throw 'Producer did not exit.'
    }

    foreach ($recorder in $recorders) {
        if (!$recorder.WaitForExit(15000) -or $recorder.ExitCode -ne 0) {
            throw "Recorder failed or timed out (PID $($recorder.Id))."
        }
    }

    foreach ($file in @($firstPath, $secondPath)) {
        $samples = [IO.File]::ReadAllBytes($file)
        if ($samples.Length -ne (10 * $sampleRate * 2)) {
            throw "Unexpected capture length: $file"
        }
        $liveSamples = Count-AudioSamples $samples 3 5 1000
        $staleSamples = Count-AudioSamples $samples 8 10 30
        if ($liveSamples -lt $sampleRate -or $staleSamples -ne 0) {
            throw "Expected marker audio then silence in $file. Measured $liveSamples live and $staleSamples stale samples."
        }
    }

    Write-Output "Both recorders captured audio and returned to silence after producer termination. Files: $testPath"
} finally {
    foreach ($process in (@($producer) + $recorders)) {
        if ($process -and !$process.HasExited) {
            $process.Kill()
        }
    }
}
