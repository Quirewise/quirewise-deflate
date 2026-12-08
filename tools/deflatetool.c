/*
 * deflatecmd: encode or decode raw / zlib / gzip streams.
 *
 *   deflatecmd --encode raw|zlib <in> <out>
 *   deflatecmd --decode raw|zlib|gzip <in> <out> --size BYTES
 *   deflatecmd --version
 *
 * Raw DEFLATE and gzip streams do not reliably record the uncompressed size in
 * a way this tool trusts, so decode takes it explicitly.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quirewise/deflate/deflate.h"

enum {
    DEFLATE_EXIT_OK = 0,
    DEFLATE_EXIT_USAGE = 2,
    DEFLATE_EXIT_FORMAT = 4,
    DEFLATE_EXIT_IO = 5,
    DEFLATE_EXIT_RESOURCE = 6
};

static unsigned char *read_all(const char *path, size_t *out_size) {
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
    if (length < 0 || fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    data = (unsigned char *)malloc(length > 0 ? (size_t)length : 1u);
    if (data != NULL && length > 0 &&
        fread(data, 1, (size_t)length, file) != (size_t)length) {
        free(data);
        data = NULL;
    }
    fclose(file);
    if (data != NULL) {
        *out_size = (size_t)length;
    }
    return data;
}

static int write_all(const char *path, const unsigned char *data, size_t size) {
    FILE *out = fopen(path, "wb");
    int ok;
    if (out == NULL) {
        return 0;
    }
    ok = size == 0u || fwrite(data, 1, size, out) == size;
    if (fclose(out) != 0) {
        ok = 0;
    }
    return ok;
}

static int mode_is(const char *mode, const char *name) {
    return strcmp(mode, name) == 0;
}

int main(int argc, char **argv) {
    const char *action = NULL;
    const char *mode = NULL;
    const char *input;
    const char *output;
    size_t size = 0;
    size_t output_capacity = 0;
    unsigned char *data;
    unsigned char *result;
    size_t result_size = 0;
    int have_size = 0;
    size_t index;

    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        printf("deflatecmd 0.9.0 (abi %u)\n", (unsigned)qwdeflate_abi_version());
        return DEFLATE_EXIT_OK;
    }
    if (argc < 5) {
        fprintf(stderr,
                "usage: deflatecmd --encode raw|zlib <in> <out>\n"
                "       deflatecmd --decode raw|zlib|gzip <in> <out> --size BYTES\n"
                "       deflatecmd --version\n");
        return DEFLATE_EXIT_USAGE;
    }
    action = argv[1];
    mode = argv[2];
    input = argv[3];
    output = argv[4];
    for (index = 5; index < (size_t)argc; index++) {
        if (strcmp(argv[index], "--size") == 0 && index + 1 < (size_t)argc) {
            char *end = NULL;
            unsigned long long value = strtoull(argv[++index], &end, 10);
            if (end == NULL || *end != '\0') {
                return DEFLATE_EXIT_USAGE;
            }
            output_capacity = (size_t)value;
            have_size = 1;
        } else {
            fprintf(stderr, "deflatecmd: unknown option %s\n", argv[index]);
            return DEFLATE_EXIT_USAGE;
        }
    }
    data = read_all(input, &size);
    if (data == NULL) {
        fprintf(stderr, "deflatecmd: cannot read %s\n", input);
        return DEFLATE_EXIT_IO;
    }
    if (strcmp(action, "--encode") == 0) {
        if (!mode_is(mode, "raw") && !mode_is(mode, "zlib")) {
            free(data);
            return DEFLATE_EXIT_USAGE;
        }
        output_capacity = mode_is(mode, "raw") ? qwdeflate_raw_bound(size)
                                               : qwdeflate_zlib_bound(size);
        if (output_capacity == SIZE_MAX) {
            free(data);
            return DEFLATE_EXIT_RESOURCE;
        }
        result = (unsigned char *)malloc(output_capacity > 0 ? output_capacity : 1u);
        if (result == NULL) {
            free(data);
            return DEFLATE_EXIT_RESOURCE;
        }
        if (mode_is(mode, "raw")) {
            if (qwdeflate_deflate_raw(data, size, result, output_capacity,
                                      &result_size) != QW_STATUS_OK) {
                free(result);
                free(data);
                return DEFLATE_EXIT_FORMAT;
            }
        } else if (qwdeflate_deflate_zlib(data, size, result, output_capacity,
                                          &result_size) != QW_STATUS_OK) {
            free(result);
            free(data);
            return DEFLATE_EXIT_FORMAT;
        }
    } else if (strcmp(action, "--decode") == 0) {
        QwStatus ok;
        if (!have_size || output_capacity == 0u) {
            free(data);
            return DEFLATE_EXIT_USAGE;
        }
        result = (unsigned char *)malloc(output_capacity);
        if (result == NULL) {
            free(data);
            return DEFLATE_EXIT_RESOURCE;
        }
        if (mode_is(mode, "raw")) {
            ok = qwdeflate_inflate_raw(data, size, result, output_capacity);
        } else if (mode_is(mode, "zlib")) {
            ok = qwdeflate_inflate_zlib(data, size, result, output_capacity);
        } else if (mode_is(mode, "gzip")) {
            ok = qwdeflate_inflate_gzip(data, size, result, output_capacity);
        } else {
            free(result);
            free(data);
            return DEFLATE_EXIT_USAGE;
        }
        if (ok != QW_STATUS_OK) {
            free(result);
            free(data);
            return DEFLATE_EXIT_FORMAT;
        }
        result_size = output_capacity;
    } else {
        free(data);
        return DEFLATE_EXIT_USAGE;
    }
    free(data);
    if (!write_all(output, result, result_size)) {
        free(result);
        return DEFLATE_EXIT_IO;
    }
    free(result);
    return DEFLATE_EXIT_OK;
}
