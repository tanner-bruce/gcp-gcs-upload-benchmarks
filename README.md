# GCS upload benchmark

Small C++ benchmark app for comparing Google Cloud Storage upload paths from a GCP VM or pod.

It compares:

- high-level `google-cloud-cpp` `Client::InsertObject`
- high-level `google-cloud-cpp` `Client::WriteObject`
- temp `InsertObject` parts plus `ComposeObject`
- temp `WriteObject` parts plus `ComposeObject`
- real GCS XML API multipart uploads
- raw low-level `google.storage.v2.Storage.WriteObject` gRPC
- raw low-level `google.storage.v2.Storage.BidiWriteObject` gRPC
- public endpoints, gRPC DirectPath, and XML multipart via `directpath-pa.googleapis.com:443`

## Dependencies

Dependencies are installed with vcpkg in manifest mode from `vcpkg.json`. The manifest pulls in `google-cloud-cpp` with the `storage`, `storage-grpc`, and `oauth2` features, plus gRPC, protobuf, curl, and OpenSSL. It pins `google-cloud-cpp` to `2.33.0` and `opentelemetry-cpp` to `1.18.0` to avoid a current vcpkg/OpenTelemetry header mismatch on macOS.

On a fresh Linux VM:

```bash
git clone https://github.com/microsoft/vcpkg.git ~/vcpkg
~/vcpkg/bootstrap-vcpkg.sh

cd gcs-grpc-reproduction
~/vcpkg/vcpkg install
```

Configure and build:

```bash
cmake --preset vcpkg-release
cmake --build --preset vcpkg-release
```

If your vcpkg checkout is not at `~/vcpkg`, configure manually:

```bash
cmake -S . -B build \
  -GNinja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_TOOLCHAIN_FILE=/path/to/vcpkg/scripts/buildsystems/vcpkg.cmake
cmake --build build
```

On macOS, if Homebrew GNU binutils are ahead of Apple tools in `PATH`, force Apple `ar` and `ranlib`:

```bash
cmake --preset vcpkg-release \
  -DCMAKE_AR=/usr/bin/ar \
  -DCMAKE_RANLIB=/usr/bin/ranlib
cmake --build --preset vcpkg-release
```

## Authentication

High-level gRPC and raw gRPC paths use Google Application Default Credentials through the Google Cloud C++ libraries and gRPC.

XML multipart uses a bearer token directly. Token source order:

1. `GCS_UPLOAD_BENCH_ACCESS_TOKEN`, if set.
2. Google Application Default Credentials via `google-cloud-cpp` OAuth2 token generation.

For example:

```bash
GCS_UPLOAD_BENCH_ACCESS_TOKEN="$(gcloud auth print-access-token)" \
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/xml-multipart \
  --size 2GiB \
  --method multipart \
  --api http \
  --endpoint public \
  --chunk 64MiB \
  --concurrency 20 \
  --json
```

The principal needs the relevant GCS permissions, including `storage.objects.create` for normal uploads and `storage.multipartUploads.create` for XML multipart uploads.

## Basic examples

High-level gRPC `WriteObject` through the public endpoint:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/write-public \
  --size 1GiB \
  --method write \
  --api grpc \
  --endpoint public \
  --chunk 64MiB \
  --iterations 3 \
  --json
```

High-level gRPC `WriteObject` through DirectPath:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/write-direct \
  --size 1GiB \
  --method write \
  --api grpc \
  --endpoint direct \
  --chunk 64MiB \
  --iterations 3 \
  --json
```

XML API multipart upload through the standard public endpoint:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/xml-multipart-public \
  --size 2GiB \
  --method multipart \
  --api http \
  --endpoint public \
  --chunk 64MiB \
  --concurrency 20 \
  --iterations 3 \
  --json
```

XML API multipart upload while connecting to `directpath-pa.googleapis.com:443`:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/xml-multipart-directpath-pa \
  --size 2GiB \
  --method multipart \
  --api http \
  --endpoint directpath-pa.googleapis.com:443 \
  --chunk 64MiB \
  --concurrency 20 \
  --iterations 3 \
  --json
```

Temp `InsertObject` parts plus compose:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/compose-insert \
  --size 2GiB \
  --method compose-insert \
  --api grpc \
  --endpoint public \
  --chunk 64MiB \
  --concurrency 20 \
  --iterations 3 \
  --json
```

Raw low-level bidirectional `BidiWriteObject`:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/low-bidi-public \
  --size 1GiB \
  --method low-bidi \
  --endpoint public \
  --low-message-size 2MiB \
  --iterations 3 \
  --json
```

## Methods

| Method | What it does |
|---|---|
| `insert` | One high-level `Client::InsertObject` to the final object. |
| `write` | One high-level `Client::WriteObject` stream to the final object. |
| `compose-insert` | Split payload into temp objects uploaded via `InsertObject`, then compose. |
| `compose-write` | Split payload into temp objects uploaded via `WriteObject`, then compose. |
| `multipart` | Real GCS XML API multipart upload. |
| `low-write` | Raw generated gRPC `Storage::WriteObject` stream. |
| `low-bidi` | Raw generated gRPC `Storage::BidiWriteObject` stream. |

`parallel-composite` and `compose-multipart` are accepted aliases for `compose-insert`. `multipart` means XML multipart. Sí, names matter.

## Endpoints

| CLI value | Endpoint |
|---|---|
| `public` | `storage.googleapis.com` for high-level clients and XML, `storage.googleapis.com:443` for raw gRPC. |
| `direct` | gRPC DirectPath via `google-c2p:///storage.googleapis.com`. |
| `directpath-pa.googleapis.com:443` | XML multipart URL remains `https://storage.googleapis.com`, but curl connects to `directpath-pa.googleapis.com:443`. |
| custom URI/host | Passed through for the selected transport. |

DirectPath requires a suitable GCP environment and resolver support in the gRPC dependency build.

## Output

With `--json`, the app prints one JSON object per iteration:

```json
{"iteration":1,"method":"write","api":"grpc","endpoint":"storage.googleapis.com","bytes":1073741824,"chunk_size":67108864,"concurrency":20,"parts":1,"compose_calls":0,"seconds":12.345678,"mib_per_second":82.94,"object":"bench/write.iter-1"}
```

Without `--json`, it prints key-value lines.

## Sweep scripts

Quick matrix over public and gRPC DirectPath:

```bash
scripts/run_matrix.sh my-bucket bench/gcs-grpc-repro 1GiB
```

Larger sweep across methods, APIs, endpoints, object sizes, chunk sizes, and concurrency:

```bash
scripts/run_upload_sweep.sh my-bucket bench/gcs-upload-sweep > sweep.jsonl
```

Defaults:

- methods: `insert write multipart compose-insert compose-write low-write low-bidi`
- APIs: `grpc http`; `http` is only used for XML multipart
- endpoints: `public direct`
- object sizes: `64MiB 512MiB`
- chunk sizes: `4MiB 16MiB 64MiB` for non-multipart uploads
- XML multipart chunk size: `5MiB`
- concurrency: `4 20`
- iterations: `5`
- low-level raw gRPC message size: `2MiB`
- per-case timeout: `120s`

The sweep skips unsupported combinations. XML multipart runs only with `--api http`, and gRPC DirectPath aliases are skipped for XML multipart. A concrete XML host such as `directpath-pa.googleapis.com:443` is allowed.

Focused 512MiB sweep over `16MiB` and `64MiB` chunks:

```bash
scripts/run_512m_chunk_sweep.sh my-bucket bench/gcs-512m-sweep > sweep-512m.jsonl
```

Focused 2GiB sweep for the strongest observed options:

```bash
scripts/run_2g_top_sweep.sh my-bucket bench/gcs-2g-top > sweep-2g-top.jsonl
```

Useful overrides:

```bash
GCS_UPLOAD_SWEEP_METHODS=multipart
GCS_UPLOAD_SWEEP_ENDPOINTS="public directpath-pa.googleapis.com:443"
GCS_UPLOAD_SWEEP_SIZES=2GiB
GCS_UPLOAD_SWEEP_CHUNKS=128MiB
GCS_UPLOAD_SWEEP_MULTIPART_CHUNK=128MiB
GCS_UPLOAD_SWEEP_CONCURRENCIES=20
GCS_UPLOAD_BENCH_BIN=/path/to/gcs-upload-bench
```

## Notes

- Composite uploads can compose at most `32` components per call, so the app uses a compose tree for larger part counts.
- Temporary compose objects are deleted by default after compose. Use `--no-cleanup` if you need to inspect them.
- By default the app uses `IfGenerationMatch(0)` to avoid overwriting objects. Use `--overwrite` for repeated fixed object names.
- Payload data is generated in memory using a deterministic byte pattern.
- Raw low-level gRPC writes are capped at `2MiB` per message by the GCS v2 API.
- Sweep scripts pass `--quick-exit` by default to avoid benchmark-process destructor crashes after successful JSON output. Set `GCS_UPLOAD_SWEEP_QUICK_EXIT=0` to disable it.
