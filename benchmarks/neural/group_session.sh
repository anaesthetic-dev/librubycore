#!/usr/bin/env bash
# Run only in a fresh directory with the frozen V8 controller in legacy.h.
set -euo pipefail
export WIDE_EXPERIMENT=group
exec bash "$(dirname "$0")/wide_session.sh" "$@"
