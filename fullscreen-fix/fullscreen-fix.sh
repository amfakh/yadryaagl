#!/bin/bash
# Keeps macOS hot corners from firing while Petit Planet runs borderless fullscreen.
# Usage: ./fullscreen-fix.sh [corners|capture|uninstall]  (see "Fullscreen fix" in the README)
set -euo pipefail

label="com.amfakh.yaagl-fullscreen-fix"
plist="$HOME/Library/LaunchAgents/$label.plist"
dest="$HOME/Library/Application Support/yaagl-pp-extender"
saved="$dest/hotcorners.saved" # the user's hot corner modifiers; exists while they are changed
reg="$HOME/Library/Application Support/Yaagl PP OS/wineprefix/user.reg"

# True while the game runs: a command line naming the exe itself, with or without a Windows path.
game_running() {
    pgrep -if '(^|\\)PetitPlanet\.exe( |$)' >/dev/null
}

# Makes every hot corner need Command, after saving the current modifiers.
guard_corners() {
    for c in tl tr bl br; do
        echo "$c $(defaults read com.apple.dock "wvous-$c-modifier" 2>/dev/null || echo 0)"
    done >"$saved"
    for c in tl tr bl br; do
        defaults write com.apple.dock "wvous-$c-modifier" -int 1048576
    done
    killall Dock
}

# Puts the saved modifiers back, if they are changed.
restore_corners() {
    [[ -f $saved ]] || return 0
    while read -r c m; do
        defaults write com.apple.dock "wvous-$c-modifier" -int "$m"
    done <"$saved"
    rm "$saved"
    killall Dock
}

# Run by the LaunchAgent: follows the game until stopped.
watch() {
    trap 'restore_corners; exit 0' TERM INT
    while true; do
        if ! game_running; then
            restore_corners
        elif [[ ! -f $saved ]]; then
            guard_corners
        fi
        sleep 2 &
        wait $!
    done
}

# Adds or removes Wine's display capture setting in the prefix.
set_capture() {
    [[ -f $reg ]] || return 0
    ON=$1 perl -0pi -e 's/^"CaptureDisplaysForFullscreen"=.*\n//mg;
        s/^(\[Software\\\\Wine\\\\Mac Driver\].*\n(?:#.*\n)?)/$1"CaptureDisplaysForFullscreen"="y"\n/m
            if $ENV{ON}' "$reg"
}

mode="${1:-corners}"
case $mode in
watch)
    watch
    ;;
corners | capture | uninstall) ;;
*)
    echo "usage: $0 [corners|capture|uninstall]" >&2
    exit 1
    ;;
esac

# A running wineserver overwrites user.reg when it exits.
if game_running; then
    echo "close the game first" >&2
    exit 1
fi
if launchctl bootout "gui/$(id -u)/$label" 2>/dev/null; then sleep 1; fi
rm -f "$plist"

case $mode in
corners)
    set_capture ""
    mkdir -p "$dest"
    cp "$0" "$dest/fullscreen-fix.sh"
    cat >"$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$label</string>
  <key>ProgramArguments</key><array><string>$dest/fullscreen-fix.sh</string><string>watch</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardErrorPath</key><string>$dest/fullscreen-fix.log</string>
</dict></plist>
PLIST
    launchctl bootstrap "gui/$(id -u)" "$plist"
    ;;
capture)
    set_capture 1
    if ! grep -aq '^"CaptureDisplaysForFullscreen"="y"' "$reg"; then
        echo "could not enable display capture in $reg" >&2
        exit 1
    fi
    ;;
uninstall)
    set_capture ""
    rm -rf "$dest"
    ;;
esac
echo "done: $mode"
