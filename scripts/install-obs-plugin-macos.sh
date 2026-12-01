#!/bin/bash
set -euo pipefail

if [[ $# -lt 1 || $# -gt 2 ]]; then
    echo "Usage: $0 /path/to/unleashing-obs.plugin [OBS plugins directory]" >&2
    exit 2
fi

bundle=$1
plugins_dir=${2:-"$HOME/Library/Application Support/obs-studio/plugins"}
destination="$plugins_dir/unleashing-obs.plugin"
plist="$bundle/Contents/Info.plist"
binary="$bundle/Contents/MacOS/unleashing-obs"

if [[ ! -f "$binary" ]] ||
   [[ $(/usr/bin/plutil -extract CFBundleIdentifier raw "$plist") != io.github.soramikan.unleashing-cross.obs ]]; then
    echo "Expected the Unleashing Cross OBS plugin bundle." >&2
    exit 1
fi
/usr/bin/codesign --verify --strict "$bundle"

mkdir -p "$plugins_dir"
lock="$plugins_dir/.unleashing-obs-install.lock"
if ! /usr/bin/shlock -p "$$" -f "$lock"; then
    echo "Another installer is using $plugins_dir" >&2
    exit 1
fi

staging=
cleanup() {
    if [[ -n "$staging" ]]; then
        if [[ -e "$backup" && ! -e "$destination" && ! -L "$destination" ]]; then
            if /bin/mv "$backup" "$destination"; then
                /bin/rm -rf "$staging"
            else
                echo "The previous plugin is still at $backup" >&2
            fi
        else
            /bin/rm -rf "$staging"
        fi
    fi
    /bin/rm -f "$lock"
}
trap cleanup EXIT
trap 'exit 130' INT
trap 'exit 143' TERM

staging=$(mktemp -d "$plugins_dir/.unleashing-obs.XXXXXX")
out="$staging/new.plugin"
backup="$staging/previous.plugin"

/usr/bin/ditto "$bundle" "$out"
/usr/bin/codesign --verify --strict "$out"
if [[ -L "$destination" || ( -e "$destination" && ! -d "$destination" ) ]]; then
    echo "Cannot replace $destination" >&2
    exit 1
fi
if [[ -d "$destination" ]]; then
    if [[ $(/usr/bin/plutil -extract CFBundleIdentifier raw "$destination/Contents/Info.plist") != io.github.soramikan.unleashing-cross.obs ]]; then
        echo "The existing bundle belongs to another plugin: $destination" >&2
        exit 1
    fi
    /bin/mv "$destination" "$backup"
fi
/bin/mv "$out" "$destination"
echo "Installed $destination"
