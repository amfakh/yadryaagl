#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
mkdir -p build
clang -O2 -Wall -Wextra -arch arm64 -arch x86_64 -o build/yadryaagl yadryaagl.c -lpthread
cp discord-bridge.exe build/
