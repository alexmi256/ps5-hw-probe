/*
 * GPU-safety helpers shared by the GPU payloads. See gpu.h for the contract.
 *
 * Kept free of any console dependency so tests/host compiles this file
 * directly; it uses only the C library.
 */
#define _POSIX_C_SOURCE 200809L

#include "gpu.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define GPU_BUSY_PATH "/data/ps5-hw-probe/gpu-busy"

/* Overridable for the host test suite; NULL means the fixed /data path. */
static const char *g_marker_path;

size_t gpu_ladder_plan(size_t requested_mib, size_t *sizes, size_t capacity)
{
    size_t count = 0;
    size_t cur = requested_mib;

    while (count < capacity) {
        sizes[count++] = cur;
        if (cur <= GPU_LADDER_MIN_MIB) {
            break;
        }
        cur /= 2u;
        if (cur < GPU_LADDER_MIN_MIB) {
            cur = GPU_LADDER_MIN_MIB;
        }
    }
    return count;
}

void gpu_marker_set_path(const char *path)
{
    g_marker_path = path;
}

const char *gpu_marker_path(void)
{
    return g_marker_path != NULL ? g_marker_path : GPU_BUSY_PATH;
}

int gpu_marker_present(void)
{
    const char *path = gpu_marker_path();
    FILE *f = fopen(path, "rb");
    int c;

    if (f == NULL) {
        return 0; /* absent -> the previous run cleared it, or never ran */
    }
    c = fgetc(f);
    (void)fclose(f);
    return c != EOF; /* exists and non-empty */
}

int gpu_marker_write(void)
{
    const char *path = gpu_marker_path();
    FILE *f = fopen(path, "wb");

    if (f == NULL) {
        return -1;
    }
    if (fputs("wedged\n", f) < 0) {
        (void)fclose(f);
        return -1;
    }
    return fclose(f) == 0 ? 0 : -1;
}

int gpu_marker_clear(void)
{
    /* ENOENT is the state we want, not an error. */
    if (unlink(gpu_marker_path()) != 0 && errno != ENOENT) {
        return -1;
    }
    return 0;
}
