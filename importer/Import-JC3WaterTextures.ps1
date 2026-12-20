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
$modInfoPath = Join-Path $PSScriptRoot 'GraphicsOptions.json'
if (-not (Test-Path -LiteralPath $modInfoPath -PathType Leaf)) {
    throw 'GraphicsOptions.json is missing. Run the importer from the extracted importer ZIP.'
}
$modInfo = Get-Content -LiteralPath $modInfoPath -Raw | ConvertFrom-Json
if ($modInfo.version -cnotmatch '^\d+\.\d+\.\d+$') { throw 'Invalid Graphics Options version.' }
Add-Type -Path (Join-Path $PSScriptRoot 'WaterTextures.cs')

$packFolder = 'JC2AssetComposition/GraphicsOptions/WaterTextures/JC3'
$jc3AppId = 225540
$marker = 'archives_win64/game0.tab'

function Read-RegistryValue([string]$Key, [string]$Name) {
    try {
        Get-ItemPropertyValue -LiteralPath $Key -Name $Name -ErrorAction Stop
    } catch {
        Write-Verbose "Could not read $Name from $Key."
    }
}

# Returns every Steam library folder that has the app installed.
function Find-SteamInstallations([int]$AppId) {
    $libraries = [Collections.Generic.HashSet[string]]::new([StringComparer]::OrdinalIgnoreCase)
    foreach ($steam in @(
        (Read-RegistryValue 'HKCU:/SOFTWARE/Valve/Steam' 'SteamPath'),
        (Read-RegistryValue 'HKLM:/SOFTWARE/WOW6432Node/Valve/Steam' 'InstallPath'),
        (Read-RegistryValue 'HKLM:/SOFTWARE/Valve/Steam' 'InstallPath'),
        (Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Steam')
    )) {
        if (-not $steam -or -not (Test-Path -LiteralPath $steam -PathType Container)) { continue }
        [void]$libraries.Add($steam)
        $list = Join-Path $steam 'steamapps/libraryfolders.vdf'
        if (-not (Test-Path -LiteralPath $list -PathType Leaf)) { continue }
        foreach ($match in [regex]::Matches((Get-Content -LiteralPath $list -Raw), '"path"\s+"([^"]+)"')) {
            [void]$libraries.Add($match.Groups[1].Value.Replace('\\', '\'))
        }
    }
    foreach ($library in $libraries) {
        $manifest = Join-Path $library "steamapps/appmanifest_${AppId}.acf"
        if (-not (Test-Path -LiteralPath $manifest -PathType Leaf)) { continue }
        if ((Get-Content -LiteralPath $manifest -Raw) -match '"installdir"\s+"([^"]+)"') {
            Join-Path $library "steamapps/common/$($Matches[1])"
        }
    }
}

function Resolve-Jc3Installation([string]$Path) {
    if (-not $Path) {
        $detected = @(Find-SteamInstallations $jc3AppId | Where-Object {
            Test-Path -LiteralPath (Join-Path $_ $marker) -PathType Leaf
        })
        if ($Unattended) {
            if ($detected.Count -ne 1) { throw 'Supply -Jc3Path to choose a Just Cause 3 installation.' }
            $Path = $detected[0]
        } else {
            if ($detected.Count -gt 1) {
                Write-Host 'Just Cause 3 installations'
                for ($i = 0; $i -lt $detected.Count; ++$i) { Write-Host "  $($i + 1). $($detected[$i])" }
            }
            $default = if ($detected.Count) { " [$($detected[0])]" } else { '' }
            $Path = Read-Host "Just Cause 3 folder$default"
            $selection = 0
            if (-not $Path -and $detected.Count) { $Path = $detected[0] }
            elseif ([int]::TryParse($Path, [ref]$selection) -and $selection -ge 1 -and $selection -le $detected.Count) {
                $Path = $detected[$selection - 1]
            }
        }
    }
    if (-not $Path) { throw 'A Just Cause 3 folder is required.' }
    $Path = $Path.Trim().Trim('"')
    if (-not (Test-Path -LiteralPath (Join-Path $Path $marker) -PathType Leaf)) {
        throw "No Just Cause 3 archives found in $Path."
    }
    return (Resolve-Path -LiteralPath $Path).Path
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

# Zips the package through a temporary file so an interrupted run leaves no partial ZIP.
function Write-PackZip([string]$Package, [string]$Output) {
    $parent = Split-Path $Output -Parent
    $null = New-Item -ItemType Directory -Path $parent -Force
    $partial = Join-Path $parent ('.graphics-options-' + [Guid]::NewGuid() + '.zip')
    try {
        [IO.Compression.ZipFile]::CreateFromDirectory($Package, $partial, [IO.Compression.CompressionLevel]::Optimal, $false)
        [IO.File]::Move($partial, $Output)
    } finally {
        if (Test-Path -LiteralPath $partial -PathType Leaf) { Remove-Item -LiteralPath $partial }
    }
}

if (-not $OutputPath) {
    $OutputPath = Join-Path (Get-Location) "$($modInfo.package)-JC3-Water-Textures-$($modInfo.version).zip"
}
$OutputPath = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputPath)
if ([IO.Path]::GetExtension($OutputPath) -ine '.zip') { throw 'The output path must end in .zip.' }
if (Test-Path -LiteralPath $OutputPath) { throw "Output already exists: $OutputPath. Choose a new path." }

Write-Host "$($modInfo.name) - JC3 Water Texture Importer"
$game = Resolve-Jc3Installation $Jc3Path
Write-Host "Just Cause 3: $game"

$scratch = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ('graphics-options-' + [Guid]::NewGuid()))).FullName
try {
    Write-Host 'Converting the JC3 water textures...'
    $package = Join-Path $scratch 'package'
    $target = Join-Path $package $packFolder
    $null = New-Item -ItemType Directory -Path $target -Force
    try {
        [WaterTextures]::Build($game, $target, [Action[string]] { param($line) Write-Host $line }, [Action[int, int]] {
            param($done, $total)
            Write-Progress -Activity 'Converting water textures' -Status "$done/$total" -PercentComplete (100 * $done / $total)
        })
    } finally { Write-Progress -Activity 'Converting water textures' -Completed }
    [ordered]@{
        id = 'JC3'
        name = 'Just Cause 3'
        version = $modInfo.version
        author = 'Avalanche Studios'
        source = "Imported from the user's Just Cause 3 install"
        licence = 'Personal use only. Do not redistribute.'
    } | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $target 'pack.json') -Encoding utf8
    Write-PackFomod $package
    Write-Host "Creating $(Split-Path $OutputPath -Leaf)..."
    Write-PackZip $package $OutputPath
    Write-Host 'Built the JC3 water texture ZIP.'
    Write-Host $OutputPath
} finally {
    Remove-Item -LiteralPath $scratch -Recurse -Force -ErrorAction SilentlyContinue
}

Write-Host "Install the generated ZIP after installing $($modInfo.name) $($modInfo.version) or later."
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
