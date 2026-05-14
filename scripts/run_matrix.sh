#!/usr/bin/env bash
set -euo pipefail

if [[ $# -lt 2 || $# -gt 3 ]]; then
  echo "Usage: $0 BUCKET OBJECT_PREFIX [SIZE]" >&2
  exit 1
fi

bucket="$1"
prefix="$2"
size="${3:-1GiB}"
bin="${GCS_UPLOAD_BENCH_BIN:-./build/gcs-upload-bench}"
iterations="${GCS_UPLOAD_BENCH_ITERATIONS:-3}"
chunk="${GCS_UPLOAD_BENCH_CHUNK:-16MiB}"
concurrency="${GCS_UPLOAD_BENCH_CONCURRENCY:-20}"
low_message_size="${GCS_UPLOAD_BENCH_LOW_MESSAGE_SIZE:-2MiB}"

methods=(insert write compose-insert compose-write low-write low-bidi)
endpoints=(public direct)

for endpoint in "${endpoints[@]}"; do
  for method in "${methods[@]}"; do
    api="grpc"
    object="${prefix}/${method}-${endpoint}"
    echo "== method=${method} endpoint=${endpoint} size=${size} ==" >&2
    "${bin}" \
      --bucket "${bucket}" \
      --object "${object}" \
      --size "${size}" \
      --method "${method}" \
      --api "${api}" \
      --endpoint "${endpoint}" \
      --chunk "${chunk}" \
      --concurrency "${concurrency}" \
      --low-message-size "${low_message_size}" \
      --iterations "${iterations}" \
      --json
  done
done
