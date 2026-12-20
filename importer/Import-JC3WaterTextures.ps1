#Requires -Version 7.2
<#
.SYNOPSIS
Builds a Graphics Options water texture pack from the Just Cause 3 water textures.

.DESCRIPTION
Reads the water normal, caustics, foam, shore wave, noise, underwater ray and rain ripple textures from the JC3
archives, converts them to the Graphics Options water texture formats and writes an installable ZIP for Vortex. The
ZIP contains art from your copy of JC3: keep it local.
#>
param(
    [string]$Jc3Path,
    [string]$OutputPath,
    [string]$VortexPath,
    [switch]$InstallInVortex,
    [switch]$Unattended
)

$ErrorActionPreference = 'Stop'
$modInfoPath = Join-Path $PSScriptRoot 'GraphicsOptions.json'
if (-not (Test-Path -LiteralPath $modInfoPath -PathType Leaf)) {
    throw 'GraphicsOptions.json is missing. Run the importer from the extracted importer ZIP.'
}
$modInfo = Get-Content -LiteralPath $modInfoPath -Raw | ConvertFrom-Json
if ($modInfo.version -cnotmatch '^\d+\.\d+\.\d+$') { throw 'Invalid Graphics Options version.' }
Add-Type -Path (Join-Path $PSScriptRoot 'WaterTextures.cs')

$packFolder = 'JC2AssetComposition/GraphicsOptions/WaterTextures/JC3'

# Returns the first Steam library folder holding steamapps/common/<Folder>/<Marker>.
function Find-SteamGame([string]$Folder, [string]$Marker) {
    $libraries = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($key in 'HKCU:/SOFTWARE/Valve/Steam', 'HKLM:/SOFTWARE/WOW6432Node/Valve/Steam') {
        $steam = (Get-ItemProperty -LiteralPath $key -ErrorAction SilentlyContinue).PSObject.Properties |
            Where-Object Name -in 'SteamPath', 'InstallPath' | Select-Object -First 1 -ExpandProperty Value
        if (-not $steam -or -not (Test-Path -LiteralPath $steam -PathType Container)) { continue }
        [void]$libraries.Add($steam)
        $list = Join-Path $steam 'steamapps/libraryfolders.vdf'
        if (Test-Path -LiteralPath $list -PathType Leaf) {
            foreach ($match in [regex]::Matches((Get-Content -LiteralPath $list -Raw), '"path"\s+"([^"]+)"')) {
                [void]$libraries.Add($match.Groups[1].Value.Replace('\\', '\'))
            }
        }
    }
    foreach ($library in $libraries) {
        $game = Join-Path $library "steamapps/common/$Folder"
        if (Test-Path -LiteralPath (Join-Path $game $Marker) -PathType Leaf) { return $game }
    }
}

function Find-Vortex([string]$RequestedPath) {
    $known = @(
        $RequestedPath,
        (Get-Process -Name Vortex -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Path),
        (Get-Command Vortex.exe -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source),
        (Join-Path $env:ProgramFiles 'Black Tree Gaming Ltd/Vortex/Vortex.exe'),
        (Join-Path $env:LOCALAPPDATA 'Programs/Vortex/Vortex.exe')
    )
    foreach ($candidate in $known) {
        if ($candidate -and (Test-Path -LiteralPath $candidate -PathType Leaf)) {
            return (Resolve-Path -LiteralPath $candidate).Path
        }
    }
}

# Writes fomod/info.xml, ModuleConfig.xml and the cover for the pack.
function Write-PackFomod([string]$Package) {
    $name = [Security.SecurityElement]::Escape("$($modInfo.name) - JC3 Water Textures")
    $description = [Security.SecurityElement]::Escape(
        "Water normals, caustics, foam, shore waves, underwater rays and rain ripples from Just Cause 3. Requires $($modInfo.name) $($modInfo.version) or later.")
    $author = [Security.SecurityElement]::Escape($modInfo.author)
    $category = [Security.SecurityElement]::Escape($modInfo.category)
    $required = [Security.SecurityElement]::Escape($modInfo.name)
    $folder = $packFolder.Replace('/', '\')
    $dir = Join-Path $Package 'fomod'
    $null = New-Item -ItemType Directory -Path $dir
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot 'cover.png') -Destination (Join-Path $dir 'cover.png')
    @"
<?xml version="1.0" encoding="utf-8"?>
<fomod>
  <Name>$name</Name>
  <Author>$author</Author>
  <Requires name="$required" versionMatch="&gt;=$($modInfo.version)-0"/>
  <Version>$($modInfo.version)</Version>
  <Description>$description</Description>
  <Groups><element>$category</element></Groups>
</fomod>
"@ | Set-Content -LiteralPath (Join-Path $dir 'info.xml') -Encoding utf8
    @"
<?xml version="1.0" encoding="utf-8"?>
<config xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" xsi:noNamespaceSchemaLocation="http://qconsulting.ca/fo3/ModConfig5.0.xsd">
  <moduleName>$name</moduleName>
  <moduleImage path="fomod\cover.png" showImage="true" showFade="false"/>
  <requiredInstallFiles>
    <folder source="$folder" destination="$folder" />
  </requiredInstallFiles>
</config>
"@ | Set-Content -LiteralPath (Join-Path $dir 'ModuleConfig.xml') -Encoding utf8
}

if (-not $OutputPath) {
    $OutputPath = Join-Path (Get-Location) "$($modInfo.package)-JC3-Water-Textures-$($modInfo.version).zip"
}
$OutputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([IO.Path]::GetExtension($OutputPath) -ine '.zip') { throw 'The output path must end in .zip.' }
if (Test-Path -LiteralPath $OutputPath) { throw "Output already exists: $OutputPath. Choose a new path." }

Write-Host "$($modInfo.name) - JC3 Water Texture Importer"
if (-not $Jc3Path) { $Jc3Path = Find-SteamGame 'Just Cause 3' 'archives_win64/game0.tab' }
if (-not $Jc3Path -and -not $Unattended) { $Jc3Path = Read-Host 'Enter the Just Cause 3 folder' }
if (-not $Jc3Path -or -not (Test-Path -LiteralPath (Join-Path $Jc3Path 'archives_win64/game0.tab') -PathType Leaf)) {
    throw 'Could not find archives_win64/game0.tab. Use -Jc3Path to select the Just Cause 3 folder.'
}
Write-Host "Just Cause 3: $Jc3Path"

$scratch = Join-Path ([IO.Path]::GetTempPath()) ('graphics-options-water-' + [Guid]::NewGuid())
try {
    $package = Join-Path $scratch 'package'
    $target = Join-Path $package $packFolder
    $null = New-Item -ItemType Directory -Path $target -Force
    [WaterTextures]::Build($Jc3Path, $target, [Action[string]] { param($line) Write-Host $line })
    [ordered]@{
        id = 'JC3'
        name = 'Just Cause 3'
        version = $modInfo.version
        author = 'Avalanche Studios'
        source = "Imported from the user's Just Cause 3 install"
        licence = 'Personal use only. Do not redistribute.'
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $target 'pack.json') -Encoding utf8
    Write-PackFomod $package
    $null = New-Item -ItemType Directory -Path (Split-Path $OutputPath -Parent) -Force
    [IO.Compression.ZipFile]::CreateFromDirectory($package, $OutputPath, [IO.Compression.CompressionLevel]::Optimal, $false)
    Write-Host 'Built the water texture ZIP.'
    Write-Host $OutputPath
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "Install the ZIP after installing $($modInfo.name) $($modInfo.version) or later."
$vortex = Find-Vortex $VortexPath
if ($InstallInVortex -and -not $vortex) { throw 'Vortex was not found. The ZIP is ready to install manually.' }
if ($vortex -and -not $InstallInVortex -and -not $Unattended) {
    Write-Host 'Select Just Cause 2 in Vortex before installing the ZIP.'
    $InstallInVortex = (Read-Host 'Send the ZIP to Vortex? [y/N]') -in 'y', 'yes'
}
if ($InstallInVortex) {
    Start-Process -FilePath $vortex -ArgumentList @('--install-archive', ('"{0}"' -f $OutputPath)) -WindowStyle Hidden
    Write-Host 'Vortex is opening the ZIP. Follow the installer in Vortex.'
} else {
    Write-Host 'In Vortex, select Just Cause 2 and use Install From File.'
}
