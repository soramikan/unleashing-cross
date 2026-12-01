# Installs the OBS plugin where OBS looks for it. Needs no administrator rights. OBS must be closed.
#   -Uninstall   removes only the plugin's own folder
param([switch]$Uninstall)
$target = 'C:\ProgramData\obs-studio\plugins\unleashing-obs'
$package = Join-Path (Split-Path -Parent $PSScriptRoot) 'build\obs\package\unleashing-obs'
if (Get-Process obs64 -ErrorAction SilentlyContinue) {
    Write-Output 'OBS is running. Close it first.'
    exit 1
}
if ($Uninstall) {
    Remove-Item $target -Recurse -Force -ErrorAction SilentlyContinue
    Write-Output "removed: $target"
    exit 0
}
New-Item -ItemType Directory -Force -Path $target | Out-Null
Copy-Item (Join-Path $package '*') $target -Recurse -Force
Get-ChildItem $target -Recurse -File | ForEach-Object { $_.FullName }
