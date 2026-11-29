# Run in an x64 Visual Studio Developer PowerShell after building the WDK driver.
[CmdletBinding()]
param(
    [string]$DriverDir = "$PSScriptRoot\..\driver\dist",
    [string]$Output = "$PSScriptRoot\..\..\dist\windows",
    [switch]$TestPackage,
    [string]$CertificateSHA1,
    [string]$TimestampUrl
)
$ErrorActionPreference = 'Stop'
function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}
if (!$TestPackage -and ($CertificateSHA1 -notmatch '^[0-9a-fA-F]{40}$' -or $TimestampUrl -notmatch '^https?://[A-Za-z0-9./:_-]+$')) {
    throw 'For release, supply code signing CertificateSHA1 and TimestampUrl. For local builds specify -TestPackage.'
}
$app = Resolve-Path "$PSScriptRoot\..\app"
$outputDir = [IO.Directory]::CreateDirectory($Output).FullName
$stage = [IO.Directory]::CreateDirectory((Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid()))).FullName
try {
    foreach ($ext in 'cat', 'sys', 'inf') { Copy-Item "$DriverDir\RadioMicMic.$ext" $stage }
    Copy-Item "$PSScriptRoot\..\driver\LICENSE.MS-PL" $stage
    $policy = if ($TestPackage) { '/pa' } else { '/kp' }
    if ($TestPackage) {
        # Use an already test-signed driver and catalog. Trust the test certificate
        # on both the build and test systems before verifying or installing.
        Invoke-Checked signtool @('verify', '/pa', "$stage\RadioMicMic.sys")
    }
    foreach ($ext in 'sys', 'inf') {
        Invoke-Checked signtool @('verify', $policy, '/c', "$stage\RadioMicMic.cat", "$stage\RadioMicMic.$ext")
    }
    $cargoOut = "$app\target"
    Invoke-Checked cargo @('build', '--release', '--locked', '--target', 'x86_64-pc-windows-msvc',
                          '--manifest-path', "$app\Cargo.toml", '--target-dir', $cargoOut)
    Copy-Item "$cargoOut\x86_64-pc-windows-msvc\release\radiomic.exe" $stage
    Push-Location $stage
    try {
        Invoke-Checked cl @('/nologo', '/EHsc', '/std:c++17', '/O2', '/MT', '/DUNICODE', '/D_UNICODE', '/D_WIN32_WINNT=0x0A00',
                            "$PSScriptRoot\device.cpp", '/Fedevice.exe', '/link', '/MACHINE:X64', 'setupapi.lib', 'newdev.lib', 'advapi32.lib')
    } finally { Pop-Location }
    $iscc = Get-Command iscc.exe -ErrorAction SilentlyContinue
    $compiler = if ($iscc) { $iscc.Source } else { Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe' }
    $options = @("/DStage=$stage", "/DOutput=$outputDir")
    if ($TestPackage) { $options += '/DPackageName=RadioMic-test-x64' }
    else {
        $sign = @('sign', '/sha1', $CertificateSHA1, '/fd', 'SHA256', '/tr', $TimestampUrl, '/td', 'SHA256')
        foreach ($file in 'radiomic.exe', 'device.exe') { Invoke-Checked signtool ($sign + "$stage\$file") }
        $options += @('/DReleaseSigning', '/DPackageName=RadioMic-x64',
                      ('/Sradiomicsign=signtool ' + ($sign -join ' ') + ' $f'))
    }
    Invoke-Checked $compiler ($options + "$PSScriptRoot\RadioMic.iss")
} finally { Remove-Item -LiteralPath $stage -Recurse -Force }
