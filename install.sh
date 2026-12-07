#!/bin/bash
# Installs everything: the hot corner fix, Discord presence and the Wine photo upload fix.
# Usage: ./install.sh [corners|capture]  (the fullscreen fix mode)
set -euo pipefail
cd "$(dirname "$0")"
# First, because it refuses to run while the game is open.
./fullscreen-fix/fullscreen-fix.sh "${1:-corners}"
./yadryaagl/install.sh
./photo-upload-fix/fix-ntdll-iosb.py
