#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
OUTPUT="${1:-$SCRIPT_DIR/../packaging/jmx-buttons.vsix}"

mkdir -p "$(dirname -- "$OUTPUT")"

cd "$SCRIPT_DIR"
# Pin the packager: newer vsce releases drop support for older Node.js.
npx --yes @vscode/vsce@4.1.1 package \
  --no-dependencies \
  --skip-license \
  --out "$OUTPUT"

printf 'Built %s\n' "$OUTPUT"
