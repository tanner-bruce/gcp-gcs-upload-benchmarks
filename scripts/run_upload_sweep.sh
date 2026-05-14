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

if [[ -n "${GCS_UPLOAD_BENCH_BIN:-}" ]]; then
  bin="${GCS_UPLOAD_BENCH_BIN}"
elif [[ -x "${repo_root}/build/gcs-upload-bench" ]]; then
  bin="${repo_root}/build/gcs-upload-bench"
elif [[ -x "${repo_root}/build-make/gcs-upload-bench" ]]; then
  bin="${repo_root}/build-make/gcs-upload-bench"
else
  bin="${repo_root}/build/gcs-upload-bench"
fi

read -r -a methods <<< "${GCS_UPLOAD_SWEEP_METHODS:-insert write multipart compose-insert compose-write low-write low-bidi}"
read -r -a apis <<< "${GCS_UPLOAD_SWEEP_APIS:-grpc http}"
read -r -a endpoints <<< "${GCS_UPLOAD_SWEEP_ENDPOINTS:-public direct}"
read -r -a sizes <<< "${GCS_UPLOAD_SWEEP_SIZES:-64MiB 512MiB}"
read -r -a chunks <<< "${GCS_UPLOAD_SWEEP_CHUNKS:-4MiB 16MiB 64MiB}"
read -r -a concurrencies <<< "${GCS_UPLOAD_SWEEP_CONCURRENCIES:-4 20}"

iterations="${GCS_UPLOAD_BENCH_ITERATIONS:-5}"
low_message_size="${GCS_UPLOAD_SWEEP_LOW_MESSAGE_SIZE:-2MiB}"
xml_multipart_chunk="${GCS_UPLOAD_SWEEP_MULTIPART_CHUNK:-5MiB}"
channels="${GCS_UPLOAD_BENCH_CHANNELS:-1}"
run_id="${GCS_UPLOAD_SWEEP_RUN_ID:-$(date -u +%Y%m%dT%H%M%SZ)}"
continue_on_error="${GCS_UPLOAD_SWEEP_CONTINUE_ON_ERROR:-1}"
quick_exit="${GCS_UPLOAD_SWEEP_QUICK_EXIT:-1}"
run_timeout="${GCS_UPLOAD_SWEEP_TIMEOUT:-120}"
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
if [[ -n "${GCS_UPLOAD_BENCH_EXTRA_ARGS:-}" ]]; then
  read -r -a extra_args <<< "${GCS_UPLOAD_BENCH_EXTRA_ARGS}"
fi

if [[ ! -x "${bin}" ]]; then
  echo "benchmark binary not executable: ${bin}" >&2
  exit 1
fi

is_low_method() {
  [[ "$1" == low-* ]]
}

should_skip() {
  local method="$1"
  local api="$2"
  local endpoint="$3"
  local matrix_chunk="$4"
  if [[ "${method}" == "multipart" ]]; then
    if [[ "${matrix_chunk}" != "${chunks[0]}" ]]; then
      echo "XML multipart upload uses fixed chunk ${xml_multipart_chunk}"
      return 0
    fi
    if [[ "${api}" != "http" ]]; then
      echo "XML multipart upload uses the HTTP/XML API"
      return 0
    fi
    local endpoint_lc="${endpoint,,}"
    if [[ "${endpoint_lc}" == "direct" || "${endpoint_lc}" == "directpath" || "${endpoint_lc}" == "direct-connect" || "${endpoint_lc}" == "directconnect" || "${endpoint_lc}" == "c2p" || "${endpoint_lc}" == "google-c2p" || "${endpoint_lc}" == google-c2p://* ]]; then
      echo "XML multipart upload does not support google-c2p DirectPath aliases; use public or a concrete XML API host"
      return 0
    fi
    return 1
  fi
  if [[ "${api}" == "http" ]]; then
    echo "HTTP is only tested for XML multipart upload"
    return 0
  fi
  if [[ "${api}" == "grpc" && "${endpoint}" == "direct" ]]; then
    return 1
  fi
  if is_low_method "${method}" && [[ "${api}" != "grpc" ]]; then
    echo "low-level methods are raw grpc"
    return 0
  fi
  return 1
}

echo "== sweep run_id=${run_id} iterations=${iterations} timeout=${run_timeout}s bin=${bin} ==" >&2
echo "== methods=${methods[*]} apis=${apis[*]} endpoints=${endpoints[*]} sizes=${sizes[*]} chunks=${chunks[*]} xml_multipart_chunk=${xml_multipart_chunk} low_message_size=${low_message_size} concurrencies=${concurrencies[*]} ==" >&2

for size in "${sizes[@]}"; do
  for chunk in "${chunks[@]}"; do
    for concurrency in "${concurrencies[@]}"; do
      for endpoint in "${endpoints[@]}"; do
        for api in "${apis[@]}"; do
          for method in "${methods[@]}"; do
            run_chunk="${chunk}"
            if [[ "${method}" == "multipart" ]]; then
              run_chunk="${xml_multipart_chunk}"
            fi
            if reason="$(should_skip "${method}" "${api}" "${endpoint}" "${chunk}")"; then
              echo "== skip method=${method} api=${api} endpoint=${endpoint} size=${size} chunk=${chunk} concurrency=${concurrency}: ${reason} ==" >&2
              continue
            fi

            object="${prefix}/${run_id}/${method}/api-${api}/endpoint-${endpoint}/size-${size}/chunk-${run_chunk}/concurrency-${concurrency}"
            echo "== method=${method} api=${api} endpoint=${endpoint} size=${size} chunk=${run_chunk} concurrency=${concurrency} iterations=${iterations} ==" >&2

            cmd=(
              "${bin}"
              --bucket "${bucket}"
              --object "${object}"
              --size "${size}"
              --method "${method}"
              --api "${api}"
              --endpoint "${endpoint}"
              --chunk "${run_chunk}"
              --low-message-size "${low_message_size}"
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
