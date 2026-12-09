# xzseek — random-access reads from `.xz` files

`xzseek` is a small C library (used by the log-archival service) that maps an
uncompressed offset to the `Block` containing it via the `.xz` `Index` and
decodes only that Block. The public API is declared in [`xzseek.h`](xzseek.h)
and is stable:

```c
int xzseek_open(xzseek **out, const char *path);
uint64_t xzseek_size(const xzseek *z);
int xzseek_read(xzseek *z, uint64_t offset, uint8_t *buf, size_t len, size_t *got);
void xzseek_close(xzseek *z);
const char *xzseek_strerror(int err);
```

The error codes (`XZS_OK`, `XZS_ERR_IO`, `XZS_ERR_FORMAT`, `XZS_ERR_CORRUPT`,
`XZS_ERR_UNSUPPORTED`, `XZS_ERR_MEM`, `XZS_ERR_ARG`) and their numeric values
are part of the ABI and must not change.

## Build

```sh
# Plain optimized build of liblzma (decoder only) + xzseek-cli
./build.sh build/plain

# AddressSanitizer + UBSan build
SANITIZE=1 ./build.sh build/asan
```

`build.sh` builds the in-tree liblzma static library with CMake and links
`xzseek-cli` from `xzseek-cli.c`, `xzseek.c` and `xzs_block.c`.

`repro.sh` runs the original incident reproductions (the `samples/` files
under ASan and a 24 MiB single-Block random read) and is the quick
smoke test.

## Design

The original implementation allocated output and input buffers sized by the
Index records (`malloc(iter->block.uncompressed_size)`,
`malloc(iter->block.total_size)`). A forged Index could therefore request
tens of TiB (ASan abort / `XZS_ERR_MEM`), and the decode loop could stop as
soon as the caller-sized output buffer was full, skipping end-of-stream and
integrity-Check verification — so tampered files were silently accepted.

The rewritten implementation has two read paths:

1. **Monotonic sequential sweep** (`xzseek_read` called with offsets
   `0, got, got+...`): a `lzma_stream_decoder` with `LZMA_CONCATENATED` and a
   512 MiB decoder memory limit, driven through fixed 64 KiB input/output
   staging buffers. This performs exactly the validation of `xz -t`,
   including Block Checks, the `lzma_index_hash` comparison of decoded Block
   sizes against the Index Records, Stream Footer/CRC checks, Stream Padding
   and concatenated Streams. Each byte is decoded once, so sequential CPU
   time is within a few percent of direct liblzma streaming.

2. **Index-guided random access** (any other offset): `xzs_block_extract()`
   reads the (at most 1024-byte) Block Header directly, decodes the Block with
   fixed-size chunk buffers, discards the prefix before the requested offset
   and copies only the requested slice. The Index Record sizes are passed to
   the Block decoder so it verifies them against what is actually decoded;
   the Block is always decoded to completion so its Check is verified. A
   custom `lzma_allocator` rejects individual allocations above 512 MiB,
   bounding forged LZMA2 dictionaries. No buffer is ever sized from an Index
   value. A read may span several Blocks and several Streams; the iterator
   walks them in file order.

Every content/format/validation failure on a file that was opened as an xz
container is reported as `XZS_ERR_CORRUPT` (the random path only ever returns
`XZS_OK` or `XZS_ERR_CORRUPT` for file-content problems); genuine `pread`
failures keep `XZS_ERR_IO`.

Memory footprint for a 24 MiB single-Block file with a few tens-of-KiB random
reads is dominated by the LZMA2 dictionary (1 MiB for a preset-1 stream) plus
fixed buffers; measured peak RSS of the QA harness is about 4–5.5 MiB
(limit 10 MiB).

## QA scripts

- `test_xzseek.py` — builds the plain/ASan harnesses, generates a corpus
  (multi-block, multi-stream concatenations with padding, all check types,
  empty streams, a 24 MiB single Block and ~60 mutations) and runs a
  1152-check matrix: byte-exact sequential reads at window sizes 1…1 MiB and
  randomized/boundary reads against `xz -dc` references for every good file
  (plain + ASan), corruption-code and sanitizer checks for every
  `tests/files/bad-*.xz` and `samples/index-*.xz`, RSS and CPU-ratio gates.
- `fuzz_xzseek.py [N]` — differential mutation fuzzing under ASan/UBSan:
  random mutations of valid files, cross-checked against `xz -t`, exercising
  both the sequential CLI and the in-process random-read contract.
- `xzs_test.c` — C test harness (`seq`, `seqbench`, `rand`, `crand`, `rss`
  modes) used by the Python drivers.
- `xzs_bench.c` — minimal direct-liblzma streaming baseline for the CPU
  comparison.
- `sweep_seq.sh` — sweeps a directory through `xzseek-cli -t`.

The upstream xz test suite (`ctest` in a CMake build with testing enabled)
does not build or reference `extra/xzseek`; these files are additive.
