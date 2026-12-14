#!/bin/bash
set -euo pipefail
root=$(dirname "$(readlink -f -- "$0")")
exec python3 -I -B "$root/tools/patch_deb.py" "$@"
