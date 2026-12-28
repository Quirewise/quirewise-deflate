/* Resumable/checkpointed stream inflate: block-boundary checkpoints must let a
 * later call restart at an arbitrary block and reproduce the exact bytes, for
 * dynamic and stored zlib streams, including early stop and full completion. */
#include <quirewise/deflate/deflate.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Reader {
    const uint8_t *data;
    size_t size;
    size_t pos;
} Reader;

typedef struct Writer {
    uint8_t *data;
    size_t size;
    size_t cap;
} Writer;

typedef struct CheckpointList {
    QwDeflateResumeState states[64];
    uint32_t count;
} CheckpointList;

static QwStatus read_cb(void *user, uint8_t *dst, size_t capacity,
                        size_t *out_read)
{
    Reader *reader = (Reader *)user;
    size_t left = reader->size - reader->pos;
    size_t want = capacity < left ? capacity : left;
    if (want != 0u) {
        memcpy(dst, reader->data + reader->pos, want);
        reader->pos += want;
    }
    *out_read = want;
    return QW_STATUS_OK;
}

static QwStatus write_cb(void *user, const uint8_t *data, size_t size)
{
    Writer *writer = (Writer *)user;
    if (writer->size > writer->cap || size > writer->cap - writer->size) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    memcpy(writer->data + writer->size, data, size);
    writer->size += size;
    return QW_STATUS_OK;
}

static QwStatus checkpoint_cb(void *user, const QwDeflateResumeState *state)
{
    CheckpointList *list = (CheckpointList *)user;
    uint32_t i;
    if (list->count >= 64u) {
        return QW_STATUS_OK;
    }
    /* Keep the list strictly increasing in total_output. */
    for (i = 0u; i < list->count; ++i) {
        if (list->states[i].total_output == state->total_output) {
            return QW_STATUS_OK;
        }
    }
    if (list->count > 0u &&
        list->states[list->count - 1u].total_output > state->total_output) {
        return QW_STATUS_OK;
    }
    list->states[list->count++] = *state;
    return QW_STATUS_OK;
}

typedef struct StopCtx {
    Writer *writer;
    uint64_t start_total;
    uint64_t target;
} StopCtx;

static int stop_cb(void *user)
{
    StopCtx *stop = (StopCtx *)user;
    if (stop->target == 0u) {
        return 0;
    }
    return stop->start_total + stop->writer->size >= stop->target;
}

static int run_full(const uint8_t *encoded, size_t encoded_size,
                    const uint8_t *plain, size_t plain_size,
                    CheckpointList *list)
{
    Reader reader;
    Writer writer;
    QwDeflateStreamControlOptions options;
    QwDeflateResumeState final_state;
    uint64_t written = 0u;
    uint32_t flags = 0u;
    QwStatus status;

    memset(&reader, 0, sizeof(reader));
    reader.data = encoded;
    reader.size = encoded_size;
    memset(&writer, 0, sizeof(writer));
    writer.data = (uint8_t *)malloc(plain_size);
    if (writer.data == NULL) {
        return 0;
    }
    writer.cap = plain_size;
    memset(list, 0, sizeof(*list));
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    options.write = write_cb;
    options.write_user = &writer;
    options.checkpoint = checkpoint_cb;
    options.checkpoint_user = list;
    options.checkpoint_interval = 262144u;
    status = qwdeflate_inflate_stream_resumable(&options, NULL, &final_state,
                                                &flags, &written);
    if (status != QW_STATUS_OK || flags != QW_DEFLATE_RESUME_FLAG_COMPLETE ||
        written != plain_size || writer.size != plain_size ||
        memcmp(writer.data, plain, plain_size) != 0 ||
        final_state.total_output != plain_size) {
        fprintf(stderr, "full run failed status=%d flags=%u written=%llu\n",
                (int)status, flags, (unsigned long long)written);
        free(writer.data);
        return 0;
    }
    free(writer.data);
    return 1;
}

/* Resume from the last checkpoint at or before `target` and inflate until a
 * block boundary at or after `target`.  Verify the produced bytes exactly. */
static int run_resume_to(const uint8_t *encoded, size_t encoded_size,
                         const uint8_t *plain, size_t plain_size,
                         const CheckpointList *list, uint64_t target,
                         int to_end)
{
    Reader reader;
    Writer writer;
    QwDeflateStreamControlOptions options;
    QwDeflateResumeState final_state;
    StopCtx stop;
    uint64_t written = 0u;
    uint32_t flags = 0u;
    QwStatus status;
    const QwDeflateResumeState *start = NULL;
    uint32_t i;

    for (i = 0u; i < list->count; ++i) {
        if (list->states[i].total_output <= target) {
            start = &list->states[i];
        } else {
            break;
        }
    }
    if (start == NULL) {
        /* Nothing before the first checkpoint: the decoder would start from
         * the beginning, which is not a resume case. */
        return 1;
    }
    memset(&reader, 0, sizeof(reader));
    reader.data = encoded;
    reader.size = encoded_size;
    reader.pos = (size_t)start->stream_offset;
    memset(&writer, 0, sizeof(writer));
    writer.data = (uint8_t *)malloc(plain_size - (size_t)start->total_output);
    if (writer.data == NULL) {
        return 0;
    }
    writer.cap = plain_size - (size_t)start->total_output;
    stop.target = to_end ? 0u : target;
    stop.writer = &writer;
    stop.start_total = start->total_output;
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    options.write = write_cb;
    options.write_user = &writer;
    options.checkpoint = NULL;
    options.checkpoint_interval = 262144u;
    options.stop = stop_cb;
    options.stop_user = &stop;
    status = qwdeflate_inflate_stream_resumable(&options, start, &final_state,
                                                &flags, &written);
    if (status != QW_STATUS_OK) {
        fprintf(stderr, "resume target=%llu status=%d\n",
                (unsigned long long)target, (int)status);
        free(writer.data);
        return 0;
    }
    if (written != start->total_output + writer.size ||
        final_state.total_output != written) {
        fprintf(stderr, "resume accounting mismatch target=%llu\n",
                (unsigned long long)target);
        free(writer.data);
        return 0;
    }
    if (to_end) {
        if (flags != QW_DEFLATE_RESUME_FLAG_COMPLETE ||
            written != plain_size ||
            memcmp(writer.data, plain + start->total_output,
                   writer.size) != 0) {
            fprintf(stderr, "resume-to-end mismatch target=%llu flags=%u\n",
                    (unsigned long long)target, flags);
            free(writer.data);
            return 0;
        }
    } else {
        /* A stop request is honoured at the next block boundary.  When the
         * target lies inside the final block the decoder reaches the end of
         * the stream first and reports COMPLETE instead. */
        if ((flags != QW_DEFLATE_RESUME_FLAG_STOPPED &&
             flags != QW_DEFLATE_RESUME_FLAG_COMPLETE) ||
            written < target ||
            (flags == QW_DEFLATE_RESUME_FLAG_COMPLETE &&
             written != plain_size)) {
            fprintf(stderr, "resume stop mismatch target=%llu flags=%u "
                            "written=%llu\n", (unsigned long long)target,
                    flags, (unsigned long long)written);
            free(writer.data);
            return 0;
        }
        if (memcmp(writer.data, plain + start->total_output,
                   writer.size) != 0) {
            fprintf(stderr, "resume pixel mismatch target=%llu\n",
                    (unsigned long long)target);
            free(writer.data);
            return 0;
        }
    }
    free(writer.data);
    return 1;
}

static int test_stream(const uint8_t *plain, size_t plain_size,
                       const uint8_t *encoded, size_t encoded_size,
                       const char *label, int require_checkpoints)
{
    CheckpointList *list = (CheckpointList *)malloc(sizeof(*list));
    static const uint64_t targets[] = {1u, 65536u, 262144u, 400000u, 700000u,
                                       1000000u, 1500000u};
    size_t t;
    int ok = 1;

    if (list == NULL) {
        return 0;
    }
    if (!run_full(encoded, encoded_size, plain, plain_size, list)) {
        fprintf(stderr, "%s full run failed\n", label);
        free(list);
        return 0;
    }
    if (require_checkpoints && list->count == 0u) {
        fprintf(stderr, "%s: no checkpoints recorded\n", label);
        free(list);
        return 0;
    }
    if (list->count == 0u) {
        /* A single-block stream has no intermediate boundary to checkpoint;
         * full decoding still succeeds and no resume is attempted. */
        free(list);
        return 1;
    }
    for (t = 0u; t < sizeof(targets) / sizeof(targets[0]); ++t) {
        if (targets[t] >= plain_size) {
            continue;
        }
        if (!run_resume_to(encoded, encoded_size, plain, plain_size, list,
                           targets[t], 0)) {
            fprintf(stderr, "%s resume stop target=%llu failed\n", label,
                    (unsigned long long)targets[t]);
            ok = 0;
        }
        if (!run_resume_to(encoded, encoded_size, plain, plain_size, list,
                           targets[t], 1)) {
            fprintf(stderr, "%s resume end target=%llu failed\n", label,
                    (unsigned long long)targets[t]);
            ok = 0;
        }
    }
    free(list);
    return ok;
}

/* Build a zlib stream made of `block_count` fixed-Huffman literal blocks
 * (each a contiguous slice of plain) so block boundaries exist for resume
 * testing.  Literal-only fixed codes are enough to exercise Huffman state
 * rebuild after a checkpoint. */
typedef struct BitWriter {
    uint8_t *data;
    size_t cap;
    size_t size;
    uint32_t bits;
    unsigned count;
} BitWriter;

static int bit_put(BitWriter *w, uint32_t value, unsigned count)
{
    w->bits |= value << w->count;
    w->count += count;
    while (w->count >= 8u) {
        if (w->size >= w->cap) {
            return 0;
        }
        w->data[w->size++] = (uint8_t)(w->bits & 0xffu);
        w->bits >>= 8;
        w->count -= 8u;
    }
    return 1;
}

static uint32_t reverse_bits(uint32_t value, unsigned count)
{
    uint32_t out = 0u;
    while (count-- > 0u) {
        out = (out << 1) | (value & 1u);
        value >>= 1;
    }
    return out;
}

static int build_fixed_blocks(const uint8_t *plain, size_t plain_size,
                              size_t first_block, uint8_t *out, size_t cap,
                              size_t *out_size)
{
    BitWriter w;
    size_t pos = 0u;
    size_t boundaries[3];
    size_t boundary_count = 0u;
    size_t bi;

    boundaries[boundary_count++] = first_block;
    boundaries[boundary_count++] = plain_size;
    memset(&w, 0, sizeof(w));
    w.data = out;
    w.cap = cap;
    if (!bit_put(&w, 0x78u, 8u) || !bit_put(&w, 0x01u, 8u)) {
        return 0;
    }
    for (bi = 0u; bi < boundary_count; ++bi) {
        size_t end = boundaries[bi];
        pos = bi == 0u ? 0u : boundaries[bi - 1u];
        if (!bit_put(&w, bi + 1u == boundary_count ? 1u : 0u, 1u) ||
            !bit_put(&w, 1u, 2u)) {
            return 0;
        }
        while (pos < end) {
            uint32_t symbol = plain[pos++];
            if (symbol <= 143u) {
                if (!bit_put(&w, reverse_bits(0x30u + symbol, 8u), 8u)) {
                    return 0;
                }
            } else {
                if (!bit_put(&w, reverse_bits(0x190u + (symbol - 144u), 9u),
                             9u)) {
                    return 0;
                }
            }
        }
        if (!bit_put(&w, 0u, 7u)) {
            return 0;
        }
    }
    if (w.count > 0u) {
        if (w.size >= w.cap) {
            return 0;
        }
        w.data[w.size++] = (uint8_t)(w.bits & 0xffu);
        w.bits = 0u;
        w.count = 0u;
    }
    {
        uint32_t adler = qwdeflate_adler32(plain, plain_size);
        int shift;
        for (shift = 24; shift >= 0; shift -= 8) {
            if (w.size >= w.cap) {
                return 0;
            }
            w.data[w.size++] = (uint8_t)((adler >> (unsigned)shift) & 0xffu);
        }
    }
    *out_size = w.size;
    return 1;
}

int main(void)
{
    const size_t plain_size = 2000000u;
    uint8_t *plain = (uint8_t *)malloc(plain_size);
    uint8_t *encoded;
    uint8_t *stored;
    size_t encoded_size = 0u;
    size_t stored_size = 0u;
    size_t bound;
    size_t i;
    int ok = 1;

    if (plain == NULL) {
        return 2;
    }
    for (i = 0u; i < plain_size; ++i) {
        plain[i] = (uint8_t)((i * 31u + (i / 257u) * 17u +
                              ((i & 0x10000u) ? 0x5au : 0xa5u)) & 0xffu);
    }
    bound = qwdeflate_zlib_bound(plain_size);
    encoded = (uint8_t *)malloc(bound);
    stored = (uint8_t *)malloc(qwdeflate_zlib_stored_bound(plain_size));
    if (encoded == NULL || stored == NULL) {
        free(plain);
        free(encoded);
        free(stored);
        return 2;
    }
    if (qwdeflate_deflate_zlib(plain, plain_size, encoded, bound,
                               &encoded_size) != QW_STATUS_OK ||
        qwdeflate_deflate_zlib_stored(plain, plain_size, stored,
                                      qwdeflate_zlib_stored_bound(plain_size),
                                      &stored_size) != QW_STATUS_OK) {
        fprintf(stderr, "compression failed\n");
        free(plain);
        free(encoded);
        free(stored);
        return 1;
    }
    ok = ok && test_stream(plain, plain_size, encoded, encoded_size, "dynamic",
                           0);
    ok = ok && test_stream(plain, plain_size, stored, stored_size, "stored", 1);
    {
        uint8_t *fixed = (uint8_t *)malloc(plain_size * 2u + 4096u);
        size_t fixed_size = 0u;
        if (fixed == NULL ||
            !build_fixed_blocks(plain, plain_size, 700000u, fixed,
                                plain_size * 2u + 4096u, &fixed_size)) {
            fprintf(stderr, "fixed-block fixture failed\n");
            ok = 0;
        } else {
            ok = ok && test_stream(plain, plain_size, fixed, fixed_size,
                                   "fixed-multiblock", 1);
        }
        free(fixed);
    }

    /* Invalid resume states are rejected before touching the reader. */
    {
        Reader reader;
        Writer writer;
        uint8_t out[16];
        QwDeflateStreamControlOptions options;
        QwDeflateResumeState bad;
        uint32_t flags = 0u;
        uint64_t written = 0u;
        memset(&reader, 0, sizeof(reader));
        reader.data = encoded;
        reader.size = encoded_size;
        memset(&writer, 0, sizeof(writer));
        writer.data = out;
        writer.cap = sizeof(out);
        memset(&options, 0, sizeof(options));
        options.struct_size = sizeof(options);
        options.wrapper = QW_DEFLATE_STREAM_ZLIB;
        options.read = read_cb;
        options.read_user = &reader;
        options.write = write_cb;
        options.write_user = &writer;
        memset(&bad, 0, sizeof(bad));
        bad.struct_size = sizeof(bad);
        bad.bit_skip = 8u;
        if (qwdeflate_inflate_stream_resumable(&options, &bad, NULL, &flags,
                                               &written) !=
            QW_STATUS_ERR_INVALID_ARGUMENT) {
            fprintf(stderr, "bad bit_skip accepted\n");
            ok = 0;
        }
        bad.bit_skip = 0u;
        bad.window_pos = QW_DEFLATE_RESUME_WINDOW;
        if (qwdeflate_inflate_stream_resumable(&options, &bad, NULL, &flags,
                                               &written) !=
            QW_STATUS_ERR_INVALID_ARGUMENT) {
            fprintf(stderr, "bad window_pos accepted\n");
            ok = 0;
        }
        memset(&bad, 0, sizeof(bad));
        bad.struct_size = 1u;
        if (qwdeflate_inflate_stream_resumable(&options, &bad, NULL, &flags,
                                               &written) !=
            QW_STATUS_ERR_INVALID_ARGUMENT) {
            fprintf(stderr, "bad struct_size accepted\n");
            ok = 0;
        }
    }
    free(plain);
    free(encoded);
    free(stored);
    if (!ok) {
        fprintf(stderr, "inflate_resume_test failed\n");
        return 1;
    }
    printf("inflate_resume_test passed (plain=%zu compressed=%zu stored=%zu)\n",
           plain_size, encoded_size, stored_size);
    return 0;
}
