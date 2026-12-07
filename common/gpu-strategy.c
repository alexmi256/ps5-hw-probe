/*
 * Inter-submission strategies for gpu-smoke. See gpu-strategy.h for the
 * contract and the reasoning behind each inferred signature.
 *
 * Kept free of any console dependency so tests/host compiles this file
 * directly; it uses dlsym, the C library and the shared probe logger.
 */
#define _POSIX_C_SOURCE 200809L

#include "gpu-strategy.h"

#include <dlfcn.h>
#include <string.h>
#include <time.h>

#include "probe.h"

/* The one SKIP reason every unavailable strategy reports. Wording is part of
 * the output contract (docs/02-architecture.md, "GPU path"). */
#define STRATEGY_UNAVAILABLE "strategy unavailable"

const char *gpu_strategy_name(gpu_strategy strategy)
{
    switch (strategy) {
    case GPU_STRATEGY_PLAIN:
        return "plain";
    case GPU_STRATEGY_WAIT_CLEAR:
        return "wait_clear";
    case GPU_STRATEGY_RESET:
        return "reset";
    case GPU_STRATEGY_SET_MODE:
        return "set_mode";
    case GPU_STRATEGY_MULTI:
        return "multi";
    default:
        return "unknown";
    }
}

int gpu_strategy_parse(const char *text, size_t len, gpu_strategy *out)
{
    gpu_strategy strategy;

    if (text == NULL || out == NULL) {
        return -1;
    }

    for (strategy = GPU_STRATEGY_PLAIN;
         strategy < GPU_STRATEGY_COUNT;
         strategy = (gpu_strategy)((int)strategy + 1)) {
        const char *name = gpu_strategy_name(strategy);

        if (strlen(name) == len && memcmp(text, name, len) == 0) {
            *out = strategy;
            return 0;
        }
    }
    return -1;
}

/*
 * Resolve one optional symbol and record its outcome exactly once. A missing
 * optional symbol is a record, not a dlsym error: the caller decides whether
 * the selected strategy can run.
 */
static void *resolve_symbol(void *handle, const char *name)
{
    void *sym = handle != NULL ? dlsym(handle, name) : NULL;

    probe_record("dlsym=%s result=%s", name, sym != NULL ? "ok" : "missing");
    return sym;
}

int gpu_strategy_resolve(void *agc, void *driver, gpu_strategy_ops *out)
{
    if (out == NULL) {
        return -1;
    }
    memset(out, 0, sizeof *out);

    /* libSceAgc symbols. sceAgcSuspendPoint is already resolved (and recorded)
     * by gpu_resolve_entry_points(); do not resolve it a second time. */
    out->suspend_point_and_check_status =
        resolve_symbol(agc, "sceAgcSuspendPointAndCheckStatus");
    out->set_submit_mode =
        (gpu_strategy_int_fn)resolve_symbol(agc, "sceAgcSetSubmitMode");

    /* libSceAgcDriver symbols. sceAgcDriverSubmitDcb is already resolved (and
     * recorded) by gpu_resolve_entry_points(). */
    out->submit_command_buffer =
        resolve_symbol(driver, "sceAgcDriverSubmitCommandBuffer");
    out->agr_submit_dcb =
        resolve_symbol(driver, "sceAgcDriverAgrSubmitDcb");
    out->agr_submit_multi_dcbs =
        (gpu_strategy_multi_fn)resolve_symbol(driver,
                                              "sceAgcDriverAgrSubmitMultiDcbs");
    out->reset_gc =
        (gpu_strategy_void_fn)resolve_symbol(driver, "sceAgcDriverResetGc");
    out->is_suspend_point_in_flight =
        (gpu_strategy_void_fn)resolve_symbol(
            driver, "sceAgcDriverIsSuspendPointInFlight");
    out->is_suspend_point_in_flight_direct =
        resolve_symbol(driver, "sceAgcDriverIsSuspendPointInFlightDirect");
    out->cwsr_suspend_acq =
        resolve_symbol(driver, "sceAgcDriverCwsrSuspendAcq");

    return 0;
}

const char *gpu_strategy_unavailable(const gpu_strategy_ops *ops,
                                     gpu_strategy strategy)
{
    switch (strategy) {
    case GPU_STRATEGY_PLAIN:
        return NULL; /* no optional symbol is needed */
    case GPU_STRATEGY_WAIT_CLEAR:
        return ops != NULL && ops->is_suspend_point_in_flight != NULL
                   ? NULL
                   : STRATEGY_UNAVAILABLE;
    case GPU_STRATEGY_RESET:
        return ops != NULL && ops->reset_gc != NULL ? NULL
                                                     : STRATEGY_UNAVAILABLE;
    case GPU_STRATEGY_SET_MODE:
        return ops != NULL && ops->set_submit_mode != NULL
                   ? NULL
                   : STRATEGY_UNAVAILABLE;
    case GPU_STRATEGY_MULTI:
        return ops != NULL && ops->agr_submit_multi_dcbs != NULL
                   ? NULL
                   : STRATEGY_UNAVAILABLE;
    default:
        return STRATEGY_UNAVAILABLE;
    }
}

int gpu_strategy_begin(const gpu_strategy_ops *ops, gpu_strategy strategy,
                       int submit_mode, int *rc_out)
{
    int rc;

    if (rc_out != NULL) {
        *rc_out = 0;
    }
    if (strategy != GPU_STRATEGY_SET_MODE) {
        return 0;
    }
    if (ops == NULL || ops->set_submit_mode == NULL) {
        return -1;
    }

    probe_record("strategy=set_mode rc=pending submit_mode=%d", submit_mode);
    rc = ops->set_submit_mode(submit_mode);
    probe_record("strategy=set_mode submit_mode=%d rc=%d", submit_mode, rc);
    if (rc_out != NULL) {
        *rc_out = rc;
    }
    return 0;
}

static uint64_t elapsed_us(const struct timespec *start,
                           const struct timespec *end)
{
    long long sec = (long long)end->tv_sec - (long long)start->tv_sec;
    long long nsec = (long long)end->tv_nsec - (long long)start->tv_nsec;

    if (nsec < 0) {
        sec--;
        nsec += 1000000000LL;
    }
    return (uint64_t)(sec * 1000000LL + nsec / 1000);
}

/*
 * Poll sceAgcDriverIsSuspendPointInFlight until it returns 0 (not in flight) or
 * the deadline expires. Returns 0 when clear, -1 on timeout, and writes the
 * last observed rc to *last_rc. A negative error is treated like "still in
 * flight": the bounded timeout is what stops the loop.
 */
static int wait_until_clear(gpu_strategy_void_fn is_in_flight,
                            unsigned timeout_ms, int *last_rc)
{
    const uint64_t deadline_us = (uint64_t)timeout_ms * 1000ULL;
    const struct timespec delay = {0, 1000000}; /* 1 ms */
    struct timespec t0;
    int rc;

    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        struct timespec now;

        rc = is_in_flight();
        if (last_rc != NULL) {
            *last_rc = rc;
        }
        if (rc == 0) {
            return 0;
        }

        clock_gettime(CLOCK_MONOTONIC, &now);
        if (elapsed_us(&t0, &now) >= deadline_us) {
            return -1;
        }
        (void)nanosleep(&delay, NULL);
    }
}

gpu_strategy_status gpu_strategy_round(const gpu_entry_points *ep,
                                       const gpu_strategy_ops *ops,
                                       gpu_strategy strategy,
                                       unsigned iteration,
                                       unsigned wait_timeout_ms,
                                       gpu_submission *desc,
                                       gpu_fence_fn fence, void *fence_ctx,
                                       gpu_strategy_result *out)
{
    gpu_strategy_result local;
    const char *api = "sceAgcDriverSubmitDcb";
    int submit_rc = 0;
    int suspend_rc = 0;
    int extra_rc = 0;

    if (out == NULL) {
        out = &local;
    }
    out->status = GPU_STRATEGY_FENCED;
    out->api = api;
    out->submit_rc = 0;
    out->suspend_rc = 0;
    out->extra_rc = 0;

    if (ep == NULL || ep->suspend == NULL) {
        /* Without a suspend point only the first submission of a process
         * executes, so nothing may be called. */
        out->status = GPU_STRATEGY_NO_SUSPEND;
        return out->status;
    }
    if (gpu_strategy_unavailable(ops, strategy) != NULL) {
        out->status = GPU_STRATEGY_UNAVAILABLE;
        return out->status;
    }
    if (desc == NULL || ep->submit == NULL) {
        out->status = GPU_STRATEGY_SUBMIT_ERROR;
        out->submit_rc = -1;
        return out->status;
    }

    /* reset: one call between iterations, never before the first. */
    if (strategy == GPU_STRATEGY_RESET && iteration > 0) {
        probe_record("iter=%u rc=pending call=reset strategy=reset", iteration);
        extra_rc = ops->reset_gc();
    }

    if (strategy == GPU_STRATEGY_MULTI && iteration > 0) {
        uint32_t *addresses[1];
        uint32_t sizes[1];

        api = "sceAgcDriverAgrSubmitMultiDcbs";
        addresses[0] = (uint32_t *)desc->words;
        sizes[0] = desc->count;

        out->api = api;
        probe_record("iter=%u rc=pending call=submit api=%s strategy=multi",
                     iteration, api);
        submit_rc = ops->agr_submit_multi_dcbs(addresses, sizes, 1);
    } else {
        probe_record("iter=%u rc=pending call=submit api=%s strategy=%s",
                     iteration, api, gpu_strategy_name(strategy));
        submit_rc = ep->submit(desc);
    }

    out->submit_rc = submit_rc;
    if (submit_rc != 0) {
        out->extra_rc = extra_rc;
        out->status = GPU_STRATEGY_SUBMIT_ERROR;
        return out->status;
    }

    probe_record("iter=%u rc=pending call=suspend strategy=%s", iteration,
                 gpu_strategy_name(strategy));
    suspend_rc = ep->suspend();
    out->suspend_rc = suspend_rc;

    if (strategy == GPU_STRATEGY_WAIT_CLEAR) {
        int last_rc = 0;

        probe_record("iter=%u rc=pending call=wait_clear strategy=wait_clear",
                     iteration);
        if (wait_until_clear(ops->is_suspend_point_in_flight, wait_timeout_ms,
                             &last_rc) != 0) {
            out->extra_rc = last_rc;
            out->status = GPU_STRATEGY_WAIT_TIMEOUT;
            return out->status;
        }
        extra_rc = last_rc; /* 0: the last poll reported not-in-flight */
    }

    out->extra_rc = extra_rc;

    if (fence != NULL && !fence(fence_ctx)) {
        out->status = GPU_STRATEGY_TIMEOUT;
        return out->status;
    }
    out->status = GPU_STRATEGY_FENCED;
    return out->status;
}
