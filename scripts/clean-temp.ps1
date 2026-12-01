# Removes what VST plugins leave in the work temp folder (UNLEASHING_WORK_TEMP, see tests\work_temp.h), once it is a day old.
# Some plugins unpack a 13 MB helper (wwf*.tmp) and a folder with a GUID name every time they load, and never remove them.
# Only these known leftovers are removed. Anything else in the folder is left alone. Does nothing when the folder is not set or not there.
param([string]$Folder = $env:UNLEASHING_WORK_TEMP, [int]$Hours = 24)
if ([string]::IsNullOrEmpty($Folder) -or -not (Test-Path -LiteralPath $Folder)) { return }
$limit = (Get-Date).AddHours(-$Hours)
Get-ChildItem -LiteralPath $Folder -Force -File -Filter 'wwf*.tmp' -ErrorAction SilentlyContinue |
    Where-Object { $_.LastWriteTime -lt $limit } | Remove-Item -Force -ErrorAction SilentlyContinue
$known = @('images,langs', 'exp.zip', 'data', 'images', '')
Get-ChildItem -LiteralPath $Folder -Force -Directory -ErrorAction SilentlyContinue |
    Where-Object { $_.Name -match '^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$' -and $_.LastWriteTime -lt $limit } |
    ForEach-Object {
        $kind = (Get-ChildItem -LiteralPath $_.FullName -Force -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Name | Sort-Object) -join ','
        if ($known -contains $kind) { Remove-Item -LiteralPath $_.FullName -Recurse -Force -ErrorAction SilentlyContinue }
    }
