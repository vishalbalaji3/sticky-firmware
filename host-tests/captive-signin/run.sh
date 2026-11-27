#!/bin/sh
# Builds and runs the captive-portal probe classifier tests. No device, no PlatformIO.
#
#   host-tests/captive-signin/run.sh
set -e
cd "$(dirname "$0")"
BUILD_DIR="${TMPDIR:-/tmp}/$(basename "${CXX:-c++}")-captive-signin-tests"
mkdir -p "$BUILD_DIR"
"${CXX:-c++}" -std=c++17 -Wall -Wextra -Werror -O2 test.cpp -o "$BUILD_DIR/test"
"$BUILD_DIR/test"
