#!/usr/bin/env bash
# Fetches third-party code that is not stored in the repository.
set -euo pipefail
cd "$(dirname "$0")/.."
GODOT_CPP_TAG="${GODOT_CPP_TAG:-godot-4.4-stable}"
if [ ! -d third_party/godot-cpp ]; then
    git clone --depth 1 --branch "$GODOT_CPP_TAG" https://github.com/godotengine/godot-cpp third_party/godot-cpp
fi
