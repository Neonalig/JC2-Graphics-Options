#Requires -Version 7.2
<#
.SYNOPSIS
Builds a Graphics Options water texture pack from the Just Cause 3 water textures.

.DESCRIPTION
Reads the water normal, caustics, foam, shore wave, noise, underwater ray and rain ripple textures from the JC3
archives, converts them to the Graphics Options water texture formats and writes an installable ZIP for Vortex. The
ZIP contains art from your copy of JC3: keep it local.
#>
[CmdletBinding()]
param(
    [string]$Jc3Path,
    [string]$OutputPath,
    [string]$VortexPath,
    [switch]$InstallInVortex,
    [switch]$Unattended
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if (-not $IsWindows) { throw 'This importer requires Windows.' }
. (Join-Path $PSScriptRoot 'ImporterKit.ps1')
$modInfo = Read-ImporterInfo 'GraphicsOptions.json'
Add-Type -Path (Join-Path $PSScriptRoot 'WaterTextures.cs')

$packFolder = 'AssetComposition/GraphicsOptions/WaterTextures/JC3'
$hasArchives = { param($path) Test-Path -LiteralPath (Join-Path $path 'archives_win64/game0.tab') -PathType Leaf }

if (-not $OutputPath) { $OutputPath = "$($modInfo.package)-Just-Cause-3-Water-Textures-$($modInfo.version).zip" }
$OutputPath = Resolve-ImportOutput $OutputPath

Write-Host "$($modInfo.name) - Just Cause 3 Water Texture Importer"
$game = Resolve-GameInstallation 'Just Cause 3' $Jc3Path (Select-GameInstallations (Find-SteamInstallations 225540) $hasArchives) `
    $hasArchives 'Jc3Path' 'No Just Cause 3 archives found in {0}.' $Unattended
Write-Host "Just Cause 3: $game"

$scratch = New-ImportScratch 'graphics-options'
try {
    Write-Host 'Converting the Just Cause 3 water textures...'
    $package = Join-Path $scratch 'package'
    $target = Join-Path $package $packFolder
    $null = New-Item -ItemType Directory -Path $target -Force
    try {
        [WaterTextures]::Build($game, $target, [Action[string]] { param($line) Write-Host $line }, [Action[int, int]] {
            param($done, $total)
            Write-Progress -Activity 'Converting water textures' -Status "$done/$total" -PercentComplete (100 * $done / $total)
        })
    } finally { Write-Progress -Activity 'Converting water textures' -Completed }
    Add-Type -AssemblyName System.Drawing.Common
    $size = [WaterTextures]::PreviewSize
    $swatch = [Drawing.Bitmap]::new($size, $size, [Drawing.Imaging.PixelFormat]::Format32bppArgb)
    try {
        $bits = $swatch.LockBits([Drawing.Rectangle]::new(0, 0, $size, $size), 'WriteOnly', $swatch.PixelFormat)
        [Runtime.InteropServices.Marshal]::Copy([WaterTextures]::Preview, 0, $bits.Scan0, $size * $size * 4)
        $swatch.UnlockBits($bits)
        $image = Write-PackImage $target @($swatch)
    } finally { $swatch.Dispose() }
    Write-PackInfo $target 'Just Cause 3' $modInfo.version 'Avalanche Studios' "Imported from the user's Just Cause 3 install" `
        'Personal use only. Do not redistribute.' '' `
        'Water normals, caustics, foam, shore waves, underwater rays and rain ripples from Just Cause 3.' $image
    Write-PackFomod $package "$($modInfo.name) - Just Cause 3 Water Textures" $modInfo.author $modInfo.version `
        "Water normals, caustics, foam, shore waves, underwater rays and rain ripples from Just Cause 3. Requires $($modInfo.name) $($modInfo.version) or later." `
        $modInfo.category $modInfo.name $modInfo.version @($packFolder) (Join-Path $PSScriptRoot 'cover.png')
    Write-Host "Creating $(Split-Path $OutputPath -Leaf)..."
    Write-LocalImportPackage $package $OutputPath
    Write-Host 'Built the Just Cause 3 water texture ZIP.'
    Write-Host $OutputPath
} finally {
    Remove-ImportScratch $scratch 'graphics-options'
}
Install-ImportPackage $OutputPath "$($modInfo.name) $($modInfo.version) or later" $VortexPath $InstallInVortex $Unattended
