# Makes the zip to hand out (spec chapter 14). It contains no VST and no list of your VSTs.
#   Unleashing-<version>.zip    the program, the OBS plugin, the manual (PDF), the licenses, and
#     Unleashing-<version>-source.zip  the source and the licenses (spec 14.1), as one file inside
# The source is zipped on its own because development scripts lying next to the program made a
# virus checker score the zip higher (spec 2.18). Only the one outer zip is handed out.
#   -Version 1.00    the name of the folders and the zips. Same as the spec version and the version in the app
#   -NoZip           make the folders only (the source zip inside the program folder is still made)
#   -OutRoot <dir>   where the folders and the zip go. Default build\dist. Use another folder when someone runs
#                    the program from build\dist\Unleashing-<version>, so that folder is left as it is
param(
    [string]$Version = '1.00',
    [switch]$NoZip,
    [string]$OutRoot = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot

# Every string on screen must be in the language table, and text shown on screen must go through ja() (spec 2.145, 2.146)
& py -3 -I -X utf8 (Join-Path $root 'tools\i18n_extract.py')
if ($LASTEXITCODE -ne 0) { throw 'tools\i18n_extract.py found strings missing from the language table, or Japanese on screen that skips ja(). Run it with -v.' }
if ($OutRoot -eq '') { $OutRoot = Join-Path $root 'build\dist' }
New-Item -ItemType Directory -Force $OutRoot | Out-Null
$app = Join-Path $OutRoot "Unleashing-$Version"
$source = Join-Path $OutRoot "Unleashing-$Version-source"

# Do not delete a folder the program is running from
$running = Get-Process -Name Unleashing -ErrorAction SilentlyContinue | Where-Object { $_.Path -and $_.Path.StartsWith($app + '\', [StringComparison]::OrdinalIgnoreCase) }
if ($running) { throw "Unleashing is running from $app. Close it first." }

foreach ($folder in $app, $source) {
    if (Test-Path $folder) { Remove-Item $folder -Recurse -Force }
    New-Item -ItemType Directory -Force $folder | Out-Null
}

function Copy-Tree([string]$from, [string]$to, [string[]]$excludeDirs = @(), [string[]]$excludeFiles = @()) {
    $args = @($from, $to, '/E', '/NFL', '/NDL', '/NJH', '/NJS', '/NP')
    if ($excludeDirs.Count -gt 0) { $args += '/XD'; $args += $excludeDirs }
    if ($excludeFiles.Count -gt 0) { $args += '/XF'; $args += $excludeFiles }
    & robocopy @args | Out-Null
    if ($LASTEXITCODE -ge 8) { throw "robocopy failed: $from" }
}

function Write-WithVersion([string]$from, [string]$to, [bool]$bom) {
    $text = [IO.File]::ReadAllText($from, [Text.Encoding]::UTF8).Replace('@VERSION@', $Version)
    [IO.File]::WriteAllText($to, $text, (New-Object Text.UTF8Encoding($bom)))
}

$juce = Join-Path $root 'external\JUCE'

# Both zips carry the licenses and the notice, so each one is complete when passed on alone
function Add-Licenses([string]$to) {
    $licenses = Join-Path $to 'licenses'
    New-Item -ItemType Directory -Force $licenses | Out-Null
    Write-WithVersion (Join-Path $root 'docs\notice.txt') (Join-Path $licenses 'NOTICE.txt') $false
    # No markdown in the zips (spec 2.130): the license texts keep their words under a .txt name
    Copy-Item (Join-Path $juce 'LICENSE.md') (Join-Path $licenses 'JUCE-LICENSE.txt')
    Copy-Item (Join-Path $juce 'modules\juce_gui_extra\native\typescript\webview-interop\LICENSE-AGPL.md') (Join-Path $licenses 'AGPL-3.0.txt')
    Copy-Item (Join-Path $juce 'modules\juce_audio_devices\native\asio\LICENSE.txt') (Join-Path $licenses 'ASIO-LICENSE.txt')
    Copy-Item (Join-Path $juce 'modules\juce_audio_processors_headless\format_types\VST3_SDK\LICENSE.txt') (Join-Path $licenses 'VST3-SDK-LICENSE.txt')
    Copy-Item (Join-Path $root 'external\obs-studio\COPYING') (Join-Path $licenses 'GPL-2.0.txt')
    $codecs = Join-Path $juce 'modules\juce_audio_formats\codecs'
    Copy-Item (Join-Path $codecs 'flac\Flac Licence.txt') (Join-Path $licenses 'FLAC-LICENSE.txt')
    Copy-Item (Join-Path $codecs 'ogg\COPYING') (Join-Path $licenses 'OGG-LICENSE.txt')
    Copy-Item (Join-Path $codecs 'vorbis\COPYING') (Join-Path $licenses 'VORBIS-LICENSE.txt')
    Copy-Item (Join-Path $codecs 'opus\opus\COPYING') (Join-Path $licenses 'OPUS-LICENSE.txt')
    Copy-Item (Join-Path $codecs 'opus\opusfile\COPYING') (Join-Path $licenses 'OPUSFILE-LICENSE.txt')
    Copy-Item (Join-Path $codecs 'opus\libopusenc\COPYING') (Join-Path $licenses 'LIBOPUSENC-LICENSE.txt')
    $gpl3 = Join-Path $root 'docs\licenses\GPL-3.0.txt'
    if (-not (Test-Path $gpl3)) { throw 'docs\licenses\GPL-3.0.txt is missing. The zips must not be handed out without it.' }
    Copy-Item $gpl3 (Join-Path $licenses 'GPL-3.0.txt')
}

# --- The program --------------------------------------------------------------------------
Copy-Item (Join-Path $root 'build\app\Unleashing_artefacts\Release\Unleashing.exe') $app
# The helper that attaches the add-on for "send as a Windows microphone" (spec 8.5). It carries the add-on DLL inside
$helper = Join-Path $root 'build\micrelay\UnleashingMicRelay.exe'
if (-not (Test-Path $helper)) { throw 'build\micrelay\UnleashingMicRelay.exe is missing. Run scripts\build-micrelay.cmd first.' }
Copy-Item $helper $app
Copy-Tree (Join-Path $root 'build\obs\package\unleashing-obs') (Join-Path $app 'obs-plugin\unleashing-obs')
Copy-Item (Join-Path $root 'scripts\install-obs-plugin-dist.cmd') (Join-Path $app 'install-obs-plugin.cmd')
# The illustrated manual (spec 2.120). It is the only how-to in the zip: the text how-to (docs\howto-ja.txt)
# is no longer handed out (spec 2.121). Built by docs\manual\tools\build.py. In the zip it is named with three
# Japanese characters (the word for "manual") + .pdf, written as codes so this script stays ASCII.
$manualName = -join @([char]0x8AAC, [char]0x660E, [char]0x66F8) + '.pdf'
$manualSrc = Join-Path $root ('docs\manual\Unleashing-' + $Version + '-' + $manualName)
if (-not (Test-Path -LiteralPath $manualSrc)) { throw "docs\manual\Unleashing-$Version-(manual).pdf is missing. Run docs\manual\tools\build.py first." }
Copy-Item -LiteralPath $manualSrc (Join-Path $app $manualName)
# The sample skin (spec 2.69): every colour and shape of the default skin. Written by test_ui --write-skin-sample.
# The name is the four katakana for "sample" (spec 2.133, the word the manual uses), written as codes so this script stays ASCII.
$sampleWord = -join @([char]0x30B5, [char]0x30F3, [char]0x30D7, [char]0x30EB)
$sampleName = $sampleWord + '.unleashing-skin'
$sample = Join-Path $root ('docs\skins\' + $sampleName)
if (-not (Test-Path -LiteralPath $sample)) { throw 'docs\skins\(sample).unleashing-skin is missing. Run test_ui --write-skin-sample first.' }
New-Item -ItemType Directory -Force (Join-Path $app 'skins') | Out-Null
Copy-Item -LiteralPath $sample (Join-Path $app ('skins\' + $sampleName))
# The sample skin pack (spec 2.105): images for all 12 parts. Also written by test_ui --write-skin-sample.
$packName = $sampleWord + (-join @([char]0x30D1, [char]0x30C3, [char]0x30AF)) + '.unleashing-skinpack'
$pack = Join-Path $root ('docs\skins\' + $packName)
if (-not (Test-Path -LiteralPath $pack)) { throw 'docs\skins\(sample pack).unleashing-skinpack is missing. Run test_ui --write-skin-sample first.' }
Copy-Item -LiteralPath $pack (Join-Path $app ('skins\' + $packName))
# The premium skin pack sample (spec 2.106). Also written by test_ui --write-skin-sample. The name is three Japanese characters.
$neonName = -join @([char]0x30CD, [char]0x30AA, [char]0x30F3) + '.unleashing-skinpack'
$neon = Join-Path $root ('docs\skins\' + $neonName)
if (-not (Test-Path -LiteralPath $neon)) { throw 'docs\skins\(neon).unleashing-skinpack is missing. Run test_ui --write-skin-sample first.' }
Copy-Item -LiteralPath $neon (Join-Path $app ('skins\' + $neonName))
# Only these three go into skins. The samples were renamed in spec 2.133, so an old copy left in docs\skins
# would also go into the source zip: stop if anything else is there
$known = @($sampleName, $packName, $neonName)
$others = @(Get-ChildItem -LiteralPath (Join-Path $root 'docs\skins') -File | Where-Object { $known -notcontains $_.Name })
if ($others.Count -gt 0) { $others | ForEach-Object { 'OLD SKIN FILE: ' + $_.FullName }; throw 'docs\skins has files that are not the three samples' }
# Files that go next to the program exactly as they are, name and contents (spec 2.132): the text file that says
# where to send bug reports. They are kept in docs\zip-root so this script does not need their Japanese names
$zipRoot = Join-Path $root 'docs\zip-root'
$extras = @(Get-ChildItem -LiteralPath $zipRoot -File -ErrorAction SilentlyContinue)
if ($extras.Count -eq 0) { throw 'docs\zip-root is empty. The text about where to send bug reports must be in the zip.' }
foreach ($f in $extras) {
    $to = Join-Path $app $f.Name
    Copy-Item -LiteralPath $f.FullName $to
    if ((Get-FileHash -LiteralPath $to).Hash -ne (Get-FileHash -LiteralPath $f.FullName).Hash) { throw "copy changed: $($f.Name)" }
}
Add-Licenses $app

# The only script next to the program is the one that installs the OBS plugin
$scripts = Get-ChildItem $app -Recurse -File | Where-Object { $_.Extension -in '.cmd', '.bat', '.ps1', '.py', '.vbs', '.js' -and $_.FullName -ne (Join-Path $app 'install-obs-plugin.cmd') }
if ($scripts) { $scripts | ForEach-Object { 'SCRIPT: ' + $_.FullName }; throw 'scripts found next to the program' }

# --- The source (spec 14.1). docs\evidence holds the list of your own VSTs and is never included.
# __pycache__ holds compiled Python that Python writes by itself. An old one kept the path of the work folder
# (found in the 1.00 zip of 2026-11-19, spec 2.131), so it never goes in
foreach ($folder in 'src', 'tests', 'scripts') {
    Copy-Tree (Join-Path $root $folder) (Join-Path $source $folder) @('__pycache__')
}
# tools\mic_bridge is the prototype of spec 8.5. It is not what we hand out (src\micrelay is), and its cmd files
# stop Windows Audio and write the registry, which only raises the virus checker's score (spec 2.18)
Copy-Tree (Join-Path $root 'tools') (Join-Path $source 'tools') @('mic_bridge', '__pycache__')
Copy-Item (Join-Path $root 'CMakeLists.txt') $source
Copy-Item (Join-Path $root 'docs\build-notes.txt') (Join-Path $source 'BUILD.txt')
New-Item -ItemType Directory -Force (Join-Path $source 'docs') | Out-Null
# The development notes in docs (the spec and how to make skins) are not handed out (spec 2.130).
# The manual only points skin makers to the samples in the skins folder
Copy-Item (Join-Path $root 'docs\notice.txt') (Join-Path $source 'docs\notice.txt')
Copy-Tree (Join-Path $root 'docs\skins') (Join-Path $source 'docs\skins')
$juceOut = Join-Path $source 'external\JUCE'
New-Item -ItemType Directory -Force $juceOut | Out-Null
Copy-Item (Join-Path $juce 'CMakeLists.txt'), (Join-Path $juce 'LICENSE.md') $juceOut
Copy-Tree (Join-Path $juce 'modules') (Join-Path $juceOut 'modules')
Copy-Tree (Join-Path $juce 'extras\Build') (Join-Path $juceOut 'extras\Build')
Copy-Tree (Join-Path $root 'external\FST') (Join-Path $source 'external\FST')
$obsOut = Join-Path $source 'external\obs-studio'
Copy-Tree (Join-Path $root 'external\obs-studio\libobs') (Join-Path $obsOut 'libobs')
Copy-Item (Join-Path $root 'external\obs-studio\COPYING') $obsOut
Add-Licenses $source

# No markdown in either one (spec 2.130). The explanations (README) inside JUCE are left out; the license
# texts keep their words under a .txt name. The build does not read any of them
foreach ($folder in $app, $source) {
    Get-ChildItem $folder -Recurse -File | Where-Object { $_.Extension -eq '.md' } | ForEach-Object {
        if ($_.BaseName -match '^readme$') {
            Remove-Item -LiteralPath $_.FullName -Force
        } else {
            $txt = [IO.Path]::ChangeExtension($_.FullName, '.txt')
            if (Test-Path -LiteralPath $txt) { throw "cannot rename to .txt, the name is taken: $txt" }
            Rename-Item -LiteralPath $_.FullName -NewName ([IO.Path]::GetFileName($txt))
        }
    }
    $left = Get-ChildItem $folder -Recurse -File | Where-Object { $_.Extension -eq '.md' }
    if ($left) { $left | ForEach-Object { 'MARKDOWN: ' + $_.FullName }; throw 'markdown files found' }
}

# Nothing private may be inside either one
foreach ($folder in $app, $source) {
    $leaks = Get-ChildItem $folder -Recurse -File | Where-Object {
        $inside = $_.FullName.Substring($folder.Length)
        # Case-sensitive for build: JUCE's own extras\Build folder has to be in the source.
        $_.Extension -in '.vst3', '.jsonl', '.pyc' -or $inside -match 'evidence' -or $inside -match '__pycache__' -or $inside -cmatch '\\build\\'
    }
    if ($leaks) { $leaks | ForEach-Object { 'LEAK: ' + $_.FullName }; throw 'private files found' }
}

foreach ($folder in $app, $source) {
    $files = Get-ChildItem $folder -Recurse -File
    "folder: $folder ($([math]::Round(($files | Measure-Object Length -Sum).Sum / 1MB)) MB, $(($files | Measure-Object).Count) files)"
}

# The source goes into the program folder as one zip, so only one file is handed out (spec 2.18)
$inner = Join-Path $app "Unleashing-$Version-source.zip"
Compress-Archive -Path $source -DestinationPath $inner -CompressionLevel Optimal
"source zip inside: $inner ($([math]::Round((Get-Item $inner).Length / 1MB)) MB)"
$separate = $source + '.zip'
if (Test-Path $separate) { Remove-Item $separate -Force }   # left by the earlier way of handing out two zips

if (-not $NoZip) {
    $zip = $app + '.zip'
    if (Test-Path $zip) { Remove-Item $zip -Force }
    Compress-Archive -Path $app -DestinationPath $zip -CompressionLevel Optimal
    "zip: $zip ($([math]::Round((Get-Item $zip).Length / 1MB)) MB)"
    '  SHA-256 ' + (Get-FileHash $zip -Algorithm SHA256).Hash
}
exit 0  # robocopy leaves 1 behind when it copied something
