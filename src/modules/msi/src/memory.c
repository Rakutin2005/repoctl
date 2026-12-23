#define _POSIX_C_SOURCE 200809L

#include "msi.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

char *msi_memory_wrap(const void *data, size_t size, size_t *out_size)
{
    char *out;
    size_t total;

    if (out_size) {
        *out_size = 0;
    }
    if (size > SIZE_MAX - 8U) {
        return NULL;
    }
    total = size + 8U;
    out = (char *)malloc(total ? total : 8U);
    if (!out) {
        return NULL;
    }
    out[0] = (char)(size & 0xffU);
    out[1] = (char)((size >> 8) & 0xffU);
    out[2] = (char)((size >> 16) & 0xffU);
    out[3] = (char)((size >> 24) & 0xffU);
    out[4] = (char)((size >> 32) & 0xffU);
    out[5] = (char)((size >> 40) & 0xffU);
    out[6] = (char)((size >> 48) & 0xffU);
    out[7] = (char)((size >> 56) & 0xffU);
    if (size && data) {
        memcpy(out + 8, data, size);
    }
    if (out_size) {
        *out_size = total;
    }
    return out;
}

const char *msi_memory_unwrap(const char *data, size_t *size)
{
    unsigned long long v;
    size_t i;

    if (size) {
        *size = 0;
    }
    if (!data) {
        return NULL;
    }
    v = 0;
    for (i = 0; i < 8; i++) {
        v |= ((unsigned long long)(unsigned char)data[i]) << (i * 8U);
    }
    if (size) {
        *size = (size_t)v;
    }
    return data + 8;
}

void msi_memory_wrap_free(char *data)
{
    free(data);
}
