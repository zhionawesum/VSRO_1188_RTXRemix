# Removes only the files that install.ps1 added. rtx.conf, vsro_compat.ini and rtx-remix\ (your settings/captures) are kept.
param([string]$GameDir)
$ErrorActionPreference = 'Stop'

if (-not $GameDir) {
    if (Test-Path -LiteralPath (Join-Path $PSScriptRoot 'sro_client.exe')) { $GameDir = $PSScriptRoot }
    else { $GameDir = (Read-Host 'Full path of your Silkroad folder (contains sro_client.exe)').Trim('"', ' ') }
}
$manifest = Join-Path $GameDir 'vsro-remix-manifest.txt'
if (-not (Test-Path -LiteralPath $manifest)) { throw "No RTX Remix install made by this mod was found in '$GameDir'." }
$GameDir = (Resolve-Path -LiteralPath $GameDir).ProviderPath.TrimEnd('\')
if (Get-Process -Name 'sro_client', 'NvRemixBridge' -ErrorAction SilentlyContinue) {
    throw 'Silkroad is running. Close it and try again.'
}

foreach ($f in Get-Content -LiteralPath $manifest -Encoding UTF8) {
    if (-not $f -or $f -match '\.\.' -or [IO.Path]::IsPathRooted($f)) { continue }
    $p = Join-Path $GameDir $f
    if (Test-Path -LiteralPath $p) { Remove-Item -LiteralPath $p -Force }
}
# Remove folders under .trex only when they are empty.
$trex = Join-Path $GameDir '.trex'
if (Test-Path -LiteralPath $trex) {
    $dirs = @(Get-ChildItem -LiteralPath $trex -Recurse -Directory -Force | Sort-Object { $_.FullName.Length } -Descending) + (Get-Item -LiteralPath $trex -Force)
    foreach ($d in $dirs) {
        if (-not (Get-ChildItem -LiteralPath $d.FullName -Force)) { Remove-Item -LiteralPath $d.FullName -Force }
    }
}
$leaves = Join-Path $GameDir 'rtx-remix\mods\vsro_foliage'
if ((Test-Path -LiteralPath $leaves) -and -not (Get-ChildItem -LiteralPath $leaves -Force)) { Remove-Item -LiteralPath $leaves -Force }
Remove-Item -LiteralPath $manifest -Force
Write-Host 'RTX Remix removed. rtx.conf, vsro_compat.ini and the rtx-remix folder were kept, if present.'
