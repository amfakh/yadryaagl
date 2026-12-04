#!/bin/bash
# Installs yadryaagl as a LaunchAgent that starts at login.
set -euo pipefail
cd "$(dirname "$0")"
./build.sh
dest="$HOME/Library/Application Support/yadryaagl"
label="com.amfakh.yadryaagl"
plist="$HOME/Library/LaunchAgents/$label.plist"
mkdir -p "$dest"
cp build/yadryaagl build/discord-bridge.exe "$dest/"
cat > "$plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$label</string>
  <key>ProgramArguments</key><array><string>$dest/yadryaagl</string></array>
  <key>RunAtLoad</key><true/>
  <key>KeepAlive</key><true/>
  <key>StandardErrorPath</key><string>$dest/yadryaagl.log</string>
</dict></plist>
PLIST
launchctl bootout "gui/$(id -u)/$label" 2>/dev/null || true
sleep 1
launchctl bootstrap "gui/$(id -u)" "$plist"
echo "installed; log: $dest/yadryaagl.log"
