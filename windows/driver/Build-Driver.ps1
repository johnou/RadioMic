[CmdletBinding()]
param(
    [string] $OutputDirectory = (Join-Path $PSScriptRoot 'dist'),
    [string] $SourceArchive,
    [string] $StageDirectory,
    [switch] $StageOnly
)

$ErrorActionPreference = 'Stop'
$revision = 'd49bb7d72f3651952b2b6e4ad28d14fe2247eb69'
$archiveSha256 = '2314610130d7c3bfa76e16e22dbbd70938f723381047c22d056d90dc4ee1b978'
$kitVersion = '10.0.26100.0'
$stageRoot = if ($StageDirectory) {
    [IO.Path]::GetFullPath($StageDirectory)
} else {
    Join-Path ([IO.Path]::GetTempPath()) ('radiomic-wdk-' + [Guid]::NewGuid().ToString('N'))
}
if (Test-Path -LiteralPath $stageRoot) {
    throw "Staging directory already exists: $stageRoot"
}
if ($StageOnly -and !$StageDirectory) {
    throw 'Set -StageDirectory with -StageOnly.'
}

function Invoke-Checked {
    param([string] $Program, [string[]] $Arguments)

    & $Program @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "Command failed ($LASTEXITCODE): $Program $Arguments"
    }
}

New-Item -ItemType Directory -Path $stageRoot | Out-Null
try {
    if (!$SourceArchive) {
        $SourceArchive = Join-Path $stageRoot 'Microsoft-SysVAD.tar.gz'
        Invoke-WebRequest -UseBasicParsing -Uri "https://codeload.github.com/microsoft/Windows-driver-samples/tar.gz/$revision" -OutFile $SourceArchive
    }
    $SourceArchive = (Resolve-Path -LiteralPath $SourceArchive).Path
    $actual = (Get-FileHash -Algorithm SHA256 -LiteralPath $SourceArchive).Hash
    if ($actual -ne $archiveSha256) {
        throw "Unexpected Microsoft source SHA-256: $actual"
    }

    $sourcePrefix = "Windows-driver-samples-$revision"
    Invoke-Checked 'tar' @('-xzf', $SourceArchive, '-C', $stageRoot, "$sourcePrefix/audio/sysvad", "$sourcePrefix/LICENSE")
    $sourceTree = Join-Path $stageRoot $sourcePrefix
    $sysvad = Join-Path (Join-Path $sourceTree 'audio') 'sysvad'
    $sourcePatch = Join-Path $PSScriptRoot 'sysvad.patch'
    $patch = Join-Path $stageRoot 'sysvad.patch'
    $utf8 = [Text.UTF8Encoding]::new($false)
    $patchText = [IO.File]::ReadAllText($sourcePatch, $utf8).Replace("`r`n", "`n")
    [IO.File]::WriteAllText($patch, $patchText, $utf8)

    foreach ($file in (Select-String -Path $patch -Pattern '^--- a/(.+)$')) {
        $relativePath = $file.Matches[0].Groups[1].Value
        $path = Join-Path $sysvad $relativePath
        $original = [IO.File]::ReadAllText($path, $utf8)
        [IO.File]::WriteAllText($path, $original.Replace("`r`n", "`n"), $utf8)
    }

    Invoke-Checked 'git' @('-C', $sysvad, 'apply', '--check', $patch)
    Invoke-Checked 'git' @('-C', $sysvad, 'apply', $patch)
    foreach ($file in @('RadioMicMic.vcxproj', 'RadioMicProtocol.h', 'RadioMicHistory.h',
            'RadioMicHistory.cpp', 'RadioMicProducer.h', 'RadioMicProducer.cpp')) {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $sysvad
    }

    if ($StageOnly) {
        Get-Item -LiteralPath $sysvad
        return
    }

    $outputPath = [IO.Path]::GetFullPath($OutputDirectory)
    $msbuild = (Get-Command msbuild.exe -ErrorAction Stop).Source
    $inf2cat = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\bin\$kitVersion\x86\Inf2Cat.exe"
    $infverif = Join-Path ${env:ProgramFiles(x86)} "Windows Kits\10\Tools\$kitVersion\x64\InfVerif.exe"
    foreach ($tool in @($inf2cat, $infverif)) {
        if (!(Test-Path -LiteralPath $tool -PathType Leaf)) {
            throw "Install Windows Driver Kit $kitVersion. Missing: $tool"
        }
    }

    Invoke-Checked $msbuild @((Join-Path $sysvad 'RadioMicMic.vcxproj'), '/nologo', '/m',
        '/p:Configuration=Release;Platform=x64')

    $package = Join-Path $stageRoot 'RadioMicMic'
    New-Item -ItemType Directory -Path $package | Out-Null
    $inf = Join-Path $package 'RadioMicMic.inf'
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'RadioMicMic.inf') -Destination $inf
    Copy-Item -LiteralPath (Join-Path $sysvad 'out\RadioMicMic.sys') -Destination $package
    Invoke-Checked $infverif @('/w', $inf)
    Invoke-Checked $inf2cat @("/driver:$package", '/os:10_CO_X64,10_NI_X64,10_GE_X64', '/uselocaltime')
    if (!(Test-Path -LiteralPath (Join-Path $package 'RadioMicMic.cat') -PathType Leaf)) {
        throw 'Inf2Cat did not produce RadioMicMic.cat.'
    }
    Copy-Item -LiteralPath (Join-Path $sourceTree 'LICENSE') -Destination (Join-Path $package 'LICENSE.MS-PL')

    New-Item -ItemType Directory -Path $outputPath -Force | Out-Null
    Copy-Item -Path (Join-Path $package '*') -Destination $outputPath -Force
    Get-Item -LiteralPath $outputPath
} finally {
    if (!$StageDirectory) {
        Remove-Item -LiteralPath $stageRoot -Recurse -Force
    }
}
