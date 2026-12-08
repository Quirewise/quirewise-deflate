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

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Bumped only for ABI-incompatible changes to the declarations below. */
#define QUIREWISE_DEFLATE_ABI_VERSION 1u

/* Outcome of a bounded inflate. OK: the whole stream was consumed.
 * OUTPUT_FULL: the stream is valid so far but needs a larger buffer; the
 * caller may retry with a bigger one. ERROR: malformed or unsupported. */
typedef enum QwDeflateInflateStatus {
    QWDEFLATE_INFLATE_ERROR = 0,
    QWDEFLATE_INFLATE_OK = 1,
    QWDEFLATE_INFLATE_OUTPUT_FULL = 2
} QwDeflateInflateStatus;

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
 * Returns 1 on success, 0 on malformed input, wrong size or checksum. */
int qwdeflate_inflate_raw(const uint8_t *input, size_t input_size,
                          uint8_t *output, size_t output_size);

/* Raw RFC 1951 inflate into a caller-owned buffer. The complete stream must
 * consume all input; out_size reports the bytes written. */
QwDeflateInflateStatus qwdeflate_inflate_raw_bounded(
    const uint8_t *input, size_t input_size, uint8_t *output,
    size_t output_capacity, size_t *out_size);

/* RFC 1950 zlib, Adler-32 verified. Exact-size variant returns 1/0. */
int qwdeflate_inflate_zlib(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_size);
QwDeflateInflateStatus qwdeflate_inflate_zlib_bounded(
    const uint8_t *input, size_t input_size, uint8_t *output,
    size_t output_capacity, size_t *out_size);

/* RFC 1952 gzip, CRC-32 and ISIZE verified. Exact-size variant returns 1/0. */
int qwdeflate_inflate_gzip(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_size);

/* Stored-block encoders: no compression, but a valid stream in a known bound. */
int qwdeflate_deflate_raw_stored(const uint8_t *input, size_t input_size,
                                 uint8_t *output, size_t output_capacity,
                                 size_t *out_size);
int qwdeflate_deflate_zlib_stored(const uint8_t *input, size_t input_size,
                                  uint8_t *output, size_t output_capacity,
                                  size_t *out_size);

/* Compressing encoders (LZ77 + Huffman). The caller must provide
 * qwdeflate_raw_bound / qwdeflate_zlib_bound bytes of output capacity. */
int qwdeflate_deflate_raw(const uint8_t *input, size_t input_size,
                          uint8_t *output, size_t output_capacity,
                          size_t *out_size);
int qwdeflate_deflate_zlib(const uint8_t *input, size_t input_size,
                           uint8_t *output, size_t output_capacity,
                           size_t *out_size);

#ifdef __cplusplus
}
#endif

#endif /* QUIREWISE_DEFLATE_H */
