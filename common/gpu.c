/*
 * GPU helpers shared by the GPU payloads. See gpu.h for the contract.
 *
 * Kept free of any console dependency so tests/host compiles this file
 * directly; it uses the C library, dlsym and the shared probe logger.
 */
#define _POSIX_C_SOURCE 200809L

#include "gpu.h"

#include <dlfcn.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "probe.h"

#define GPU_BUSY_PATH "/data/ps5-hw-probe/gpu-busy"

/* Overridable for the host test suite; NULL means the fixed /data path. */
static const char *g_marker_path;

/*
 * Resolve one AGC symbol and record the outcome. A missing symbol is a record,
 * not a dlsym error: the module simply does not export it, and the caller's
 * verdict depends on which one is missing.
 */
static void *resolve_symbol(void *handle, const char *name)
{
    void *sym = handle != NULL ? dlsym(handle, name) : NULL;

    probe_record("dlsym=%s result=%s", name, sym != NULL ? "ok" : "missing");
    return sym;
}

int gpu_resolve_entry_points(void *agc, void *driver, gpu_entry_points *out)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof *out);

    out->init = (gpu_init_fn)resolve_symbol(agc, "sceAgcInit");
    out->submit = (gpu_submit_fn)resolve_symbol(driver, "sceAgcDriverSubmitDcb");
    /*
     * sceAgcSuspendPoint is resolved but not required here: one submission
     * still executes without it, so the caller reports SKIP rather than FAIL
     * (gpu_skip_reason()).
     */
    out->suspend = (gpu_suspend_fn)resolve_symbol(agc, "sceAgcSuspendPoint");

    return (out->init != NULL && out->submit != NULL) ? 0 : -1;
}

const char *gpu_skip_reason(const gpu_entry_points *ep)
{
    if (ep != NULL && ep->suspend != NULL) {
        return NULL;
    }
    /* Wording is part of the output contract: "RESULT: SKIP <reason>" is what
     * the runner greps for (docs/02-architecture.md, "GPU path"). */
    return "sceAgcSuspendPoint unavailable";
}

int gpu_submit_then_suspend(const gpu_entry_points *ep, gpu_submission *desc,
                            int *suspend_rc)
{
    int rc;

    if (suspend_rc != NULL) {
        *suspend_rc = 0;
    }
    if (ep == NULL || ep->submit == NULL || ep->suspend == NULL || desc == NULL) {
        return -1; /* no submission is possible, so nothing is called */
    }

    rc = ep->submit(desc);
    if (rc != 0) {
        return rc; /* the reference breaks the loop here, without a suspend */
    }

    /* Immediately after the accepted submit, before any fence poll. This is
     * the call whose absence let only the first submission in a process run. */
    if (suspend_rc != NULL) {
        *suspend_rc = ep->suspend();
    } else {
        (void)ep->suspend();
    }
    return 0;
}

gpu_round_status gpu_submit_round(const gpu_entry_points *ep,
                                  gpu_submission *desc,
                                  gpu_fence_fn fence, void *fence_ctx,
                                  int *submit_rc, int *suspend_rc)
{
    int rc;

    if (submit_rc != NULL) {
        *submit_rc = 0;
    }
    if (suspend_rc != NULL) {
        *suspend_rc = 0;
    }
    if (ep == NULL || ep->suspend == NULL) {
        /* Without a suspend point only the first submission of a process
         * executes, so a repeated run must not start at all. */
        return GPU_ROUND_NO_SUSPEND;
    }

    rc = gpu_submit_then_suspend(ep, desc, suspend_rc);
    if (submit_rc != NULL) {
        *submit_rc = rc;
    }
    if (rc != 0) {
        return GPU_ROUND_SUBMIT_ERROR;
    }
    if (fence != NULL && !fence(fence_ctx)) {
        return GPU_ROUND_TIMEOUT;
    }
    return GPU_ROUND_FENCED;
}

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
