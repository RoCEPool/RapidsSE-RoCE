#!/usr/bin/env bash
set -euo pipefail
ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
BUILD_DIR="$ROOT_DIR/build/classes"
mkdir -p "$BUILD_DIR"
javac -encoding UTF-8 -d "$BUILD_DIR" \
  "$ROOT_DIR/src/com/rapidsagent/jdbc/JdbcBridge.java"
echo "$BUILD_DIR"
