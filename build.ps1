<#
.SYNOPSIS
    One-step build script for Open Audio Bluetooth Receiver:
    NuGet restore -> compile 9-language translations -> MSBuild -> optional Authenticode signing -> publish.

.EXAMPLE
    .\build.ps1

.EXAMPLE
    .\build.ps1 -Platform Win32 -NoPublish

.EXAMPLE
    .\build.ps1 -Thumbprint <YOUR_CERT_SHA1>
#>
[CmdletBinding()]
param(
    [ValidateSet('Release', 'Debug')][string]$Configuration = 'Release',
    [ValidateSet('x64', 'Win32', 'ARM64')][string]$Platform = 'x64',
    [string]$Thumbprint = $env:OABR_SIGN_THUMBPRINT,
    [string]$OutDir = '',
    [string]$PlatformToolset = 'v143',
    [switch]$NoSign,
    [switch]$NoPublish,
    [switch]$NoTranslations
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

$root = $PSScriptRoot
$project = Join-Path $root 'OpenAudioBluetoothReceiver.vcxproj'
$translateDir = Join-Path $root 'translate'
$distDir = if ([string]::IsNullOrWhiteSpace($OutDir)) { Join-Path $root 'dist' } else { $OutDir }

function Write-Stage([string]$Text) {
    Write-Host ''
    Write-Host "=== $Text ===" -ForegroundColor Cyan
}

function Get-MSBuildPath {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $found = & $vswhere -latest -products * -requires Microsoft.Component.MSBuild -find 'MSBuild\**\Bin\MSBuild.exe' 2>$null |
            Select-Object -First 1
        if ($found -and (Test-Path $found)) { return $found }
    }
    $cmd = Get-Command msbuild.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw 'MSBuild.exe not found. Please install Visual Studio 2022 with the "Desktop development with C++" workload.'
}

function Get-SignToolPath {
    $candidates = Get-ChildItem (Join-Path ${env:ProgramFiles(x86)} 'Windows Kits\10\bin\*\x64\signtool.exe') -ErrorAction SilentlyContinue |
        Sort-Object { [version]($_.Directory.Parent.Name) } -Descending
    if ($candidates) { return $candidates[0].FullName }
    $cmd = Get-Command signtool.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    throw 'signtool.exe not found. Please install the Windows 10/11 SDK.'
}

function Test-Packages {
    $required = @(
        'packages\Microsoft.Windows.CppWinRT.2.0.200602.3\build\native\Microsoft.Windows.CppWinRT.props',
        'packages\Microsoft.Windows.CppWinRT.2.0.200602.3\build\native\Microsoft.Windows.CppWinRT.targets',
        'packages\Microsoft.Windows.ImplementationLibrary.1.0.200519.2\build\native\Microsoft.Windows.ImplementationLibrary.targets'
    )
    foreach ($relative in $required) {
        if (-not (Test-Path (Join-Path $root $relative))) { return $false }
    }
    $true
}

function Resolve-NuGet {
    $cmd = Get-Command nuget.exe -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }
    $local = Join-Path $root 'packages\nuget.exe'
    if (Test-Path $local) { return $local }
    New-Item -ItemType Directory -Force (Split-Path $local -Parent) | Out-Null
    Write-Host "Downloading nuget.exe -> $local"
    Invoke-WebRequest -Uri 'https://dist.nuget.org/win-x86-commandline/latest/nuget.exe' -OutFile $local -TimeoutSec 120
    $local
}

function Invoke-Translations {
    $pythonCmd = Get-Command python -ErrorAction SilentlyContinue
    if (-not $pythonCmd) { throw 'python not found. Python 3 + translate-toolkit is required.' }
    $python = $pythonCmd.Source

    & $python -c "from translate.storage import po" 2>$null
    if ($LASTEXITCODE -ne 0) {
        Write-Host 'Installing translate-toolkit via pip...'
        & $python -m pip install --quiet -r (Join-Path $translateDir 'requirements.txt')
        if ($LASTEXITCODE -ne 0) { throw 'Failed to install translate-toolkit.' }
    }

    & $python (Join-Path $translateDir 'gen_rc.py')
    if ($LASTEXITCODE -ne 0) { throw 'Failed to compile translations.' }
}

function Invoke-Signing([string]$exePath) {
    $signtool = Get-SignToolPath
    $cert = Get-ChildItem "Cert:\CurrentUser\My\$Thumbprint" -ErrorAction SilentlyContinue
    if (-not $cert) {
        throw "Certificate $Thumbprint not found in Cert:\CurrentUser\My."
    }

    foreach ($server in @('http://timestamp.digicert.com', 'http://timestamp.sectigo.com')) {
        Write-Host "  Sign + timestamp: $server"
        & $signtool sign /sha1 $Thumbprint /fd SHA256 /td SHA256 /tr $server /v $exePath
        if ($LASTEXITCODE -eq 0) { break }
        Write-Warning "  Timestamp server unavailable: $server"
    }

    if (-not (Get-AuthenticodeSignature $exePath).SignerCertificate) {
        & $signtool sign /sha1 $Thumbprint /fd SHA256 /v $exePath
        if ($LASTEXITCODE -ne 0) { throw 'Code signing failed.' }
    }
    & $signtool verify /pa $exePath
    if ($LASTEXITCODE -ne 0) { throw 'Signature verification failed.' }
}

# ---------------------------------------------------------------- main

Write-Stage 'Environment'
$msbuild = Get-MSBuildPath
Write-Host "  MSBuild : $msbuild"
Write-Host "  Project : $project"
Write-Host "  Config  : $Configuration | $Platform | toolset $PlatformToolset"

Write-Stage 'NuGet Packages'
if (Test-Packages) {
    Write-Host '  Ready (skipping restore)'
} else {
    $nuget = Resolve-NuGet
    & $nuget restore (Join-Path $root 'OpenAudioBluetoothReceiver.sln') -PackagesDirectory (Join-Path $root 'packages') -NonInteractive
    if ($LASTEXITCODE -ne 0 -or -not (Test-Packages)) { throw 'NuGet restore failed.' }
}

Write-Stage 'Translations'
if ($NoTranslations) { Write-Host '  -NoTranslations: skipped' } else { Invoke-Translations }

Write-Stage 'Build'
& $msbuild $project "/p:Configuration=$Configuration" "/p:Platform=$Platform" "/p:PlatformToolset=$PlatformToolset" /m /v:m /nologo
if ($LASTEXITCODE -ne 0) { throw "Build failed (exit $LASTEXITCODE)." }

$suffix = switch ($Platform) { 'Win32' { '32' } 'x64' { '64' } 'ARM64' { 'ARM64' } }
$outDirBuild = if ($Platform -eq 'Win32') { Join-Path $root $Configuration } else { Join-Path $root "$Platform\$Configuration" }
$exe = Join-Path $outDirBuild "OpenAudioBluetoothReceiver$suffix.exe"
if (-not (Test-Path $exe)) { throw "Build artifact not found: $exe" }
Write-Host ("  Output: {0} ({1:N0} bytes)" -f $exe, (Get-Item $exe).Length)

Write-Stage 'Signing'
if ($NoSign -or [string]::IsNullOrWhiteSpace($Thumbprint)) {
    Write-Host '  Skipped (unsigned build)'
} else {
    Invoke-Signing $exe
}

Write-Stage 'Publish'
if ($NoPublish) {
    Write-Host '  -NoPublish: skipped'
} else {
    New-Item -ItemType Directory -Force $distDir | Out-Null
    $target = Join-Path $distDir (Split-Path $exe -Leaf)
    Copy-Item $exe $target -Force
    Write-Host "  Published: $target"
}

Write-Stage 'Summary'
$final = if ($NoPublish) { $exe } else { Join-Path $distDir (Split-Path $exe -Leaf) }
$hash = (Get-FileHash $final -Algorithm SHA256).Hash
$bytes = [IO.File]::ReadAllBytes($final)
$peOffset = [BitConverter]::ToInt32($bytes, 0x3C)
$dllChar = [BitConverter]::ToUInt16($bytes, $peOffset + 24 + 70)
Write-Host ("  File      : {0}" -f $final)
Write-Host ("  Size      : {0:N0} bytes" -f (Get-Item $final).Length)
Write-Host ("  SHA-256   : {0}" -f $hash)
Write-Host ("  Hardening : DYNAMICBASE={0}  GUARD_CF={1}  NXCOMPAT={2}" -f `
    [bool]($dllChar -band 0x40), [bool]($dllChar -band 0x4000), [bool]($dllChar -band 0x100))
Write-Host "`nDone." -ForegroundColor Green
