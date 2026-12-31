#!/usr/bin/env bash
# The serial runner owns the lock, checks the frozen reference and resumes cuts.
set -euo pipefail
export WIDE_EXPERIMENT=residual
exec bash "$(dirname "$0")/wide_session.sh" "$@"
