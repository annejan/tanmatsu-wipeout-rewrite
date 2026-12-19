#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Anne Jan Brouwer
# SPDX-License-Identifier: MIT
#
# Writes metadata/LICENSE for the app repository: the overview (LICENSE), then
# the text of every licence in the binary. Give it a folder with <SPDX id>.txt
# for those that no file of this repository uses.
#   tools/mklicense.sh <folder>
set -euo pipefail
cd "$(dirname "$0")/.."
{
    cat LICENSE
    for id in MIT BSD-2-Clause BSD-3-Clause Apache-2.0 Unlicense CC0-1.0; do
        printf '\n\n==============================================================================\n%s\n==============================================================================\n\n' "$id"
        if [ -f "LICENSES/$id.txt" ]; then cat "LICENSES/$id.txt"; else cat "$1/$id.txt"; fi
    done
} > metadata/LICENSE
