#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: $0 BUCKET OBJECT_PREFIX" >&2
  exit 1
fi

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
run_id="${GCS_UPLOAD_SWEEP_RUN_ID:-$(date -u +%Y%m%dT%H%M%SZ)}"
chunks=(16MiB 64MiB)

for chunk in "${chunks[@]}"; do
  echo "== 512MiB sweep chunk=${chunk} run_id=${run_id} ==" >&2
  GCS_UPLOAD_SWEEP_RUN_ID="${run_id}" \
  GCS_UPLOAD_SWEEP_SIZES="512MiB" \
  GCS_UPLOAD_SWEEP_CHUNKS="${chunk}" \
  GCS_UPLOAD_SWEEP_MULTIPART_CHUNK="${chunk}" \
  "${script_dir}/run_upload_sweep.sh" "$1" "$2"
done
