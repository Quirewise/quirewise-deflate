/* Callback-driven raw/zlib DEFLATE decoder with bounded memory.
 * The decoder itself only keeps fixed-size I/O buffers, a 32 KiB history
 * ring and the active Huffman tables.  All large state belongs to the caller. */
#include <quirewise/deflate/deflate.h>

#include <string.h>

#define QWSTREAM_MAX_BITS 15u
#define QWSTREAM_INPUT 8192u
#define QWSTREAM_OUTPUT 16384u
#define QWSTREAM_WINDOW 32768u

typedef struct QwStreamHuffman {
    uint16_t count[QWSTREAM_MAX_BITS + 1u];
    uint16_t symbols[288];
    uint16_t symbol_count;
} QwStreamHuffman;

typedef struct QwStream {
    const QwDeflateStreamOptions *options;
    QwStatus callback_status;
    uint8_t input[QWSTREAM_INPUT];
    size_t input_pos;
    size_t input_size;
    int eof;
    uint64_t bits;
    unsigned bit_count;
    uint8_t output[QWSTREAM_OUTPUT];
    size_t output_pos;
    uint8_t window[QWSTREAM_WINDOW];
    uint32_t window_pos;
    uint64_t total_output;
    uint32_t adler_a;
    uint32_t adler_b;
    unsigned cancel_interval;
    /* Resumable/checkpointed decoding (all zero for the plain entry point). */
    uint64_t input_loaded;       /* bytes moved from input[] into the bit buffer */
    uint64_t direct_consumed;    /* stored-block bytes copied without bit unpacking */
    uint64_t stream_base;        /* absolute offset of the first supplied byte */
    QwDeflateStreamCheckpointFn checkpoint;
    void *checkpoint_user;
    uint64_t checkpoint_interval;
    uint64_t next_checkpoint;
    QwDeflateStreamStopFn stop;
    void *stop_user;
    int stopped;
} QwStream;

static int stream_cancelled(const QwStream *stream)
{
    const QwDeflateStreamOptions *options = stream->options;
    return options->cancel != NULL &&
           options->cancel(options->cancel_user) != 0;
}

static int stream_read_byte(QwStream *stream, uint8_t *out)
{
    const QwDeflateStreamOptions *options = stream->options;
    size_t got = 0u;
    QwStatus status;

    if (stream->input_pos == stream->input_size) {
        if (stream->eof) {
            return 0;
        }
        status = options->read(options->read_user, stream->input,
                               sizeof(stream->input), &got);
        if (status != QW_STATUS_OK) {
            stream->callback_status = status;
            return -1;
        }
        if (got > sizeof(stream->input)) {
            stream->callback_status = QW_STATUS_ERR_FORMAT;
            return -1;
        }
        if (got == 0u) {
            stream->eof = 1;
            return 0;
        }
        stream->input_pos = 0u;
        stream->input_size = got;
    }
    *out = stream->input[stream->input_pos++];
    stream->input_loaded++;
    return 1;
}

/* Ensure at least `need` (<=56) bits are available without consuming. */
static int stream_refill_bits(QwStream *stream, unsigned need)
{
    while (stream->bit_count < need) {
        uint8_t byte;
        int read = stream_read_byte(stream, &byte);
        if (read < 0) {
            return -1;
        }
        if (read == 0) {
            return 0;
        }
        stream->bits |= (uint64_t)byte << stream->bit_count;
        stream->bit_count += 8u;
    }
    return 1;
}

/* Returns 1, 0 for truncated input, or -1 for callback error. */
static int stream_take_bits(QwStream *stream, unsigned count, uint32_t *out)
{
    uint64_t mask;
    int refill = stream_refill_bits(stream, count);

    if (refill <= 0) {
        return refill;
    }
    mask = count == 64u ? UINT64_MAX : (((uint64_t)1u << count) - 1u);
    *out = (uint32_t)(stream->bits & mask);
    stream->bits >>= count;
    stream->bit_count -= count;
    return 1;
}

static int stream_build_huffman(QwStreamHuffman *tree, const uint8_t *lengths,
                                size_t symbol_count, unsigned max_bits)
{
    uint16_t offsets[QWSTREAM_MAX_BITS + 1u];
    int available = 1;
    size_t symbol;
    unsigned length;

    if (tree == NULL || lengths == NULL || symbol_count > 288u ||
        max_bits == 0u || max_bits > QWSTREAM_MAX_BITS) {
        return 0;
    }
    memset(tree, 0, sizeof(*tree));
    memset(offsets, 0, sizeof(offsets));
    tree->symbol_count = (uint16_t)symbol_count;
    for (symbol = 0u; symbol < symbol_count; ++symbol) {
        if (lengths[symbol] > max_bits) {
            return 0;
        }
        tree->count[lengths[symbol]]++;
    }
    tree->count[0] = 0u;
    for (length = 1u; length <= max_bits; ++length) {
        available <<= 1;
        available -= (int)tree->count[length];
        if (available < 0) {
            return 0;
        }
    }
    for (length = 1u; length < max_bits; ++length) {
        offsets[length + 1u] =
            (uint16_t)(offsets[length] + tree->count[length]);
    }
    for (symbol = 0u; symbol < symbol_count; ++symbol) {
        if (lengths[symbol] != 0u) {
            tree->symbols[offsets[lengths[symbol]]++] = (uint16_t)symbol;
        }
    }
    return 1;
}

/* Decodes one canonical Huffman symbol.  Returns 1, 0 on invalid/truncated
 * input, or -1 when the reader callback failed. */
static int stream_decode_symbol(QwStream *stream, const QwStreamHuffman *tree,
                                unsigned max_bits, uint16_t *out_symbol)
{
    uint32_t code = 0u;
    uint32_t first = 0u;
    uint32_t index = 0u;
    unsigned length;

    for (length = 1u; length <= max_bits; ++length) {
        int refill = stream_refill_bits(stream, length);
        uint32_t bit;
        uint32_t count;
        if (refill < 0) {
            return -1;
        }
        if (refill == 0) {
            return 0;
        }
        bit = (uint32_t)((stream->bits >> (length - 1u)) & 1u);
        code = (code << 1) | bit;
        count = tree->count[length];
        if (code >= first && code - first < count) {
            uint32_t symbol_index = index + code - first;
            if (symbol_index >= tree->symbol_count) {
                return 0;
            }
            *out_symbol = tree->symbols[symbol_index];
            stream->bits >>= length;
            stream->bit_count -= length;
            return 1;
        }
        index += count;
        first = (first + count) << 1;
    }
    return 0;
}

static int stream_build_fixed(QwStreamHuffman *literal,
                              QwStreamHuffman *distance)
{
    uint8_t literal_lengths[288];
    uint8_t distance_lengths[32];
    size_t i;

    for (i = 0u; i <= 143u; ++i) literal_lengths[i] = 8u;
    for (; i <= 255u; ++i) literal_lengths[i] = 9u;
    for (; i <= 279u; ++i) literal_lengths[i] = 7u;
    for (; i < 288u; ++i) literal_lengths[i] = 8u;
    memset(distance_lengths, 5, sizeof(distance_lengths));
    return stream_build_huffman(literal, literal_lengths, 288u, 15u) &&
           stream_build_huffman(distance, distance_lengths, 32u, 15u);
}

static int stream_read_bits(QwStream *stream, unsigned count, uint32_t *out)
{
    return stream_take_bits(stream, count, out);
}

/* Returns 1 ok, 0 malformed/truncated, -1 callback failure. */
static int stream_build_dynamic(QwStream *stream, QwStreamHuffman *literal,
                                QwStreamHuffman *distance)
{
    static const uint8_t order[19] = {
        16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
    };
    uint8_t code_lengths[19];
    uint8_t lengths[288u + 32u];
    QwStreamHuffman code_tree;
    uint32_t hlit, hdist, hclen, value;
    size_t total, used = 0u;
    unsigned i;
    int rc;

    memset(code_lengths, 0, sizeof(code_lengths));
    rc = stream_read_bits(stream, 5u, &hlit);
    if (rc <= 0) return rc;
    rc = stream_read_bits(stream, 5u, &hdist);
    if (rc <= 0) return rc;
    rc = stream_read_bits(stream, 4u, &hclen);
    if (rc <= 0) return rc;
    hlit += 257u;
    hdist += 1u;
    hclen += 4u;
    if (hlit > 286u || hdist > 32u || hclen > 19u) {
        return 0;
    }
    for (i = 0u; i < hclen; ++i) {
        rc = stream_read_bits(stream, 3u, &value);
        if (rc <= 0) return rc;
        code_lengths[order[i]] = (uint8_t)value;
    }
    if (!stream_build_huffman(&code_tree, code_lengths, 19u, 7u)) {
        return 0;
    }
    total = (size_t)(hlit + hdist);
    while (used < total) {
        uint16_t symbol;
        size_t repeat;
        uint8_t repeated;
        rc = stream_decode_symbol(stream, &code_tree, 7u, &symbol);
        if (rc <= 0) return rc;
        if (symbol <= 15u) {
            lengths[used++] = (uint8_t)symbol;
            continue;
        }
        if (symbol == 16u) {
            if (used == 0u) return 0;
            rc = stream_read_bits(stream, 2u, &value);
            if (rc <= 0) return rc;
            repeat = (size_t)value + 3u;
            repeated = lengths[used - 1u];
        } else if (symbol == 17u) {
            rc = stream_read_bits(stream, 3u, &value);
            if (rc <= 0) return rc;
            repeat = (size_t)value + 3u;
            repeated = 0u;
        } else if (symbol == 18u) {
            rc = stream_read_bits(stream, 7u, &value);
            if (rc <= 0) return rc;
            repeat = (size_t)value + 11u;
            repeated = 0u;
        } else {
            return 0;
        }
        if (repeat > total - used) return 0;
        while (repeat-- > 0u) {
            lengths[used++] = repeated;
        }
    }
    if (lengths[256u] == 0u ||
        !stream_build_huffman(literal, lengths, (size_t)hlit, 15u)) {
        return 0;
    }
    if (hdist == 1u && lengths[hlit] == 0u) {
        memset(distance, 0, sizeof(*distance));
        return 1;
    }
    return stream_build_huffman(distance, lengths + hlit, (size_t)hdist, 15u);
}

static QwStatus stream_flush(QwStream *stream)
{
    QwStatus status;

    if (stream->output_pos == 0u) {
        return QW_STATUS_OK;
    }
    status = stream->options->write(stream->options->write_user, stream->output,
                                    stream->output_pos);
    if (status != QW_STATUS_OK) {
        stream->callback_status = status;
        return status;
    }
    stream->output_pos = 0u;
    return QW_STATUS_OK;
}

static QwStatus stream_emit_byte(QwStream *stream, uint8_t value)
{
    const QwDeflateStreamOptions *options = stream->options;
    QwStatus status;

    if (options->max_output_bytes != 0u &&
        stream->total_output >= options->max_output_bytes) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    stream->adler_a += value;
    if (stream->adler_a >= 65521u) {
        stream->adler_a -= 65521u;
    }
    stream->adler_b += stream->adler_a;
    if (stream->adler_b >= 65521u) {
        stream->adler_b -= 65521u;
    }
    stream->window[stream->window_pos++ & (QWSTREAM_WINDOW - 1u)] = value;
    stream->output[stream->output_pos++] = value;
    stream->total_output++;
    if (stream->output_pos == sizeof(stream->output)) {
        status = stream_flush(stream);
        if (status != QW_STATUS_OK) {
            return status;
        }
    }
    if ((stream->total_output % stream->cancel_interval) == 0u &&
        stream_cancelled(stream)) {
        return QW_STATUS_ERR_CANCELLED;
    }
    return QW_STATUS_OK;
}

/* Bulk emitter for stored blocks: copies directly from the input buffer to the
 * history window and the output buffer, updating Adler-32 and the output cap
 * in chunks.  This is the hot path for zero-compression streams. */
static QwStatus stream_emit_stored(QwStream *stream, uint32_t count)
{
    while (count > 0u) {
        size_t available = stream->input_size - stream->input_pos;
        size_t chunk;
        size_t done = 0u;
        const uint8_t *src;
        if (available == 0u) {
            size_t got = 0u;
            QwStatus st;
            if (stream->eof) {
                return QW_STATUS_ERR_FORMAT;
            }
            st = stream->options->read(stream->options->read_user,
                                       stream->input, sizeof(stream->input),
                                       &got);
            if (st != QW_STATUS_OK) {
                stream->callback_status = st;
                return st;
            }
            if (got > sizeof(stream->input)) {
                stream->callback_status = QW_STATUS_ERR_FORMAT;
                return QW_STATUS_ERR_FORMAT;
            }
            if (got == 0u) {
                stream->eof = 1;
                return QW_STATUS_ERR_FORMAT;
            }
            stream->input_pos = 0u;
            stream->input_size = got;
            available = got;
        }
        chunk = available < (size_t)count ? available : (size_t)count;
        if (stream->options->max_output_bytes != 0u) {
            uint64_t room;
            if (stream->total_output >= stream->options->max_output_bytes) {
                return QW_STATUS_ERR_RESOURCE_LIMIT;
            }
            room = stream->options->max_output_bytes - stream->total_output;
            if ((uint64_t)chunk > room) {
                chunk = (size_t)room;
            }
        }
        src = stream->input + stream->input_pos;
        while (done < chunk) {
            size_t take = sizeof(stream->output) - stream->output_pos;
            uint32_t a = stream->adler_a;
            uint32_t b = stream->adler_b;
            size_t i;
            if (take > chunk - done) {
                take = chunk - done;
            }
            for (i = 0u; i < take; ++i) {
                a += src[done + i];
                if (a >= 65521u) a -= 65521u;
                b += a;
                if (b >= 65521u) b -= 65521u;
            }
            stream->adler_a = a;
            stream->adler_b = b;
            {
                size_t off = (size_t)(stream->window_pos &
                                      (QWSTREAM_WINDOW - 1u));
                size_t first = QWSTREAM_WINDOW - off;
                if (first > take) first = take;
                memcpy(stream->window + off, src + done, first);
                if (take > first) {
                    memcpy(stream->window, src + done + first, take - first);
                }
                stream->window_pos =
                    (uint32_t)((stream->window_pos + take) &
                               (QWSTREAM_WINDOW - 1u));
            }
            memcpy(stream->output + stream->output_pos, src + done, take);
            stream->output_pos += take;
            stream->total_output += (uint64_t)take;
            done += take;
            if (stream->output_pos == sizeof(stream->output)) {
                QwStatus st = stream_flush(stream);
                if (st != QW_STATUS_OK) {
                    return st;
                }
            }
            if (stream->options->cancel != NULL && stream_cancelled(stream)) {
                return QW_STATUS_ERR_CANCELLED;
            }
        }
        stream->input_pos += chunk;
        stream->direct_consumed += (uint64_t)chunk;
        count -= (uint32_t)chunk;
    }
    return QW_STATUS_OK;
}

/* Build a self-contained resume state at the current DEFLATE block boundary.
 * The accumulated bit count may span input bytes that were read ahead, so the
 * absolute compressed position is (bytes loaded * 8 - unread bits). */
static void stream_fill_resume(const QwStream *stream,
                               QwDeflateResumeState *state)
{
    uint64_t consumed_bits;

    memset(state, 0, sizeof(*state));
    state->struct_size = sizeof(*state);
    state->window_pos = stream->window_pos & (QWSTREAM_WINDOW - 1u);
    state->total_output = stream->total_output;
    state->adler_a = stream->adler_a;
    state->adler_b = stream->adler_b;
    consumed_bits = (stream->stream_base + stream->input_loaded +
                     stream->direct_consumed) * 8u -
                    (uint64_t)stream->bit_count;
    state->stream_offset = consumed_bits / 8u;
    state->bit_skip = (uint32_t)(consumed_bits % 8u);
    memcpy(state->window, stream->window, QWSTREAM_WINDOW);
}

static QwStatus stream_run(QwStream *stream)
{
    static const uint16_t length_base[29] = {
        3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
        31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
    };
    static const uint8_t length_extra[29] = {
        0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
        2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
    };
    static const uint16_t distance_base[30] = {
        1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
        193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
        6145, 8193, 12289, 16385, 24577
    };
    static const uint8_t distance_extra[30] = {
        0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
        6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
    };
    uint32_t final_block = 0u;

    while (!final_block) {
        uint32_t type;
        int rc;

        if (stream_cancelled(stream)) {
            return QW_STATUS_ERR_CANCELLED;
        }
        if (stream->stop != NULL) {
            QwStatus status;
            if (stream->output_pos != 0u) {
                status = stream_flush(stream);
                if (status != QW_STATUS_OK) {
                    return status;
                }
            }
            if (stream->stop(stream->stop_user)) {
                stream->stopped = 1;
                return QW_STATUS_OK;
            }
        }
        if (stream->checkpoint != NULL &&
            stream->total_output >= stream->next_checkpoint) {
            QwDeflateResumeState state;
            QwStatus status;
            if (stream->output_pos != 0u) {
                status = stream_flush(stream);
                if (status != QW_STATUS_OK) {
                    return status;
                }
            }
            stream_fill_resume(stream, &state);
            status = stream->checkpoint(stream->checkpoint_user, &state);
            if (status != QW_STATUS_OK) {
                return status;
            }
            stream->next_checkpoint =
                stream->total_output + stream->checkpoint_interval;
        }
        rc = stream_read_bits(stream, 1u, &final_block);
        if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
        rc = stream_read_bits(stream, 2u, &type);
        if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
        if (type == 0u) {
            uint32_t length, inverse, i;
            unsigned drop = stream->bit_count & 7u;
            stream->bits >>= drop;
            stream->bit_count -= drop;
            rc = stream_read_bits(stream, 16u, &length);
            if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
            rc = stream_read_bits(stream, 16u, &inverse);
            if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
            if ((length ^ 0xffffu) != inverse) return QW_STATUS_ERR_FORMAT;
            (void)i;
            /* Whole bytes already loaded into the bit accumulator come first,
             * then the stored payload is copied in bulk from the input
             * buffer (no per-byte bit unpacking). */
            while (stream->bit_count >= 8u) {
                uint8_t value = (uint8_t)(stream->bits & 0xffu);
                QwStatus status;
                stream->bits >>= 8;
                stream->bit_count -= 8u;
                status = stream_emit_byte(stream, value);
                if (status != QW_STATUS_OK) {
                    return status;
                }
            }
            {
                QwStatus status = stream_emit_stored(stream, length);
                if (status != QW_STATUS_OK) {
                    return status;
                }
            }
        } else if (type == 1u || type == 2u) {
            QwStreamHuffman literal, distance;
            if (type == 1u) {
                if (!stream_build_fixed(&literal, &distance)) {
                    return QW_STATUS_ERR_FORMAT;
                }
            } else {
                rc = stream_build_dynamic(stream, &literal, &distance);
                if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
            }
            for (;;) {
                uint16_t symbol;
                rc = stream_decode_symbol(stream, &literal, 15u, &symbol);
                if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
                if (symbol < 256u) {
                    QwStatus status = stream_emit_byte(stream, (uint8_t)symbol);
                    if (status != QW_STATUS_OK) return status;
                    continue;
                }
                if (symbol == 256u) {
                    break;
                }
                if (symbol < 257u || symbol > 285u) {
                    return QW_STATUS_ERR_FORMAT;
                }
                {
                    unsigned li = (unsigned)symbol - 257u;
                    uint32_t length = length_base[li];
                    uint32_t extra = 0u;
                    uint16_t dsym;
                    uint32_t back;
                    uint32_t i;
                    if (length_extra[li] != 0u) {
                        rc = stream_read_bits(stream, length_extra[li], &extra);
                        if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
                        length += extra;
                    }
                    rc = stream_decode_symbol(stream, &distance, 15u, &dsym);
                    if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
                    if (dsym >= 30u) return QW_STATUS_ERR_FORMAT;
                    back = distance_base[dsym];
                    if (distance_extra[dsym] != 0u) {
                        rc = stream_read_bits(stream, distance_extra[dsym], &extra);
                        if (rc <= 0) return rc < 0 ? stream->callback_status : QW_STATUS_ERR_FORMAT;
                        back += extra;
                    }
                    if (back == 0u || back > stream->total_output ||
                        back > QWSTREAM_WINDOW) {
                        return QW_STATUS_ERR_FORMAT;
                    }
                    for (i = 0u; i < length; ++i) {
                        uint32_t index =
                            (stream->window_pos - back) & (QWSTREAM_WINDOW - 1u);
                        QwStatus status = stream_emit_byte(stream, stream->window[index]);
                        if (status != QW_STATUS_OK) return status;
                    }
                }
            }
        } else {
            return QW_STATUS_ERR_FORMAT;
        }
    }
    return QW_STATUS_OK;
}

QwStatus qwdeflate_inflate_stream(const QwDeflateStreamOptions *options,
                                  uint64_t *out_written)
{
    QwStream stream;
    QwStatus status;

    if (out_written != NULL) {
        *out_written = 0u;
    }
    if (options == NULL || out_written == NULL ||
        options->struct_size != sizeof(*options) ||
        options->read == NULL || options->write == NULL ||
        options->reserved != 0u ||
        (options->wrapper != QW_DEFLATE_STREAM_RAW &&
         options->wrapper != QW_DEFLATE_STREAM_ZLIB)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    memset(&stream, 0, sizeof(stream));
    stream.options = options;
    stream.adler_a = 1u;
    stream.adler_b = 0u;
    stream.cancel_interval = options->cancel_interval != 0u
                                 ? options->cancel_interval
                                 : QWSTREAM_OUTPUT;
    if (stream_cancelled(&stream)) {
        return QW_STATUS_ERR_CANCELLED;
    }
    if (options->wrapper == QW_DEFLATE_STREAM_ZLIB) {
        uint8_t cmf, flg;
        int rc = stream_read_byte(&stream, &cmf);
        if (rc <= 0) return rc < 0 ? stream.callback_status : QW_STATUS_ERR_FORMAT;
        rc = stream_read_byte(&stream, &flg);
        if (rc <= 0) return rc < 0 ? stream.callback_status : QW_STATUS_ERR_FORMAT;
        if ((cmf & 0x0fu) != 8u || (cmf >> 4) > 7u ||
            ((((uint32_t)cmf << 8) | (uint32_t)flg) % 31u) != 0u ||
            (flg & 0x20u) != 0u) {
            return QW_STATUS_ERR_FORMAT;
        }
    }
    status = stream_run(&stream);
    if (status == QW_STATUS_OK) {
        status = stream_flush(&stream);
    }
    if (status == QW_STATUS_OK && options->wrapper == QW_DEFLATE_STREAM_ZLIB) {
        uint32_t expected = 0u;
        uint32_t value;
        int i;
        int rc;
        unsigned drop;
        /* Deflate padding to the next byte boundary.  The remaining low bits
         * in the accumulator are the padding of the final partial byte. */
        drop = stream.bit_count & 7u;
        stream.bits >>= drop;
        stream.bit_count -= drop;
        for (i = 0; i < 4; ++i) {
            rc = stream_read_bits(&stream, 8u, &value);
            if (rc <= 0) {
                status = rc < 0 ? stream.callback_status : QW_STATUS_ERR_FORMAT;
                break;
            }
            expected = (expected << 8) | value;
        }
        if (status == QW_STATUS_OK) {
            uint32_t actual = (stream.adler_b << 16) | stream.adler_a;
            uint8_t extra;
            if (actual != expected) {
                status = QW_STATUS_ERR_FORMAT;
            } else {
                rc = stream_read_byte(&stream, &extra);
                if (rc < 0) {
                    status = stream.callback_status;
                } else if (rc > 0) {
                    status = QW_STATUS_ERR_FORMAT;
                }
            }
        }
    }
    *out_written = stream.total_output;
    return status;
}

QwStatus qwdeflate_inflate_stream_resumable(
    const QwDeflateStreamControlOptions *options,
    const QwDeflateResumeState *resume, QwDeflateResumeState *out_resume,
    uint32_t *out_flags, uint64_t *out_written)
{
    QwStream stream;
    QwDeflateStreamOptions plain;
    QwStatus status;
    uint32_t flags = 0u;
    int rc;
    int wrapper;

    if (out_written != NULL) {
        *out_written = 0u;
    }
    if (out_flags != NULL) {
        *out_flags = 0u;
    }
    if (out_resume != NULL) {
        memset(out_resume, 0, sizeof(*out_resume));
        out_resume->struct_size = sizeof(*out_resume);
    }
    if (options == NULL || out_written == NULL ||
        options->struct_size != sizeof(*options) ||
        options->read == NULL || options->write == NULL ||
        options->reserved != 0u ||
        (options->wrapper != QW_DEFLATE_STREAM_RAW &&
         options->wrapper != QW_DEFLATE_STREAM_ZLIB)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    if (resume != NULL &&
        (resume->struct_size != sizeof(*resume) ||
         resume->window_pos >= QWSTREAM_WINDOW || resume->bit_skip > 7u ||
         resume->reserved != 0u)) {
        return QW_STATUS_ERR_INVALID_ARGUMENT;
    }
    wrapper = (int)options->wrapper;
    memset(&stream, 0, sizeof(stream));
    memset(&plain, 0, sizeof(plain));
    plain.struct_size = sizeof(plain);
    plain.wrapper = options->wrapper;
    plain.read = options->read;
    plain.read_user = options->read_user;
    plain.write = options->write;
    plain.write_user = options->write_user;
    plain.cancel = options->cancel;
    plain.cancel_user = options->cancel_user;
    plain.max_output_bytes = options->max_output_bytes;
    plain.cancel_interval = options->cancel_interval;
    stream.options = &plain;
    stream.adler_a = 1u;
    stream.adler_b = 0u;
    stream.cancel_interval = options->cancel_interval != 0u
                                 ? options->cancel_interval
                                 : QWSTREAM_OUTPUT;
    stream.checkpoint = options->checkpoint;
    stream.checkpoint_user = options->checkpoint_user;
    stream.checkpoint_interval = options->checkpoint_interval != 0u
                                     ? options->checkpoint_interval
                                     : (UINT64_C(4) * 1024u * 1024u);
    stream.stop = options->stop;
    stream.stop_user = options->stop_user;

    if (resume != NULL) {
        memcpy(stream.window, resume->window, QWSTREAM_WINDOW);
        stream.window_pos = resume->window_pos;
        stream.total_output = resume->total_output;
        stream.adler_a = resume->adler_a;
        stream.adler_b = resume->adler_b;
        stream.stream_base = resume->stream_offset;
        stream.next_checkpoint =
            stream.total_output + stream.checkpoint_interval;
        if (resume->bit_skip != 0u) {
            uint8_t first = 0u;
            rc = stream_read_byte(&stream, &first);
            if (rc <= 0) {
                status = rc < 0 ? stream.callback_status
                                : QW_STATUS_ERR_FORMAT;
                goto finish;
            }
            stream.bits = (uint64_t)(first >> resume->bit_skip);
            stream.bit_count = 8u - resume->bit_skip;
        }
    } else {
        stream.next_checkpoint = stream.checkpoint_interval;
        if (wrapper == (int)QW_DEFLATE_STREAM_ZLIB) {
            uint8_t cmf, flg;
            rc = stream_read_byte(&stream, &cmf);
            if (rc <= 0) {
                status = rc < 0 ? stream.callback_status
                                : QW_STATUS_ERR_FORMAT;
                goto finish;
            }
            rc = stream_read_byte(&stream, &flg);
            if (rc <= 0) {
                status = rc < 0 ? stream.callback_status
                                : QW_STATUS_ERR_FORMAT;
                goto finish;
            }
            if ((cmf & 0x0fu) != 8u || (cmf >> 4) > 7u ||
                ((((uint32_t)cmf << 8) | (uint32_t)flg) % 31u) != 0u ||
                (flg & 0x20u) != 0u) {
                status = QW_STATUS_ERR_FORMAT;
                goto finish;
            }
        }
    }
    if (stream_cancelled(&stream)) {
        status = QW_STATUS_ERR_CANCELLED;
        goto finish;
    }
    status = stream_run(&stream);
    if (status != QW_STATUS_OK) {
        goto finish;
    }
    if (stream.stopped) {
        flags = QW_DEFLATE_RESUME_FLAG_STOPPED;
        status = QW_STATUS_OK;
        goto finish;
    }
    status = stream_flush(&stream);
    if (status != QW_STATUS_OK) {
        goto finish;
    }
    if (wrapper == (int)QW_DEFLATE_STREAM_ZLIB) {
        uint32_t expected = 0u;
        uint32_t value;
        int i;
        unsigned drop;
        /* Deflate padding to the next byte boundary.  The remaining low bits
         * in the accumulator are the padding of the final partial byte. */
        drop = stream.bit_count & 7u;
        stream.bits >>= drop;
        stream.bit_count -= drop;
        for (i = 0; i < 4; ++i) {
            rc = stream_read_bits(&stream, 8u, &value);
            if (rc <= 0) {
                status = rc < 0 ? stream.callback_status
                                : QW_STATUS_ERR_FORMAT;
                break;
            }
            expected = (expected << 8) | value;
        }
        if (status == QW_STATUS_OK) {
            uint32_t actual = (stream.adler_b << 16) | stream.adler_a;
            uint8_t extra;
            if (actual != expected) {
                status = QW_STATUS_ERR_FORMAT;
            } else {
                rc = stream_read_byte(&stream, &extra);
                if (rc < 0) {
                    status = stream.callback_status;
                } else if (rc > 0) {
                    status = QW_STATUS_ERR_FORMAT;
                }
            }
        }
    }
    if (status == QW_STATUS_OK) {
        flags = QW_DEFLATE_RESUME_FLAG_COMPLETE;
    }

finish:
    if (out_resume != NULL) {
        stream_fill_resume(&stream, out_resume);
    }
    if (out_flags != NULL) {
        *out_flags = flags;
    }
    *out_written = stream.total_output;
    return status;
}
