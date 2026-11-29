# Run in an x64 Visual Studio Developer PowerShell.
[CmdletBinding()]
param(
    [string]$Output = "$PSScriptRoot\..\..\dist\windows",
    [Alias("TestPackage")][switch]$Unsigned,
    [string]$CertificateSHA1,
    [string]$TimestampUrl
)
$ErrorActionPreference = 'Stop'
function Invoke-Checked([string]$Program, [string[]]$Arguments) {
    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Program failed with exit code $LASTEXITCODE" }
}
if (!$Unsigned -and ($CertificateSHA1 -notmatch '^[0-9a-fA-F]{40}$' -or $TimestampUrl -notmatch '^https?://[A-Za-z0-9./:_-]+$')) {
    throw 'For release, supply code signing CertificateSHA1 and TimestampUrl. For local builds specify -Unsigned.'
}
$app = Resolve-Path "$PSScriptRoot\..\app"
$outputDir = [IO.Directory]::CreateDirectory($Output).FullName
$stage = [IO.Directory]::CreateDirectory((Join-Path ([IO.Path]::GetTempPath()) ([Guid]::NewGuid()))).FullName
try {
    $cargoOut = "$app\target"
    Invoke-Checked cargo @('build', '--release', '--locked', '--target', 'x86_64-pc-windows-msvc',
                          '--manifest-path', "$app\Cargo.toml", '--target-dir', $cargoOut)
    Copy-Item "$cargoOut\x86_64-pc-windows-msvc\release\radiomic.exe" $stage
    $iscc = Get-Command iscc.exe -ErrorAction SilentlyContinue
    $compiler = if ($iscc) { $iscc.Source } else { Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6\ISCC.exe' }
    $options = @("/DStage=$stage", "/DOutput=$outputDir")
    if (!$Unsigned) {
        $sign = @('sign', '/sha1', $CertificateSHA1, '/fd', 'SHA256', '/tr', $TimestampUrl, '/td', 'SHA256')
        Invoke-Checked signtool ($sign + "$stage\radiomic.exe")
        $options += @('/DReleaseSigning',
                      ('/Sradiomicsign=signtool ' + ($sign -join ' ') + ' $f'))
    }
    Invoke-Checked $compiler ($options + "$PSScriptRoot\RadioMic.iss")
} finally { Remove-Item -LiteralPath $stage -Recurse -Force }
