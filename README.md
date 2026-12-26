# Quirewise DEFLATE

A standalone **DEFLATE codec** (RFC 1951, RFC 1950 zlib, RFC 1952 gzip) in ISO
C11, with **zero dependencies**.

Fifth package in the [Quirewise](https://github.com/Quirewise) codec family,
after `quirewise-jbig2`, `quirewise-ccitt`, `quirewise-jpeg` and
`quirewise-bzip2`. It exists because PNG needs it: extracting PNG without
first extracting DEFLATE would have dragged the whole legacy compression
module along.

## Scope

| Feature | Status |
|---|---|
| RFC 1951 raw inflate — stored, fixed Huffman, dynamic Huffman | yes |
| RFC 1951 raw inflate with OUTPUT_FULL retry semantics | yes |
| RFC 1951 deflate — stored blocks | yes |
| RFC 1951 deflate — LZ77 + fixed Huffman, stored fallback | yes |
| RFC 1950 zlib inflate/deflate with Adler-32 | yes |
| RFC 1952 gzip inflate with CRC-32 and ISIZE, header fields, FHCRC | yes |
| CRC-32 and Adler-32 | yes |
| deflate64, gzip multi-member, zlib dictionaries | no — rejected |

## API

```c
#include "quirewise/deflate/deflate.h"

/* exact-size inflate */
if (!qwdeflate_inflate_zlib(data, size, out, out_size)) { /* malformed */ }

/* unknown output size: grow and retry when the status says OUTPUT_FULL */
size_t written = 0;
QwDeflateInflateStatus status =
    qwdeflate_inflate_zlib_bounded(data, size, out, capacity, &written);

/* encode: reserve qwdeflate_*_bound(input_size) bytes first */
qwdeflate_deflate_zlib(in, in_size, out, qwdeflate_zlib_bound(in_size), &out_size);
```

The ABI is versioned through `QUIREWISE_DEFLATE_ABI_VERSION` /
`qwdeflate_abi_version()`.

## Build

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

## Command line tool

```sh
deflatecmd --encode zlib input.bin output.zlib
deflatecmd --decode zlib output.zlib restored.bin --size 12000
deflatecmd --decode gzip archive.gz restored.bin --size 12000
deflatecmd --version
```

Exit codes: `0` ok, `2` usage, `4` format, `5` io, `6` resource.

## Tests

| Suite | What it proves |
|---|---|
| `quirewise_deflate_test` | the RFC 1951/1950/1952 vectors carried over from the host package: stored/fixed/dynamic streams, bounded inflate status, CRC/Adler, encoder round trips |
| `quirewise_deflate_fuzz_smoke` | every truncation point and random mutations never crash and never write past the caller's buffer |
| `quirewise_deflate_tool` | CLI round trips, and Python's `zlib` accepts our zlib and raw streams |

The last check matters: it proves interoperability with a reference
implementation rather than only self-consistency.

## Licence

Apache-2.0. See [LICENSE](LICENSE) and [SECURITY.md](SECURITY.md).
