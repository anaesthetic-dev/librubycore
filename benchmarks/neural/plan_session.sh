#!/usr/bin/env bash
# Share the V4 serial runner, lock, resume and manifest checks.
set -euo pipefail
export WIDE_EXPERIMENT=plan
exec bash "$(dirname "$0")/wide_session.sh" "$@"
