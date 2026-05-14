#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: $0 BUCKET OBJECT_PREFIX" >&2
  exit 1
fi

bucket="$1"
prefix="$2"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
run_id="${GCS_UPLOAD_SWEEP_RUN_ID:-$(date -u +%Y%m%dT%H%M%SZ)}"
iterations="${GCS_UPLOAD_BENCH_ITERATIONS:-5}"
xml_endpoints="${GCS_UPLOAD_2G_MULTIPART_ENDPOINTS:-public directpath-pa.googleapis.com:443}"

run_multipart() {
  local chunk="$1"
  echo "== 2GiB top sweep multipart chunk=${chunk} endpoints=${xml_endpoints} run_id=${run_id} ==" >&2
  GCS_UPLOAD_SWEEP_RUN_ID="${run_id}" \
  GCS_UPLOAD_SWEEP_METHODS="multipart" \
  GCS_UPLOAD_SWEEP_APIS="http" \
  GCS_UPLOAD_SWEEP_ENDPOINTS="${xml_endpoints}" \
  GCS_UPLOAD_SWEEP_SIZES="2GiB" \
  GCS_UPLOAD_SWEEP_CHUNKS="${chunk}" \
  GCS_UPLOAD_SWEEP_MULTIPART_CHUNK="${chunk}" \
  GCS_UPLOAD_SWEEP_CONCURRENCIES="20" \
  GCS_UPLOAD_BENCH_ITERATIONS="${iterations}" \
  "${script_dir}/run_upload_sweep.sh" "${bucket}" "${prefix}"
}

run_compose_insert() {
  echo "== 2GiB top sweep compose-insert chunk=64MiB endpoint=public run_id=${run_id} ==" >&2
  GCS_UPLOAD_SWEEP_RUN_ID="${run_id}" \
  GCS_UPLOAD_SWEEP_METHODS="compose-insert" \
  GCS_UPLOAD_SWEEP_APIS="grpc" \
  GCS_UPLOAD_SWEEP_ENDPOINTS="public" \
  GCS_UPLOAD_SWEEP_SIZES="2GiB" \
  GCS_UPLOAD_SWEEP_CHUNKS="64MiB" \
  GCS_UPLOAD_SWEEP_CONCURRENCIES="20" \
  GCS_UPLOAD_BENCH_ITERATIONS="${iterations}" \
  "${script_dir}/run_upload_sweep.sh" "${bucket}" "${prefix}"
}

run_multipart 16MiB
run_multipart 64MiB
run_multipart 128MiB
run_compose_insert
