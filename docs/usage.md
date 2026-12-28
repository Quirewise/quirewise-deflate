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

## Resumable, checkpointed stream inflate (M7)

`qwdeflate_inflate_stream()` always starts at the first block.  Large
sequential sources (for example PNG IDAT) need random row access and early
stop, so `qwdeflate_inflate_stream_resumable()` adds:

- `QwDeflateStreamControlOptions`: the same read/write/cancel/max_output/
  cancel_interval fields as `QwDeflateStreamOptions`, plus
  `checkpoint`/`checkpoint_user`/`checkpoint_interval` and
  `stop`/`stop_user`.  The old options struct and entry point are unchanged
  (ABI 1).
- A `QwDeflateResumeState` captured at DEFLATE block boundaries: the 32 KiB
  history window, `window_pos`, cumulative `total_output`, Adler-32 state
  (`adler_a`/`adler_b`), absolute `stream_offset` (byte offset in the
  compressed stream the read callback delivered from its first byte,
  including any zlib header) and `bit_skip` (0..7 bits already used in the
  byte at `stream_offset`).
- `checkpoint` is called after all output up to the boundary has been flushed
  to the write callback, at most once per `checkpoint_interval` output bytes
  (0 selects 4 MiB).  Checkpoints occur only where a block boundary exists; a
  single-block stream therefore yields none.
- `stop` is polled at block boundaries after flushing.  A non-zero return
  stops cleanly: the call returns `QW_STATUS_OK` with
  `QW_DEFLATE_RESUME_FLAG_STOPPED`, and `out_resume` is the exact state for a
  later call.  `QW_DEFLATE_RESUME_FLAG_COMPLETE` reports that the whole stream
  was decoded and the zlib Adler-32/trailing-byte checks passed.
- Resuming passes a previous `QwDeflateResumeState` (or NULL) and a reader
  positioned at `stream_offset`.  The zlib header is skipped; Adler-32 is
  seeded from the checkpoint and still verified when the end is reached.  A
  stopped call does not validate the Adler-32 trailer of the unconsumed suffix.
- `*out_written` is cumulative output (including output before the checkpoint
  on a resumed call), not just this call's bytes.  `out_resume`/`out_flags`
  are filled on success and failure when non-NULL.

Memory: the state is a fixed 32 KiB window plus small scalar fields and the
decoder's fixed I/O buffers; it never grows with the stream.  The caller owns
the checkpoint list and decides how many to retain.

```c
QwDeflateStreamControlOptions o;
QwDeflateResumeState resume;   /* from an earlier call */
uint32_t flags = 0;
uint64_t written = 0;
memset(&o, 0, sizeof(o));
o.struct_size = sizeof(o);
o.wrapper = QW_DEFLATE_STREAM_ZLIB;
o.read = my_read;  o.read_user = &reader;   /* reader positioned at resume.stream_offset */
o.write = my_write; o.write_user = &writer;
o.checkpoint = my_checkpoint; o.checkpoint_user = &list;
o.checkpoint_interval = 8u * 1024u * 1024u;
o.stop = my_stop; o.stop_user = &state;     /* return 1 after the target row */
status = qwdeflate_inflate_stream_resumable(&o, &resume, &resume, &flags, &written);
```

Verification: `ctest --test-dir <build> -R quirewise_deflate` runs the
checkpoint/resume tests (`tests/inflate_resume_test.c`), covering multi-block
stored and fixed-Huffman streams, resume-to-end, early stop at a boundary,
cumulative output accounting and invalid resume states.
