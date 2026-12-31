#!/usr/bin/env bash
# Same single-worker lock, manifest and automatic checkpoints as V4 and V5.
set -euo pipefail
export WIDE_EXPERIMENT=split
exec bash "$(dirname "$0")/wide_session.sh" "$@"
