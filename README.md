# GCS transfer benchmark

Small C++ benchmark app for comparing Google Cloud Storage upload and read paths from a GCP VM or pod.

It compares:

- high-level `google-cloud-cpp` `Client::InsertObject`
- high-level `google-cloud-cpp` `Client::WriteObject`
- temp `InsertObject` parts plus `ComposeObject`
- temp `WriteObject` parts plus `ComposeObject`
- real GCS XML API multipart uploads
- raw low-level `google.storage.v2.Storage.WriteObject` gRPC
- raw low-level `google.storage.v2.Storage.BidiWriteObject` gRPC
- high-level `google-cloud-cpp` `Client::ReadObject`
- parallel range reads for large-object bandwidth tests
- XML API `GET` range reads, including `directpath-pa.googleapis.com:443`
- raw low-level `google.storage.v2.Storage.ReadObject` gRPC
- public endpoints and gRPC DirectPath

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

High-level gRPC, high-level HTTP, and raw gRPC paths use Google Application Default Credentials through the Google Cloud C++ libraries and gRPC.

XML API paths use a bearer token directly. Token source order:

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

The principal needs the relevant GCS permissions, including `storage.objects.create` for normal uploads, `storage.multipartUploads.create` for XML multipart uploads, and `storage.objects.get` for read benchmarks.

## Basic upload examples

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

## Basic read examples

Read benchmarks expect the target object to already exist. Upload methods append `.iter-N` to the object name, but read methods use `--object` exactly. Porque claro, otherwise latency tests would benchmark missing objects, which is a very silly sport.

Create one small and one large object for read tests:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/4KiB \
  --size 4KiB \
  --method write \
  --api grpc \
  --endpoint public \
  --overwrite \
  --no-iteration-suffix \
  --iterations 1

./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/512MiB \
  --size 512MiB \
  --method write \
  --api grpc \
  --endpoint public \
  --overwrite \
  --no-iteration-suffix \
  --iterations 1
```

Small-object latency through high-level gRPC public endpoint:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/4KiB \
  --size 4KiB \
  --method read \
  --api grpc \
  --endpoint public \
  --iterations 100 \
  --json
```

Small-object latency through gRPC DirectPath:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/4KiB \
  --size 4KiB \
  --method read \
  --api grpc \
  --endpoint direct \
  --iterations 100 \
  --json
```

Large-object bandwidth with concurrent range reads:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/512MiB \
  --size 512MiB \
  --method parallel-read \
  --api grpc \
  --endpoint direct \
  --chunk 16MiB \
  --concurrency 20 \
  --iterations 5 \
  --json
```

XML API range read through the standard public endpoint:

```bash
GCS_UPLOAD_BENCH_ACCESS_TOKEN="$(gcloud auth print-access-token)" \
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/512MiB \
  --size 512MiB \
  --method xml-read \
  --api http \
  --endpoint public \
  --iterations 5 \
  --json
```

Parallel XML API range reads through `directpath-pa.googleapis.com:443`:

```bash
GCS_UPLOAD_BENCH_ACCESS_TOKEN="$(gcloud auth print-access-token)" \
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/512MiB \
  --size 512MiB \
  --method xml-parallel-read \
  --api http \
  --endpoint directpath-pa.googleapis.com:443 \
  --chunk 16MiB \
  --concurrency 20 \
  --iterations 5 \
  --json
```

Raw low-level gRPC `ReadObject`:

```bash
./build/gcs-upload-bench \
  --bucket my-bucket \
  --object bench/read/512MiB \
  --size 512MiB \
  --method low-read \
  --endpoint public \
  --iterations 5 \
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
| `read` | One high-level `Client::ReadObject` range read. Good for small-object latency or single-stream bandwidth. |
| `parallel-read` | Concurrent high-level `Client::ReadObject` range reads. Good for large-object bandwidth. |
| `xml-read` | One XML API authenticated `GET` range read using curl. |
| `xml-parallel-read` | Concurrent XML API authenticated `GET` range reads using curl. |
| `low-read` | Raw generated gRPC `Storage::ReadObject` server-streaming RPC. |

`parallel-composite` and `compose-multipart` are accepted aliases for `compose-insert`. `multipart` means XML multipart. `download` is accepted as an alias for `read`. Sí, names matter.

## Endpoints

| CLI value | Endpoint |
|---|---|
| `public` | `storage.googleapis.com` for high-level clients and XML, `storage.googleapis.com:443` for raw gRPC. |
| `direct` | gRPC DirectPath via `google-c2p:///storage.googleapis.com`. |
| `directpath-pa.googleapis.com:443` | XML URL remains `https://storage.googleapis.com`, but curl connects to `directpath-pa.googleapis.com:443`. |
| custom URI/host | Passed through for the selected transport. |

DirectPath requires a suitable GCP environment and resolver support in the gRPC dependency build. XML methods do not support `google-c2p` DirectPath aliases; use `public` or a concrete XML host such as `directpath-pa.googleapis.com:443`.

## Output

With `--json`, the app prints one JSON object per iteration:

```json
{"iteration":1,"method":"write","api":"grpc","endpoint":"storage.googleapis.com","bytes":1073741824,"chunk_size":67108864,"concurrency":20,"parts":1,"compose_calls":0,"seconds":12.345678,"mib_per_second":82.94,"object":"bench/write.iter-1"}
```

For read methods, `bytes` is the number of bytes actually returned by GCS. Without `--json`, it prints key-value lines.

## Sweep scripts

Quick upload matrix over public and gRPC DirectPath:

```bash
scripts/run_matrix.sh my-bucket bench/gcs-grpc-repro 1GiB
```

Larger upload sweep across methods, APIs, endpoints, object sizes, chunk sizes, and concurrency:

```bash
scripts/run_upload_sweep.sh my-bucket bench/gcs-upload-sweep > upload-sweep.jsonl
```

Upload sweep defaults:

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

Read sweep across latency and bandwidth-oriented methods:

```bash
scripts/run_read_sweep.sh my-bucket bench/read > read-sweep.jsonl
```

The read sweep assumes objects exist at `${prefix}/${size}` by default, for example `bench/read/4KiB` and `bench/read/512MiB`. Override naming with `GCS_READ_SWEEP_OBJECT_TEMPLATE`; it supports `{prefix}` and `{size}` placeholders.

Read sweep defaults:

- methods: `read parallel-read low-read xml-read xml-parallel-read`
- APIs: `grpc http`
- endpoints: `public direct directpath-pa.googleapis.com:443`
- requested read sizes: `4KiB 1MiB 512MiB`
- chunks/ranges: `4MiB 16MiB 64MiB`
- concurrency: `1 8 20`; single-stream methods only use the first value
- iterations: `10`
- per-case timeout: `120s`

Focused 512MiB upload sweep over `16MiB` and `64MiB` chunks:

```bash
scripts/run_512m_chunk_sweep.sh my-bucket bench/gcs-512m-sweep > sweep-512m.jsonl
```

Focused 2GiB upload sweep for the strongest observed options:

```bash
scripts/run_2g_top_sweep.sh my-bucket bench/gcs-2g-top > sweep-2g-top.jsonl
```

Useful upload overrides:

```bash
GCS_UPLOAD_SWEEP_METHODS=multipart
GCS_UPLOAD_SWEEP_ENDPOINTS="public directpath-pa.googleapis.com:443"
GCS_UPLOAD_SWEEP_SIZES=2GiB
GCS_UPLOAD_SWEEP_CHUNKS=128MiB
GCS_UPLOAD_SWEEP_MULTIPART_CHUNK=128MiB
GCS_UPLOAD_SWEEP_CONCURRENCIES=20
GCS_UPLOAD_BENCH_BIN=/path/to/gcs-upload-bench
```

Useful read overrides:

```bash
GCS_READ_SWEEP_METHODS="read parallel-read xml-parallel-read"
GCS_READ_SWEEP_ENDPOINTS="public direct directpath-pa.googleapis.com:443"
GCS_READ_SWEEP_SIZES="4KiB 512MiB 2GiB"
GCS_READ_SWEEP_CHUNKS="4MiB 16MiB 64MiB"
GCS_READ_SWEEP_CONCURRENCIES="1 8 20"
GCS_READ_SWEEP_OBJECT_TEMPLATE="{prefix}/{size}"
```

## Notes

- Composite uploads can compose at most `32` components per call, so the app uses a compose tree for larger part counts.
- Temporary compose objects are deleted by default after compose. Use `--no-cleanup` if you need to inspect them.
- By default the app uses `IfGenerationMatch(0)` to avoid overwriting objects. Use `--overwrite` for repeated fixed object names.
- Upload methods append `.iter-N` to `--object` unless `--no-iteration-suffix` is set.
- Payload data is generated in memory using a deterministic byte pattern.
- Read methods issue byte ranges from offset `0` for `--size` bytes. If the object is smaller, GCS may return fewer bytes and the output `bytes` reflects that.
- `parallel-read` and `xml-parallel-read` split `--size` into `--chunk` ranges and run up to `--concurrency` reads at once.
- Raw low-level gRPC writes are capped at `2MiB` per message by the GCS v2 API.
- Sweep scripts pass `--quick-exit` by default to avoid benchmark-process destructor crashes after successful JSON output. Set `GCS_UPLOAD_SWEEP_QUICK_EXIT=0` or `GCS_READ_SWEEP_QUICK_EXIT=0` to disable it.
