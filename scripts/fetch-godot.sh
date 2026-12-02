#!/usr/bin/env bash
# Downloads an official Godot editor build and prints the path of its executable.
# CI uses it to get the Godot versions that the integration tests run against.
#
#   XO_GODOT="$(scripts/fetch-godot.sh 4.4.1)" scripts/dev.sh
#
# The second argument is the directory to download into (default .godot-bin).
set -euo pipefail
VERSION="${1:?usage: fetch-godot.sh VERSION [DIR]}"
DIR="${2:-.godot-bin}"
TAG="$VERSION-stable"

case "$(uname -s)" in
    Darwin) ASSET="Godot_v${TAG}_macos.universal.zip"; EXE="Godot.app/Contents/MacOS/Godot" ;;
    Linux)
        case "$(uname -m)" in
            aarch64|arm64) ARCH=arm64 ;;
            *) ARCH=x86_64 ;;
        esac
        ASSET="Godot_v${TAG}_linux.${ARCH}.zip"; EXE="Godot_v${TAG}_linux.${ARCH}" ;;
    MINGW*|MSYS*|CYGWIN*)
        case "${PROCESSOR_ARCHITECTURE:-AMD64}" in
            ARM64) ASSET="Godot_v${TAG}_windows_arm64.exe.zip"; EXE="Godot_v${TAG}_windows_arm64_console.exe" ;;
            *) ASSET="Godot_v${TAG}_win64.exe.zip"; EXE="Godot_v${TAG}_win64_console.exe" ;;
        esac ;;
    *) echo "fetch-godot.sh: unsupported OS $(uname -s)" >&2; exit 1 ;;
esac

DEST="$DIR/$TAG"
if [ ! -e "$DEST/$EXE" ]; then
    mkdir -p "$DEST"
    curl -fsSL --retry 3 -o "$DEST/$ASSET" "https://github.com/godotengine/godot/releases/download/$TAG/$ASSET"
    # unzip keeps the executable bit and the macOS app bundle; python is the fallback.
    if command -v unzip >/dev/null 2>&1; then
        unzip -q -o "$DEST/$ASSET" -d "$DEST"
    else
        python3 -c 'import sys, zipfile; zipfile.ZipFile(sys.argv[1]).extractall(sys.argv[2])' "$DEST/$ASSET" "$DEST"
    fi
    rm -f "$DEST/$ASSET"
    chmod +x "$DEST/$EXE" 2>/dev/null || true
fi
cd "$DEST"
case "$(uname -s)" in
    # xo.exe is a Windows program, so give it C:/... and not the MSYS /c/... path.
    MINGW*|MSYS*|CYGWIN*) echo "$(pwd -W)/$EXE" ;;
    *) echo "$(pwd)/$EXE" ;;
esac
