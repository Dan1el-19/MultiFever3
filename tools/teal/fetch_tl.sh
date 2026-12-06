#!/bin/sh
# Downloads the pinned Teal compiler (tl.lua, MIT) into tools/teal/.cache/ and verifies its SHA-256.
# Usage: tools/teal/fetch_tl.sh   (needs curl and sha256sum)
set -eu
VERSION=0.24.8
SHA256=ddb28d177f057ebe4face7aa69d92e9f8ad9bd17004fa88c53ec9370f1862c29
DIR="$(dirname "$0")/.cache"
mkdir -p "$DIR"
curl -fsSL -o "$DIR/tl.lua" "https://raw.githubusercontent.com/teal-language/tl/v$VERSION/tl.lua"
echo "$SHA256  $DIR/tl.lua" | sha256sum -c -
