#include <quirewise/deflate/deflate.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct Reader {
    const uint8_t *data;
    size_t size;
    size_t pos;
    size_t chunk;
    size_t fail_after;
    int cancel;
    int calls;
} Reader;

typedef struct Writer {
    uint8_t *data;
    size_t size;
    size_t cap;
    int count;
} Writer;

static QwStatus read_cb(void *user, uint8_t *dst, size_t capacity,
                        size_t *out_read)
{
    Reader *reader = (Reader *)user;
    size_t left = reader->size - reader->pos;
    size_t want = capacity < left ? capacity : left;
    reader->calls++;
    if (reader->fail_after != 0u && reader->calls >= (int)reader->fail_after) {
        return QW_STATUS_ERR_IO;
    }
    if (want > reader->chunk) {
        want = reader->chunk;
    }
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
    writer->count++;
    if (writer->size > writer->cap || size > writer->cap - writer->size) {
        return QW_STATUS_ERR_RESOURCE_LIMIT;
    }
    memcpy(writer->data + writer->size, data, size);
    writer->size += size;
    return QW_STATUS_OK;
}

static int cancel_cb(void *user)
{
    return ((Reader *)user)->cancel;
}

static int check_roundtrip(const uint8_t *plain, size_t plain_size,
                           const uint8_t *encoded, size_t encoded_size,
                           size_t chunk, size_t cancel_after, uint32_t interval,
                           QwStatus expected)
{
    Reader reader;
    Writer writer;
    QwDeflateStreamOptions options;
    uint64_t written = 0u;
    QwStatus status;

    memset(&reader, 0, sizeof(reader));
    reader.data = encoded;
    reader.size = encoded_size;
    reader.chunk = chunk;
    reader.fail_after = 0u;
    reader.cancel = cancel_after != 0u ? 1 : 0;
    memset(&writer, 0, sizeof(writer));
    writer.cap = plain_size;
    writer.data = (uint8_t *)malloc(plain_size ? plain_size : 1u);
    if (writer.data == NULL) {
        return 0;
    }
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    options.write = write_cb;
    options.write_user = &writer;
    options.cancel = cancel_after != 0u ? cancel_cb : NULL;
    options.cancel_user = &reader;
    options.max_output_bytes = 0u;
    options.cancel_interval = interval;
    if (cancel_after != 0u) {
        /* The decoder polls before starting and at each interval. */
        reader.cancel = 1;
        cancel_after = 0u;
    }
    status = qwdeflate_inflate_stream(&options, &written);
    if (status != expected) {
        fprintf(stderr, "status %d expected %d (chunk %zu)\n", (int)status,
                (int)expected, chunk);
        free(writer.data);
        return 0;
    }
    if (expected == QW_STATUS_OK) {
        if (written != plain_size || writer.size != plain_size ||
            memcmp(writer.data, plain, plain_size) != 0) {
            fprintf(stderr, "mismatch: written=%llu size=%zu expected=%zu\n",
                    (unsigned long long)written, writer.size, plain_size);
            free(writer.data);
            return 0;
        }
    } else if (cancel_after != 0u) {
        free(writer.data);
        return 0;
    }
    free(writer.data);
    return 1;
}

static int check_invalid(void)
{
    static const uint8_t bad_header[8] = {0x78u, 0x00u, 0x00u, 0x00u,
                                          0x00u, 0x00u, 0x00u, 0x00u};
    Reader reader;
    Writer writer;
    uint8_t storage[16];
    QwDeflateStreamOptions options;
    uint64_t written = 0u;

    memset(&reader, 0, sizeof(reader));
    reader.data = bad_header;
    reader.size = sizeof(bad_header);
    reader.chunk = sizeof(bad_header);
    memset(&writer, 0, sizeof(writer));
    writer.data = storage;
    writer.cap = sizeof(storage);
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    options.write = write_cb;
    options.write_user = &writer;
    return qwdeflate_inflate_stream(&options, &written) ==
           QW_STATUS_ERR_FORMAT;
}

static int check_limit(const uint8_t *plain, size_t plain_size,
                       const uint8_t *encoded, size_t encoded_size)
{
    Reader reader;
    Writer writer;
    uint8_t *storage;
    QwDeflateStreamOptions options;
    uint64_t written = 0u;
    QwStatus status;

    storage = (uint8_t *)malloc(plain_size ? plain_size : 1u);
    if (storage == NULL) {
        return 0;
    }
    memset(&reader, 0, sizeof(reader));
    reader.data = encoded;
    reader.size = encoded_size;
    reader.chunk = 17u;
    memset(&writer, 0, sizeof(writer));
    writer.data = storage;
    writer.cap = plain_size;
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    options.write = write_cb;
    options.write_user = &writer;
    options.max_output_bytes = plain_size - 1u;
    options.cancel_interval = 1024u;
    status = qwdeflate_inflate_stream(&options, &written);
    free(storage);
    return status == QW_STATUS_ERR_RESOURCE_LIMIT && written == plain_size - 1u;
}

static int check_callbacks(void)
{
    static const uint8_t plain[4] = {'a', 'b', 'c', 'd'};
    uint8_t encoded[1024];
    size_t encoded_size = 0u;
    Reader reader;
    QwDeflateStreamOptions options;
    uint64_t written = 0u;

    if (qwdeflate_deflate_zlib(plain, sizeof(plain), encoded, sizeof(encoded),
                               &encoded_size) != QW_STATUS_OK) {
        fprintf(stderr, "small compress failed\n");
        return 0;
    }
    memset(&reader, 0, sizeof(reader));
    reader.data = encoded;
    reader.size = encoded_size;
    reader.chunk = 1u;
    reader.fail_after = 1u;
    memset(&options, 0, sizeof(options));
    options.struct_size = sizeof(options);
    options.wrapper = QW_DEFLATE_STREAM_ZLIB;
    options.read = read_cb;
    options.read_user = &reader;
    /* A NULL writer is rejected before any callback is invoked. */
    {
        QwStatus status = qwdeflate_inflate_stream(&options, &written);
        if (status != QW_STATUS_ERR_INVALID_ARGUMENT) {
            fprintf(stderr, "null-writer status=%d\n", (int)status);
            return 0;
        }
    }
    {
        Writer writer;
        uint8_t output[16];
        memset(&writer, 0, sizeof(writer));
        writer.data = output;
        writer.cap = sizeof(output);
        options.write = write_cb;
        options.write_user = &writer;
        {
            QwStatus status = qwdeflate_inflate_stream(&options, &written);
            if (status != QW_STATUS_ERR_IO) {
                fprintf(stderr, "callback status=%d\n", (int)status);
                return 0;
            }
            return 1;
        }
    }
}

int main(void)
{
    const size_t plain_size = 200000u;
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
        unsigned x = (unsigned)i;
        plain[i] = (uint8_t)((i * 31u + (i / 257u) * 17u +
                              ((x & 0x10000u) ? 0x5au : 0xa5u)) & 0xffu);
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
    ok = ok && qwdeflate_deflate_zlib(plain, plain_size, encoded, bound,
                                      &encoded_size) == QW_STATUS_OK;
    {
        size_t capacity = qwdeflate_zlib_stored_bound(plain_size);
        ok = ok && qwdeflate_deflate_zlib_stored(plain, plain_size, stored,
                                                  capacity, &stored_size) ==
                       QW_STATUS_OK;
    }
    if (ok) {
        static const size_t chunks[] = {1u, 2u, 3u, 7u, 31u, 8192u};
        size_t c;
        for (c = 0u; c < sizeof(chunks) / sizeof(chunks[0]); ++c) {
            if (!check_roundtrip(plain, plain_size, encoded, encoded_size,
                                 chunks[c], 0u, 0u, QW_STATUS_OK)) {
                fprintf(stderr, "roundtrip dynamic chunk %zu\n", chunks[c]);
                ok = 0;
            }
            if (!check_roundtrip(plain, plain_size, stored, stored_size,
                                 chunks[c], 0u, 0u, QW_STATUS_OK)) {
                fprintf(stderr, "roundtrip stored chunk %zu\n", chunks[c]);
                ok = 0;
            }
        }
        if (!check_roundtrip(plain, plain_size, encoded, encoded_size,
                             13u, 1u, 1024u, QW_STATUS_ERR_CANCELLED)) {
            fprintf(stderr, "cancel case\n"); ok = 0;
        }
        if (!check_roundtrip(plain, plain_size, encoded, encoded_size,
                             64u, 0u, 1u, QW_STATUS_OK)) {
            fprintf(stderr, "interval case\n"); ok = 0;
        }
        if (!check_limit(plain, plain_size, encoded, encoded_size)) {
            fprintf(stderr, "limit case\n"); ok = 0;
        }
        if (!check_invalid()) {
            fprintf(stderr, "invalid case\n"); ok = 0;
        }
        if (!check_callbacks()) {
            fprintf(stderr, "callback case\n"); ok = 0;
        }
    }
    free(plain);
    free(encoded);
    free(stored);
    if (!ok) {
        fprintf(stderr, "inflate_stream_test failed\n");
        return 1;
    }
    printf("inflate_stream_test passed (plain=%zu compressed=%zu stored=%zu)\n",
           plain_size, encoded_size, stored_size);
    return 0;
}
