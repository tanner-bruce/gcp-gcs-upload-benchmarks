#!/usr/bin/env bash
set -euo pipefail

if [[ $# -ne 2 ]]; then
  echo "Usage: $0 BUCKET OBJECT_PREFIX" >&2
  exit 1
fi

bucket="$1"
prefix="$2"
script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "${script_dir}/.." && pwd)"

if [[ -n "${GCS_READ_BENCH_BIN:-}" ]]; then
  bin="${GCS_READ_BENCH_BIN}"
elif [[ -n "${GCS_UPLOAD_BENCH_BIN:-}" ]]; then
  bin="${GCS_UPLOAD_BENCH_BIN}"
elif [[ -x "${repo_root}/build/gcs-upload-bench" ]]; then
  bin="${repo_root}/build/gcs-upload-bench"
elif [[ -x "${repo_root}/build-make/gcs-upload-bench" ]]; then
  bin="${repo_root}/build-make/gcs-upload-bench"
else
  bin="${repo_root}/build/gcs-upload-bench"
fi

read -r -a methods <<< "${GCS_READ_SWEEP_METHODS:-read parallel-read low-read xml-read xml-parallel-read}"
read -r -a apis <<< "${GCS_READ_SWEEP_APIS:-grpc http}"
read -r -a endpoints <<< "${GCS_READ_SWEEP_ENDPOINTS:-direct}"
read -r -a sizes <<< "${GCS_READ_SWEEP_SIZES:-4KiB 1MiB 512MiB}"
read -r -a chunks <<< "${GCS_READ_SWEEP_CHUNKS:-4KiB 1MiB 4MiB 16MiB 64MiB}"
read -r -a concurrencies <<< "${GCS_READ_SWEEP_CONCURRENCIES:-1 8 20}"

iterations="${GCS_READ_BENCH_ITERATIONS:-${GCS_UPLOAD_BENCH_ITERATIONS:-10}}"
channels="${GCS_READ_BENCH_CHANNELS:-${GCS_UPLOAD_BENCH_CHANNELS:-1}}"
run_id="${GCS_READ_SWEEP_RUN_ID:-$(date -u +%Y%m%dT%H%M%SZ)}"
continue_on_error="${GCS_READ_SWEEP_CONTINUE_ON_ERROR:-1}"
quick_exit="${GCS_READ_SWEEP_QUICK_EXIT:-1}"
run_timeout="${GCS_READ_SWEEP_TIMEOUT:-120}"
object_template="${GCS_READ_SWEEP_OBJECT_TEMPLATE:-}"
if [[ -z "${object_template}" ]]; then
  object_template='{prefix}/{size}'
fi
quick_exit_args=()
if [[ "${quick_exit}" == "1" ]]; then
  quick_exit_args=(--quick-exit)
fi
timeout_args=()
if [[ "${run_timeout}" != "0" ]]; then
  if command -v timeout >/dev/null 2>&1; then
    timeout_args=(timeout -k 10s "${run_timeout}")
  else
    echo "warning: timeout command not found; per-case timeout disabled" >&2
  fi
fi
extra_args=()
if [[ -n "${GCS_READ_BENCH_EXTRA_ARGS:-}" ]]; then
  read -r -a extra_args <<< "${GCS_READ_BENCH_EXTRA_ARGS}"
fi

if [[ ! -x "${bin}" ]]; then
  echo "benchmark binary not executable: ${bin}" >&2
  exit 1
fi

is_xml_method() {
  [[ "$1" == xml-* ]]
}

is_low_method() {
  [[ "$1" == low-* ]]
}

is_parallel_method() {
  [[ "$1" == *parallel-read ]]
}

is_directpath_alias() {
  local endpoint_lc="${1,,}"
  [[ "${endpoint_lc}" == "direct" || "${endpoint_lc}" == "directpath" || "${endpoint_lc}" == "direct-connect" || "${endpoint_lc}" == "directconnect" || "${endpoint_lc}" == "c2p" || "${endpoint_lc}" == "google-c2p" || "${endpoint_lc}" == google-c2p://* ]]
}

is_xml_directpath_pa() {
  local endpoint_lc="${1,,}"
  [[ "${endpoint_lc}" == "directpath-pa" || "${endpoint_lc}" == "directpath-pa.googleapis.com" || "${endpoint_lc}" == "directpath-pa.googleapis.com:443" ]]
}

size_to_bytes() {
  local value="${1//[[:space:]]/}"
  local number="${value%%[!0-9.]*}"
  local unit="${value#${number}}"
  unit="${unit,,}"
  local multiplier=1
  case "${unit}" in
    ""|b) multiplier=1 ;;
    k|kb|kib) multiplier=1024 ;;
    m|mb|mib) multiplier=$((1024 * 1024)) ;;
    g|gb|gib) multiplier=$((1024 * 1024 * 1024)) ;;
    *) echo "unknown size unit: ${unit}" >&2; exit 1 ;;
  esac
  awk -v n="${number}" -v m="${multiplier}" 'BEGIN { printf "%.0f", n * m }'
}
should_skip() {
  local method="$1"
  local api="$2"
  local endpoint="$3"
  local concurrency="$4"
  local size="$5"
  local chunk="$6"
  if (( $(size_to_bytes "${chunk}") > $(size_to_bytes "${size}") )); then
    echo "chunk size is larger than object size"
    return 0
  fi
  if ! is_parallel_method "${method}" && [[ "${concurrency}" != "${concurrencies[0]}" ]]; then
    echo "single-stream read uses first concurrency only"
    return 0
  fi
  if is_xml_method "${method}"; then
    if [[ "${api}" != "http" ]]; then
      echo "XML reads use the HTTP/XML API"
      return 0
    fi
    if is_directpath_alias "${endpoint}"; then
      echo "XML reads do not support google-c2p DirectPath aliases; use public or directpath-pa.googleapis.com:443"
      return 0
    fi
    return 1
  fi
  if [[ "${api}" != "grpc" ]]; then
    echo "non-XML reads use gRPC; use xml-read or xml-parallel-read for HTTP/XML"
    return 0
  fi
  if is_xml_directpath_pa "${endpoint}"; then
    echo "non-XML reads do not use the XML directpath-pa endpoint"
    return 0
  fi

  return 1
}

render_object() {
  local size="$1"
  local object="${object_template//\{prefix\}/${prefix}}"
  object="${object//\{size\}/${size}}"
  echo "${object}"
}

echo "== read sweep run_id=${run_id} iterations=${iterations} timeout=${run_timeout}s bin=${bin} ==" >&2
echo "== methods=${methods[*]} apis=${apis[*]} endpoints=${endpoints[*]} sizes=${sizes[*]} chunks=${chunks[*]} concurrencies=${concurrencies[*]} object_template=${object_template} ==" >&2

for size in "${sizes[@]}"; do
  object="$(render_object "${size}")"
  for chunk in "${chunks[@]}"; do
    for concurrency in "${concurrencies[@]}"; do
      for endpoint in "${endpoints[@]}"; do
        for api in "${apis[@]}"; do
          for method in "${methods[@]}"; do
            if reason="$(should_skip "${method}" "${api}" "${endpoint}" "${concurrency}" "${size}" "${chunk}")"; then
              echo "== skip method=${method} api=${api} endpoint=${endpoint} size=${size} chunk=${chunk} concurrency=${concurrency}: ${reason} ==" >&2
              continue
            fi

            echo "== method=${method} api=${api} endpoint=${endpoint} object=${object} size=${size} chunk=${chunk} concurrency=${concurrency} iterations=${iterations} ==" >&2
            cmd=(
              "${bin}"
              --bucket "${bucket}"
              --object "${object}"
              --size "${size}"
              --method "${method}"
              --api "${api}"
              --endpoint "${endpoint}"
              --chunk "${chunk}"
              --concurrency "${concurrency}"
              --channels "${channels}"
              --iterations "${iterations}"
              --json
            )
            cmd+=("${quick_exit_args[@]}")
            cmd+=("${extra_args[@]}")

            if "${timeout_args[@]}" "${cmd[@]}"; then
              :
            else
              status=$?
              echo "== error method=${method} api=${api} endpoint=${endpoint} size=${size} chunk=${chunk} concurrency=${concurrency} status=${status} ==" >&2
              if [[ "${continue_on_error}" != "1" ]]; then
                exit "${status}"
              fi
            fi
          done
        done
      done
    done
  done
done
