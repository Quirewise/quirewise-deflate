#ifndef QUIREWISE_DEFLATE_H
#define QUIREWISE_DEFLATE_H

/*
 * DEFLATE codec, first-party implementation.
 *
 * Zero dependencies: the translation units under src/ use only the C standard
 * library. No zlib, miniz or libdeflate code is linked.
 *
 * Coverage:
 *   RFC 1951 (raw DEFLATE)  - inflate and deflate, fixed and dynamic Huffman,
 *                             stored blocks; bounded inflate reports
 *                             OUTPUT_FULL instead of guessing a size
 *   RFC 1950 (zlib wrapper) - inflate and deflate, Adler-32 verified
 *   RFC 1952 (gzip wrapper) - inflate (single member), CRC-32 verified
 *   RFC 1952 header rules   - optional name/comment/extra fields and FHCRC
 *   checksums               - CRC-32 (IEEE) and Adler-32
 *
 * Not provided: deflate64, gzip multi-member concatenation, encryption, and
 * zlib dictionary support.
 */

#include "quirewise/types/status.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped only for ABI-incompatible changes to the declarations below. */
#define QUIREWISE_DEFLATE_ABI_VERSION 1u

uint32_t qwdeflate_abi_version(void);

/* CRC-32 (IEEE 802.3, reflected, init/xor 0xffffffff). */
uint32_t qwdeflate_crc32(const void *data, size_t size);

/* Adler-32 (RFC 1950, modulo 65521). */
uint32_t qwdeflate_adler32(const void *data, size_t size);

/* Upper bounds. SIZE_MAX means the bound would overflow size_t. */
size_t qwdeflate_raw_stored_bound(size_t input_size);
size_t qwdeflate_zlib_stored_bound(size_t input_size);
size_t qwdeflate_raw_bound(size_t input_size);
size_t qwdeflate_zlib_bound(size_t input_size);

/* Raw RFC 1951 inflate; output_size is the exact expected decompressed size.
 * Returns QW_STATUS_OK, or a negative QwStatus (ERR_FORMAT). */
QwStatus qwdeflate_inflate_raw(const uint8_t *input, size_t input_size,
                          uint8_t *output, size_t output_size);

/* Raw RFC 1951 inflate into a caller-owned buffer. The complete stream must
 * consume all input; out_size reports the bytes written. A buffer that is too
 * small reports QW_STATUS_ERR_RESOURCE_LIMIT with the bytes written so far. */
QwStatus qwdeflate_inflate_raw_bounded(
    const uint8_t *input, size_t input_size, uint8_t *output,
    size_t output_capacity, size_t *out_size);

/* RFC 1950 zlib, Adler-32 verified. Exact-size variant returns QwStatus. */
QwStatus qwdeflate_inflate_zlib(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_size);
QwStatus qwdeflate_inflate_zlib_bounded(
    const uint8_t *input, size_t input_size, uint8_t *output,
    size_t output_capacity, size_t *out_size);

/* RFC 1952 gzip, CRC-32 and ISIZE verified. Exact-size variant returns QwStatus. */
QwStatus qwdeflate_inflate_gzip(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_size);

/* Callback-driven, constant-memory inflate.  The reader supplies compressed
 * bytes a piece at a time (0 read bytes means end of stream); the writer
 * receives decompressed bytes in order and must consume them before
 * returning.  ZLIB mode validates the RFC 1950 header and Adler-32 trailer and
 * rejects trailing bytes.  The decoder keeps only a 32 KiB history window,
 * small fixed I/O buffers and the Huffman tables; peak memory is independent
 * of the uncompressed size.  The cancel callback is polled before work and
 * while producing output (return non-zero to cancel). */
typedef QwStatus (*QwDeflateStreamReadFn)(void *user, uint8_t *dst,
                                          size_t capacity, size_t *out_read);
typedef QwStatus (*QwDeflateStreamWriteFn)(void *user, const uint8_t *data,
                                           size_t size);
typedef int (*QwDeflateStreamCancelFn)(void *user);

typedef struct QwDeflateStreamOptions {
    uint32_t struct_size;       /* sizeof(QwDeflateStreamOptions) */
    uint32_t wrapper;           /* QW_DEFLATE_STREAM_RAW or _ZLIB */
    QwDeflateStreamReadFn read; /* required */
    void *read_user;            /* passed to read */
    QwDeflateStreamWriteFn write; /* required */
    void *write_user;           /* passed to write */
    QwDeflateStreamCancelFn cancel; /* optional */
    void *cancel_user;          /* passed to cancel */
    uint64_t max_output_bytes;  /* 0 = unlimited; checked before emitting */
    uint32_t cancel_interval;   /* output bytes between cancel polls; 0 = 16384 */
    uint32_t reserved;          /* must be 0 */
} QwDeflateStreamOptions;

#define QW_DEFLATE_STREAM_RAW 0u
#define QW_DEFLATE_STREAM_ZLIB 1u

/* Returns OK, ERR_CANCELLED, ERR_RESOURCE_LIMIT, ERR_FORMAT, or an error
 * returned by a callback.  *out_written receives bytes passed to write. */
QwStatus qwdeflate_inflate_stream(const QwDeflateStreamOptions *options,
                                  uint64_t *out_written);

/* Resumable stream inflate with block-boundary checkpoints.
 *
 * The plain qwdeflate_inflate_stream entry above always starts at the first
 * block and cannot be paused.  Large sequential sources (for example PNG
 * IDAT streams) need random row access without rescanning the whole stream,
 * so this entry additionally:
 *
 *   - records a self-contained resume state at DEFLATE block boundaries
 *     (the 32 KiB history window, total output, Adler-32 state and the exact
 *     compressed bit position) and passes it to `checkpoint` at most once per
 *     `checkpoint_interval` output bytes;
 *   - accepts a `resume` state from an earlier call; the reader must then
 *     supply compressed bytes starting at resume->stream_offset and block
 *     decoding continues from that block boundary;
 *   - polls `stop` at block boundaries and, when it returns non-zero, flushes
 *     all produced output and returns OK with QW_DEFLATE_RESUME_FLAG_STOPPED
 *     instead of consuming the rest of the stream.  The final state is
 *     returned in out_resume so the next call can continue exactly there.
 *
 * stream_offset is an absolute byte offset into the compressed stream that
 * the read callback would deliver from its very first byte (it includes any
 * wrapper header; for zlib, offsets therefore start at 2).  bit_skip is the
 * number of low bits already consumed in the byte at stream_offset (0..7).
 * A resumed call skips the zlib header; the Adler-32 check uses the seeded
 * state and is still verified when the end of the stream is reached.  A
 * stopped call does not validate the Adler-32 trailer of the unconsumed
 * suffix.
 *
 * `out_written` receives the cumulative output byte count (including bytes
 * produced before the checkpoint for a resumed call), not just this call's
 * bytes.  On ERR_FORMAT, ERR_CANCELLED, ERR_RESOURCE_LIMIT or a callback
 * error, out_resume and out_flags are still filled with the state at the
 * point of failure when the pointers are non-NULL. */

#define QW_DEFLATE_RESUME_WINDOW 32768u
#define QW_DEFLATE_RESUME_FLAG_STOPPED  (1u << 0)
#define QW_DEFLATE_RESUME_FLAG_COMPLETE (1u << 1)

typedef struct QwDeflateResumeState {
    uint32_t struct_size;   /* sizeof(QwDeflateResumeState) */
    uint32_t window_pos;    /* next history-window write index, 0..32767 */
    uint64_t total_output;  /* decompressed bytes emitted since stream start */
    uint32_t adler_a;       /* running Adler-32 state at this point */
    uint32_t adler_b;
    uint64_t stream_offset; /* block-boundary byte offset in compressed stream */
    uint32_t bit_skip;      /* 0..7 low bits already consumed in that byte */
    uint32_t reserved;      /* 0 */
    uint8_t window[QW_DEFLATE_RESUME_WINDOW];
} QwDeflateResumeState;

typedef QwStatus (*QwDeflateStreamCheckpointFn)(
    void *user, const QwDeflateResumeState *state);
typedef int (*QwDeflateStreamStopFn)(void *user);

typedef struct QwDeflateStreamControlOptions {
    uint32_t struct_size;       /* sizeof(QwDeflateStreamControlOptions) */
    uint32_t wrapper;           /* QW_DEFLATE_STREAM_RAW or _ZLIB */
    QwDeflateStreamReadFn read; /* required */
    void *read_user;
    QwDeflateStreamWriteFn write; /* required */
    void *write_user;
    QwDeflateStreamCancelFn cancel; /* optional */
    void *cancel_user;
    uint64_t max_output_bytes;  /* 0 = unlimited; checked before emitting */
    uint32_t cancel_interval;   /* output bytes between cancel polls; 0 = 16384 */
    uint32_t reserved;          /* must be 0 */
    QwDeflateStreamCheckpointFn checkpoint; /* optional; block boundaries only */
    void *checkpoint_user;
    uint64_t checkpoint_interval; /* min output bytes between checkpoints; 0 = 4 MiB */
    QwDeflateStreamStopFn stop; /* optional; non-zero stops at a block boundary */
    void *stop_user;
} QwDeflateStreamControlOptions;

QwStatus qwdeflate_inflate_stream_resumable(
    const QwDeflateStreamControlOptions *options,
    const QwDeflateResumeState *resume, QwDeflateResumeState *out_resume,
    uint32_t *out_flags, uint64_t *out_written);

/* Stored-block encoders: no compression, but a valid stream in a known bound. */
QwStatus qwdeflate_deflate_raw_stored(const uint8_t *input, size_t input_size,
                                 uint8_t *output, size_t output_capacity,
                                 size_t *out_size);
QwStatus qwdeflate_deflate_zlib_stored(const uint8_t *input, size_t input_size,
                                  uint8_t *output, size_t output_capacity,
                                  size_t *out_size);

/* Compressing encoders (LZ77 + Huffman). The caller must provide
 * qwdeflate_raw_bound / qwdeflate_zlib_bound bytes of output capacity. */
QwStatus qwdeflate_deflate_raw(const uint8_t *input, size_t input_size,
                          uint8_t *output, size_t output_capacity,
                          size_t *out_size);
QwStatus qwdeflate_deflate_zlib(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_capacity,
                           size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_DEFLATE_H */
