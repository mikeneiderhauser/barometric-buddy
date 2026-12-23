#!/usr/bin/env bash
# Release notes for one tag: its CHANGELOG.md section ("## vX.Y.Z" up to the next "## ") plus install text.
# Used by .github/workflows/build.yml (new releases) and release-notes.yml (rewrite existing ones).
# usage: release_notes.sh <tag> <CHANGELOG.md> <owner/repo>
set -euo pipefail
tag="$1"; changelog="$2"; repo="$3"
pages="https://${repo%%/*}.github.io/${repo#*/}/"
section=$(awk -v h="## ${tag}" '$0==h{f=1;next} f&&/^## /{exit} f' "$changelog" 2>/dev/null || true)
if [ -n "$section" ]; then
  echo "## What's new"
  echo "$section"
  echo
fi
echo "## Install"
echo
echo "**New unit:** follow the [quick start guide](https://github.com/${repo}/blob/main/docs/quick-start.md):"
echo "install with the [browser flasher](${pages}) (Chrome or Edge), or"
echo "\`python -m esptool write-flash 0x0 barobuddy-<board>.factory.bin\`."
echo
echo "**Update:** units check for new releases daily and offer them under *System → Firmware update*."
echo "To upload by hand, use \`barobuddy-esp32s3-n16r8.bin\` (ESP32-S3 N16R8) or \`barobuddy-esp32dev.bin\`"
echo "(classic ESP32), not the \`.factory.bin\`."
# .elf debug symbols are attached since v0.1.7
if [ "$(printf '%s\n' v0.1.7 "$tag" | sort -V | head -1)" = v0.1.7 ]; then
  echo
  echo "The \`.elf\` files are debug symbols for decoding a unit's crash report (\`/api/crash/dump\`)."
fi
