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
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

static int marker_now_mono(long long *seconds)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return -1;
    }
    *seconds = (long long)ts.tv_sec;
    return 0;
}

int gpu_marker_is_stale(long long stored_mono_s, long long current_mono_s)
{
    /*
     * Strictly more than the tolerance ahead, so current == stored - tolerance
     * is still the same boot. A stored value at or below the tolerance cannot
     * be more than tolerance ahead of a non-negative current clock, and the
     * early return also avoids subtracting into negative values or overflowing
     * on a corrupt field.
     */
    if (stored_mono_s <= (long long)GPU_MARKER_BOOT_TOLERANCE_S) {
        return 0;
    }
    return current_mono_s <
           stored_mono_s - (long long)GPU_MARKER_BOOT_TOLERANCE_S;
}

void gpu_marker_set_path(const char *path)
{
    g_marker_path = path;
}

const char *gpu_marker_path(void)
{
    return g_marker_path != NULL ? g_marker_path : GPU_BUSY_PATH;
}

/*
 * Read the first parseable boot_mono from the marker.
 *
 * Returns 1 when a field was found and parsed, 0 when the file has content but
 * no usable boot_mono, -1 when the file is absent/unreadable, and -2 when it is
 * empty (which the old contract treats as absent).
 */
static int marker_read_boot_mono(long long *out)
{
    const char *path = gpu_marker_path();
    char line[256];
    FILE *f = fopen(path, "rb");
    int saw_content = 0;

    if (f == NULL) {
        return -1; /* absent -> the previous run cleared it, or never ran */
    }

    while (fgets(line, sizeof line, f) != NULL) {
        char *end = NULL;
        char *value;
        long long parsed;

        saw_content = 1;
        if (strncmp(line, "boot_mono=", 10) != 0) {
            continue;
        }
        value = line + 10;
        errno = 0;
        parsed = strtoll(value, &end, 10);
        if (end == value || errno != 0) {
            continue;
        }
        while (*end == ' ' || *end == '\t' || *end == '\r' || *end == '\n') {
            end++;
        }
        if (*end != '\0' || parsed < 0) {
            continue;
        }
        *out = parsed;
        (void)fclose(f);
        return 1;
    }

    (void)fclose(f);
    return saw_content ? 0 : -2;
}

gpu_marker_state gpu_marker_check(void)
{
    long long stored_mono;
    long long current_mono;
    int read_rc = marker_read_boot_mono(&stored_mono);

    if (read_rc == -1 || read_rc == -2) {
        return GPU_MARKER_ABSENT;
    }
    if (read_rc == 0) {
        /* Fail closed: a marker without a usable boot_mono cannot prove it is
         * from an earlier boot, so it must keep refusing in this boot. */
        probe_record("gpu-busy=unreadable reason=no-boot-mono action=refused");
        return GPU_MARKER_WEDGED;
    }
    if (marker_now_mono(&current_mono) != 0) {
        probe_record("gpu-busy=unreadable reason=clock action=refused");
        return GPU_MARKER_WEDGED;
    }
    if (!gpu_marker_is_stale(stored_mono, current_mono)) {
        return GPU_MARKER_WEDGED;
    }

    /*
     * Monotonic time resets at boot, so the stored value being ahead of the
     * current clock means this marker was written by an earlier boot. Clear it
     * and let this run proceed, but record the decision: discarding a marker
     * is never silent. If the unlink fails the boot identity still proves the
     * marker is stale (the stack is not this boot's), so continue as well; the
     * next write will replace it, and a failure there is recorded separately.
     */
    if (gpu_marker_clear() == 0) {
        probe_record("gpu-busy=stale stored_mono=%lld current_mono=%lld "
                     "action=cleared",
                     stored_mono, current_mono);
    } else {
        probe_record("gpu-busy=stale stored_mono=%lld current_mono=%lld "
                     "action=clear-failed",
                     stored_mono, current_mono);
    }
    return GPU_MARKER_STALE;
}

int gpu_marker_present(void)
{
    return gpu_marker_check() == GPU_MARKER_WEDGED ? 1 : 0;
}

int gpu_marker_write(void)
{
    const char *path = gpu_marker_path();
    long long mono;
    char written[32] = "unknown";
    char body[512];
    time_t now;
    struct tm *tm;
    FILE *f;
    int n;

    if (marker_now_mono(&mono) != 0) {
        return -1;
    }
    now = time(NULL);
    if (now != (time_t)-1) {
        tm = gmtime(&now);
        if (tm != NULL) {
            (void)strftime(written, sizeof written, "%Y-%m-%dT%H:%M:%SZ", tm);
        }
    }

    n = snprintf(body, sizeof body,
                 "probe=%s version=%s\n"
                 "written=%s\n"
                 "boot_mono=%lld\n"
                 "state=wedged\n",
                 probe_name(), probe_version(), written, mono);
    if (n < 0 || (size_t)n >= sizeof body) {
        return -1;
    }

    f = fopen(path, "wb");
    if (f == NULL) {
        return -1;
    }
    if (fwrite(body, 1, (size_t)n, f) != (size_t)n) {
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
