#!/usr/bin/env bash
set -euo pipefail
bootstrap=$(realpath "$1")
audit="$bootstrap/.release/kernel-ci/publication.json"
output=$(realpath -m "$2")
python3 "$bootstrap/.release/kernel-ci/promote.py" --bootstrap "$bootstrap" \
    --audit "$audit" --scratch "$output"
