#!/bin/sh
# Linux entry point: ./bootstrap.sh [release|debug]
set -e
command -v cmake >/dev/null || { echo "cmake 3.28+ not found" >&2; exit 1; }
exec cmake "-DPRESET=${1:-release}" -P "$(dirname "$0")/bootstrap.cmake"
