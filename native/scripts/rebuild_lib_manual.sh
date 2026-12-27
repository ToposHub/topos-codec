#!/bin/bash
# Compatibility entry point for callers expecting a versioned macOS dylib.
set -eu
out="${1:?usage: rebuild_lib_manual.sh OUTPUT_DIR [CFLAGS...]}"; shift
mkdir -p "$out"
out="$(cd "$out" && pwd)"
TOPOS_BUILD_OUT="$out" bash "$(dirname "$0")/build_release_repo.sh" "$@"
cp "$out/topos_codec.dylib" "$out/topos_codec.0.1.0.dylib"
install_name_tool -id @rpath/topos_codec.0.dylib "$out/topos_codec.0.1.0.dylib"
ln -sf topos_codec.0.1.0.dylib "$out/topos_codec.0.dylib"
