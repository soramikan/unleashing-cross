# Makes a separate portable copy of OBS for testing, so the real OBS settings and scenes are never touched.
#   -Source  an installed or unpacked OBS folder
#   -Name    folder name under build\ for the copy
#   -UseInstalledPlugin  do not put the plugin in the copy, so the one in C:\ProgramData\obs-studio\plugins is used
#   -Clap    settings for the hand clap check: 1280x720 at 60 fps and two separate audio tracks
param(
    [string]$Source = 'C:\Program Files\obs-studio',
    [string]$Name = 'obs-portable-32.2.2',
    [switch]$UseInstalledPlugin,
    [switch]$Clap
)
$root = Split-Path -Parent $PSScriptRoot
$target = Join-Path $root "build\$Name"
$package = Join-Path $root 'build\obs\package\unleashing-obs'

if (-not (Test-Path (Join-Path $target 'bin\64bit\obs64.exe'))) {
    robocopy $Source $target /E /NFL /NDL /NJH /NJS /NP | Out-Null
}
New-Item -ItemType File -Force -Path (Join-Path $target 'portable_mode.txt') | Out-Null

# The plugin goes in the copy's own plugin folder unless the real install location is being checked.
$ownDll = Join-Path $target 'obs-plugins\64bit\unleashing-obs.dll'
$ownData = Join-Path $target 'data\obs-plugins\unleashing-obs'
if ($UseInstalledPlugin) {
    Remove-Item $ownDll -Force -ErrorAction SilentlyContinue
    Remove-Item $ownData -Recurse -Force -ErrorAction SilentlyContinue
} else {
    New-Item -ItemType Directory -Force -Path (Join-Path $target 'obs-plugins\64bit') | Out-Null
    New-Item -ItemType Directory -Force -Path (Join-Path $ownData 'locale') | Out-Null
    Copy-Item (Join-Path $package 'bin\64bit\unleashing-obs.dll') $ownDll -Force
    Copy-Item (Join-Path $package 'data\locale\*') (Join-Path $ownData 'locale\') -Force
}

$config = Join-Path $target 'config\obs-studio'
$profile = Join-Path $config 'basic\profiles\unl'
$scenes = Join-Path $config 'basic\scenes'
$websocket = Join-Path $config 'plugin_config\obs-websocket'
$recordings = Join-Path $target 'recordings'
foreach ($d in @($profile, $scenes, $websocket, $recordings)) {
    New-Item -ItemType Directory -Force -Path $d | Out-Null
}

$utf8 = New-Object System.Text.UTF8Encoding($false)
$general = @"
[General]
FirstRun=false
EnableAutoUpdates=false
InfoIncrement=999
LastVersion=999999999

[Basic]
Profile=unl
ProfileDir=unl
SceneCollection=unl
SceneCollectionFile=unl
ConfigOnNewProfile=false
"@
[IO.File]::WriteAllText((Join-Path $config 'global.ini'), $general, $utf8)
[IO.File]::WriteAllText((Join-Path $config 'user.ini'), $general, $utf8)

$basic = @"
[General]
Name=unl

[Output]
Mode=Simple

[SimpleOutput]
FilePath=$($recordings -replace '\\', '/')
RecFormat2=mkv
RecQuality=Stream
VBitrate=1500
StreamEncoder=x264
ABitrate=160

[Video]
BaseCX=640
BaseCY=360
OutputCX=640
OutputCY=360
FPSType=0
FPSCommon=30

[Audio]
SampleRate=48000
ChannelSetup=Stereo
"@
if ($Clap) {
    $basic = @"
[General]
Name=unl

[Output]
Mode=Advanced

[AdvOut]
RecType=Standard
RecFilePath=$($recordings -replace '\\', '/')
RecFormat2=mkv
RecTracks=3
RecEncoder=obs_x264
RecAudioEncoder=ffmpeg_aac
Encoder=obs_x264
TrackIndex=1
Track1Bitrate=320
Track2Bitrate=320

[Video]
BaseCX=1280
BaseCY=720
OutputCX=1280
OutputCY=720
FPSType=0
FPSCommon=60

[Audio]
SampleRate=48000
ChannelSetup=Stereo
"@
    [IO.File]::WriteAllText((Join-Path $profile 'recordEncoder.json'), '{"bitrate":15000,"preset":"veryfast","rate_control":"CBR"}', $utf8)
}
[IO.File]::WriteAllText((Join-Path $profile 'basic.ini'), $basic, $utf8)

$collection = '{"current_scene":"unl","current_program_scene":"unl","name":"unl","scene_order":[{"name":"unl"}],"sources":[{"id":"scene","versioned_id":"scene","name":"unl","settings":{"id_counter":0,"items":[]}}]}'
[IO.File]::WriteAllText((Join-Path $scenes 'unl.json'), $collection, $utf8)

$ws = '{"alerts_enabled":false,"auth_required":false,"first_load":false,"server_enabled":true,"server_password":"","server_port":4466}'
[IO.File]::WriteAllText((Join-Path $websocket 'config.json'), $ws, $utf8)

"ready: $target"
