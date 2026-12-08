# Using quirewise-deflate

## Add it to a CMake project

```cmake
find_package(QuirewiseDeflate 0.9 CONFIG REQUIRED)
target_link_libraries(my_tool PRIVATE Quirewise::Deflate)
```

## Inflate when the size is known

```c
#include "quirewise/deflate/deflate.h"

int unpack_zlib(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size)
{
    return qwdeflate_inflate_zlib(in, in_size, out, out_size);
}
```

## Inflate when the size is not known

```c
size_t capacity = 64 * 1024;
uint8_t *out = malloc(capacity);
size_t written = 0;
for (;;) {
    QwDeflateInflateStatus status = qwdeflate_inflate_raw_bounded(
        in, in_size, out, capacity, &written);
    if (status == QWDEFLATE_INFLATE_OK) break;
    if (status != QWDEFLATE_INFLATE_OUTPUT_FULL) return 0;  /* malformed */
    capacity *= 2;
    out = realloc(out, capacity);
}
```

`OUTPUT_FULL` means the input is valid so far; retrying with a larger buffer is
the intended pattern. `ERROR` means the stream itself is bad.

## Deflate

```c
size_t capacity = qwdeflate_zlib_bound(input_size);
uint8_t *out = malloc(capacity);
size_t out_size = 0;
if (!qwdeflate_deflate_zlib(in, in_size, out, capacity, &out_size)) { /* ... */ }
```

The encoder is a single-hash LZ77 pass over fixed Huffman codes, falling back to
stored blocks when that is not smaller. It is optimised for "valid stream, small
code" rather than for the best ratio; feed the output to any RFC 1951 inflater.
