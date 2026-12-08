/*
 * Robustness smoke test: truncated and mutated compressed streams must never
 * crash, and inflate must never write past the caller's buffer.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/deflate/deflate.h"

static int failures = 0;

#define CHECK(cond, message)                                                 \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL: %s (%s:%d)\n", message, __FILE__,        \
                    __LINE__);                                               \
            failures++;                                                      \
        }                                                                    \
    } while (0)

#define CANARY 32u

static unsigned char *slurp(const char *path, size_t *out_size) {
    FILE *file = fopen(path, "rb");
    unsigned char *data;
    long length;
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    length = ftell(file);
    if (length <= 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    data = (unsigned char *)malloc((size_t)length);
    if (data != NULL && fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    if (data != NULL) {
        *out_size = (size_t)length;
    }
    return data;
}

static uint32_t rng_state = 0x9E3779B9u;

static uint32_t rng_next(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void inflate_guarded(const unsigned char *data, size_t size,
                            size_t expected) {
    unsigned char *buffer;
    size_t written = 0;
    int i;
    for (i = 0; i < 3; i++) {
        QwDeflateInflateStatus status;
        buffer = (unsigned char *)malloc(expected + 2u * CANARY);
        if (buffer == NULL) {
            return;
        }
        memset(buffer, 0xA5, CANARY);
        memset(buffer + CANARY, 0, expected);
        memset(buffer + CANARY + expected, 0x5A, CANARY);
        if (i == 0) {
            (void)qwdeflate_inflate_raw(data, size, buffer + CANARY, expected);
        } else if (i == 1) {
            status = qwdeflate_inflate_raw_bounded(data, size, buffer + CANARY,
                                                   expected, &written);
            (void)status;
        } else {
            (void)qwdeflate_inflate_zlib(data, size, buffer + CANARY, expected);
        }
        if (memcmp(buffer, "\xA5\xA5\xA5\xA5\xA5\xA5\xA5\xA5", 8) != 0 ||
            memcmp(buffer + CANARY + expected, "\x5A\x5A\x5A\x5A\x5A\x5A\x5A\x5A",
                   8) != 0) {
            CHECK(0, "inflate wrote outside the output buffer");
        }
        free(buffer);
    }
}

int main(int argc, char **argv) {
    const char *directory = getenv("QW_DEFLATE_DATA_DIR");
    char path[1024];
    size_t size = 0, truncation;
    unsigned char *data;
    uint32_t round, rounds = argc > 1 ? (uint32_t)strtoul(argv[1], NULL, 10) : 512u;

    if (directory == NULL || directory[0] == '\0') {
        directory = "tests/data/deflate";
    }
    CHECK(qwdeflate_abi_version() == QUIREWISE_DEFLATE_ABI_VERSION, "abi version");
    CHECK(qwdeflate_crc32("123456789", 9u) == 0xCBF43926u, "crc32 check vector");
    CHECK(qwdeflate_adler32("123456789", 9u) == 0x091E01DEu, "adler32 check vector");
    snprintf(path, sizeof(path), "%s/sample.zlib", directory);
    data = slurp(path, &size);
    CHECK(data != NULL, "fixture readable");
    if (data == NULL) {
        return 1;
    }
    for (truncation = 1; truncation < size; truncation++) {
        inflate_guarded(data, truncation, 4096u);
    }
    for (round = 0; round < rounds; round++) {
        size_t index = (size_t)(rng_next() % (uint32_t)size);
        unsigned char saved = data[index];
        data[index] = (unsigned char)(saved ^ (unsigned char)(rng_next() | 1u));
        inflate_guarded(data, size, 4096u);
        data[index] = saved;
    }
    free(data);
    if (failures != 0) {
        fprintf(stderr, "%d deflate robustness check(s) failed\n", failures);
        return 1;
    }
    printf("deflate robustness checks passed\n");
    return 0;
}
