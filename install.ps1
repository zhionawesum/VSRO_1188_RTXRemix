# Installs NVIDIA RTX Remix into a Silkroad Online (vSRO 1.188) client folder.
# Compatible with Windows PowerShell 5.1.
param(
    [string]$GameDir,
    # Optional: use an already downloaded copy of the Remix zip.
    [string]$ZipPath
)
$ErrorActionPreference = 'Stop'

$Version = '1.6.1'
$ZipName = "rtx-remix-for-x86-games-release-remix-$Version.zip"
$Url     = "https://github.com/NVIDIAGameWorks/rtx-remix/releases/download/remix-$Version/$ZipName"
$Sha256  = '18237be32a619634051e7f9e971625756557b72aceb38b18659fff7ad726a571'
$ManifestName = 'vsro-remix-manifest.txt'

if (-not $GameDir) {
    if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'sro_client.exe')) { $GameDir = $PSScriptRoot }
    else { $GameDir = (Read-Host 'Full path of your Silkroad folder (contains sro_client.exe)').Trim('"', ' ') }
}
if (-not (Test-Path -LiteralPath (Join-Path $GameDir 'sro_client.exe'))) {
    throw "sro_client.exe was not found in '$GameDir'."
}
$GameDir = (Resolve-Path -LiteralPath $GameDir).ProviderPath.TrimEnd('\')
if (Get-Process -Name 'sro_client', 'NvRemixBridge' -ErrorAction SilentlyContinue) {
    throw 'Silkroad is running. Close it and try again.'
}

$compat = Join-Path $PSScriptRoot 'bin\d3d9.dll'
if (-not (Test-Path -LiteralPath $compat)) { throw "bin\d3d9.dll is missing. Unpack the whole download and try again." }

$foliage = Join-Path $PSScriptRoot 'foliage\mod.usda'
if (-not (Test-Path -LiteralPath $foliage)) { throw "foliage\mod.usda is missing. Unpack the whole download and try again." }

$manifest  = Join-Path $GameDir $ManifestName
$reinstall = Test-Path -LiteralPath $manifest
foreach ($name in 'd3d9.dll', '.trex') {
    if (-not $reinstall -and (Test-Path -LiteralPath (Join-Path $GameDir $name))) {
        throw "'$name' already exists in the game folder and was not put there by this installer. Move it away first."
    }
}

$work = Join-Path $env:TEMP ('vsro-remix-' + [guid]::NewGuid().ToString('N'))
New-Item -ItemType Directory -Path "$work\files" -Force | Out-Null
try {
    if (-not $ZipPath) {
        $ZipPath = Join-Path $work $ZipName
        Write-Host "Downloading RTX Remix $Version from NVIDIA (about 860 MB)..."
        & "$env:SystemRoot\System32\curl.exe" -fL --retry 3 -o $ZipPath $Url
        if ($LASTEXITCODE -ne 0) { throw 'Download failed.' }
    }
    Write-Host 'Verifying...'
    if ((Get-FileHash -LiteralPath $ZipPath -Algorithm SHA256).Hash -ne $Sha256) {
        throw 'Checksum mismatch: the download is damaged or is a different version.'
    }
    Write-Host 'Unpacking...'
    & "$env:SystemRoot\System32\tar.exe" -xf $ZipPath -C "$work\files" --exclude '.trex_arm64' --exclude '.trex_arm64/*' --exclude 'd3d8to9.dll'
    if ($LASTEXITCODE -ne 0) { throw 'Unpacking failed.' }

    # Keep Remix licence texts, but under a name that explains what they belong to.
    New-Item -ItemType Directory -Path "$work\files\.trex\licenses" -Force | Out-Null
    Get-ChildItem -LiteralPath "$work\files" -Filter '*.txt' -File | Move-Item -Destination "$work\files\.trex\licenses"

    # The game loads the compatibility layer, which loads Remix under its new name.
    Move-Item -LiteralPath "$work\files\d3d9.dll" -Destination "$work\files\d3d9_remix.dll"
    Copy-Item -LiteralPath $compat -Destination "$work\files\d3d9.dll"
    # Lets the compatibility layer match the fade into the sky to the draw distance.
    'exposeRemixApi = True' | Set-Content -LiteralPath "$work\files\.trex\bridge.conf" -Encoding ASCII

    # Leaves that let light through: a small Remix mod with settings only, no pictures.
    New-Item -ItemType Directory -Path "$work\files\rtx-remix\mods\vsro_foliage" -Force | Out-Null
    Copy-Item -LiteralPath $foliage -Destination "$work\files\rtx-remix\mods\vsro_foliage\mod.usda"

    $files = Get-ChildItem -LiteralPath "$work\files" -Recurse -File -Force |
        ForEach-Object { $_.FullName.Substring("$work\files\".Length) }
    # Written before copying, so an interrupted install can be repeated or uninstalled.
    $files | Set-Content -LiteralPath $manifest -Encoding UTF8

    Write-Host "Installing into $GameDir ..."
    foreach ($f in $files) {
        $dest = Join-Path $GameDir $f
        New-Item -ItemType Directory -Path (Split-Path $dest) -Force | Out-Null
        Copy-Item -LiteralPath (Join-Path "$work\files" $f) -Destination $dest -Force
    }

    # Mod settings: never overwrite a config the player already has.
    $conf = Join-Path $PSScriptRoot 'rtx.conf'
    $destConf = Join-Path $GameDir 'rtx.conf'
    if (-not (Test-Path -LiteralPath $destConf)) {
        Copy-Item -LiteralPath $conf -Destination $destConf
    }
    elseif ((Get-FileHash -LiteralPath $conf).Hash -ne (Get-FileHash -LiteralPath $destConf).Hash) {
        Write-Warning "Your existing rtx.conf was kept. If the game looks wrong, replace it with the rtx.conf from this download."
    }
    Write-Host "Done: $($files.Count) files installed. Start the game as usual; Alt+X opens the Remix menu."
}
finally {
    Remove-Item -LiteralPath $work -Recurse -Force -ErrorAction SilentlyContinue
}
