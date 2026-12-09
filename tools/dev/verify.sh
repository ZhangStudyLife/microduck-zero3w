#!/usr/bin/env bash
set -euo pipefail

if ! command -v python3 >/dev/null; then
    printf '%s\n' '[FAIL] Python 3.11+ is required on PATH.' >&2
    exit 1
fi
exec python3 -X utf8 "$(dirname -- "$0")/verify.py" "$@"
