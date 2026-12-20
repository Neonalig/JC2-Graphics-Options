#Requires -Version 7.2
# Packages the JC3 water texture importer for release with the main mod's version, cover and metadata.
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot -Parent
$version = [regex]::Match((Get-Content -LiteralPath (Join-Path $repo 'CMakeLists.txt') -Raw), 'VERSION (\d+\.\d+\.\d+)').Groups[1].Value
$manifest = Get-Content -LiteralPath (Join-Path $repo 'fomod.json') -Raw | ConvertFrom-Json
$author = (Get-Content -LiteralPath (Join-Path $repo '../Vortex Extension/info.json') -Raw | ConvertFrom-Json).author
$name = $manifest.name ?? (Split-Path $repo -Leaf)
$package = $manifest.package ?? ('JC2-' + ((Split-Path $repo -Leaf) -replace ' ', '-'))

$stage = Join-Path ([IO.Path]::GetTempPath()) ('graphics-options-importer-' + [Guid]::NewGuid())
$null = New-Item -ItemType Directory -Path $stage
try {
    foreach ($file in 'Import Water Textures.cmd', 'Import-JC3WaterTextures.ps1', 'WaterTextures.cs') {
        Copy-Item -LiteralPath (Join-Path $PSScriptRoot $file) -Destination $stage
    }
    Copy-Item -LiteralPath (Join-Path $repo 'artwork/cover.png') -Destination $stage
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination $stage
    [ordered]@{ name = $name; package = $package; version = $version; author = $author; category = $manifest.category } |
        ConvertTo-Json | Set-Content -LiteralPath (Join-Path $stage 'GraphicsOptions.json') -Encoding utf8
    @"
$name $version JC3 water texture importer

This script is a tool, not a mod. Do not install this ZIP in Vortex.

1. Install PowerShell 7.2 or later from https://aka.ms/powershell if you do not have it.
2. Extract this ZIP to a folder.
3. Double-click Import Water Textures.cmd.
   The importer finds Just Cause 3 on Steam and asks for its folder otherwise.
4. Answer y to send the generated ZIP to Vortex, or in Vortex select Just Cause 2 and use
   Install From File on $package-JC3-Water-Textures-$version.zip.

The script also runs from PowerShell: .\Import-JC3WaterTextures.ps1
Use -Jc3Path, -OutputPath, -InstallInVortex and -Unattended to skip the prompts.

The pack installs beside the Base water textures. Choose it under Mods > Graphics Options in game.
The generated ZIP contains art from your copy of the game: keep it local.
"@ | Set-Content -LiteralPath (Join-Path $stage 'README.txt') -Encoding utf8
    $zip = Join-Path $repo "releases/$package-JC3-Water-Importer-$version.zip"
    Remove-Item -LiteralPath $zip -ErrorAction SilentlyContinue
    Compress-Archive -Path (Join-Path $stage '*') -DestinationPath $zip
    Write-Output $zip
} finally {
    Remove-Item -LiteralPath $stage -Recurse -Force
}
