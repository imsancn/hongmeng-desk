#!/usr/bin/env bash
# Previous entry point. The combined archive now includes VP8 encoding and decoding.
set -euo pipefail
exec bash "$(dirname "$0")/build-vpx.sh" "$@"
