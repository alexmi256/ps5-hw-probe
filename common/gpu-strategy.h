#ifndef PS5_PROBE_GPU_STRATEGY_H
#define PS5_PROBE_GPU_STRATEGY_H

/*
 * Inter-submission strategies for gpu-smoke (issue #33).
 *
 * On firmware 13.60 only the first AGC submission in a process ever completes.
 * Calling sceAgcSuspendPoint after every submit (issue #29) is necessary but not
 * sufficient: the reference implementation hangs the same way. These strategies
 * let one hardware session bisect *why* the second submission never fences:
 *
 *   plain      the existing submit -> suspend -> fence round; the comparison
 *              baseline.
 *   wait_clear submit -> suspend -> poll sceAgcDriverIsSuspendPointInFlight
 *              until it reports not-in-flight, then fence.
 *   reset      call sceAgcDriverResetGc between iterations, recording its rc.
 *   set_mode   call sceAgcSetSubmitMode with the configured submit_mode value
 *              once before the loop, recording the value and the rc.
 *   multi      use sceAgcDriverAgrSubmitMultiDcbs instead of
 *              sceAgcDriverSubmitDcb for the second and later iterations.
 *
 * The optional symbols have no AGC headers. The function-pointer arities below
 * are inferred (the comments say from what) and are deliberately the narrowest
 * shape the call can have. If a strategy needs a symbol that did not resolve,
 * gpu_strategy_unavailable() says so and the caller must emit
 * "RESULT: SKIP strategy unavailable" rather than falling back to plain.
 *
 * This module is host-testable: it uses dlsym, the probe logger and the shared
 * gpu_entry_points, and tests/host supplies fake function pointers.
 */

#include <stddef.h>
#include <stdint.h>

#include "gpu.h"

typedef enum {
    GPU_STRATEGY_PLAIN = 0,
    GPU_STRATEGY_WAIT_CLEAR,
    GPU_STRATEGY_RESET,
    GPU_STRATEGY_SET_MODE,
    GPU_STRATEGY_MULTI,
    GPU_STRATEGY_COUNT
} gpu_strategy;

/* Stable lowercase names used in config and records. Never NULL. */
const char *gpu_strategy_name(gpu_strategy strategy);

/*
 * Parse one config value (exactly one of the names above, no surrounding
 * whitespace). Returns 0 and writes *out on success, -1 on an unknown name or
 * an empty value. On failure *out is untouched.
 */
int gpu_strategy_parse(const char *text, size_t len, gpu_strategy *out);

/*
 * Function-pointer types for the unresolved AGC symbols. Each cast is made
 * once, at resolution, and each field in gpu_strategy_ops documents why that
 * arity was chosen. See gpu-strategy.c for the evidence used.
 */
typedef int (*gpu_strategy_void_fn)(void);
typedef int (*gpu_strategy_int_fn)(int);
typedef int (*gpu_strategy_multi_fn)(void *addresses, void *sizes, int count);

typedef struct {
    /*
     * sceAgcDriverIsSuspendPointInFlight: int (*)(void). The name asks a
     * yes/no question about global suspend state and the clean-room AnyPS5
     * implementation defines it with no parameters. No header exists, so a
     * zero-argument call is the only shape that cannot invent a pointer.
     * 0 means "not in flight".
     */
    gpu_strategy_void_fn is_suspend_point_in_flight;

    /*
     * sceAgcDriverResetGc: int (*)(void). No public prototype or clean-room
     * implementation exists. The symbol is an action on the global graphics
     * context created by sceAgcInit, and its sibling no-argument driver calls
     * (IsSuspendPointInFlight, CwsrSuspendAcq) take no context either, so the
     * inferred arity is zero. The caller records it before and after the call;
     * a wrong guess is a named record rather than a silent blank tail.
     */
    gpu_strategy_void_fn reset_gc;

    /*
     * sceAgcSetSubmitMode: int (*)(int). AnyPS5's clean-room Suspend.cpp
     * defines sceAgcSetSubmitMode(std::uint32_t mode); one integer in edi.
     * int vs uint32_t does not change the SysV ABI for values this config
     * allows (0..INT_MAX).
     */
    gpu_strategy_int_fn set_submit_mode;

    /*
     * sceAgcDriverAgrSubmitMultiDcbs:
     *   int (*)(void *addresses, void *sizes, int count).
     * Both AnyPS5 (Dcb.cpp) and SharpEmu (AgcExports.Submissions.cs) describe
     * the ABI as an array of command-buffer addresses, an array of dword
     * counts, and a count. That is three arguments, and the first two are
     * pointers, so this is not reducible to int (*)(void*).
     */
    gpu_strategy_multi_fn agr_submit_multi_dcbs;

    /*
     * Resolved for discovery only. They are recorded as dlsym=... result=ok
     * but never called: their arity is not established, or (for
     * sceAgcDriverSubmitCommandBuffer) the call needs a queue context this
     * payload does not own. A future strategy must add a typed field and a
     * comment before invoking one.
     */
    void *suspend_point_and_check_status;
    void *submit_command_buffer;
    void *agr_submit_dcb;
    void *is_suspend_point_in_flight_direct;
    void *cwsr_suspend_acq;
} gpu_strategy_ops;

/*
 * Resolve the optional symbols from `agc` and `driver`, recording exactly one
 * "dlsym=<name> result=ok|missing" line per symbol. Never calls anything.
 * Returns 0 (resolution itself cannot fail; availability is a per-strategy
 * question) or -1 when `out` is NULL.
 */
int gpu_strategy_resolve(void *agc, void *driver, gpu_strategy_ops *out);

/*
 * The reason a strategy cannot run, or NULL when it can. The wording is part of
 * the output contract: a caller emits it as "RESULT: SKIP strategy unavailable"
 * when non-NULL. plain never needs an optional symbol.
 */
const char *gpu_strategy_unavailable(const gpu_strategy_ops *ops,
                                     gpu_strategy strategy);

/*
 * Run the pre-loop part of a strategy. For set_mode this records a pending
 * line, calls sceAgcSetSubmitMode(submit_mode), records the value and rc, and
 * stores the rc in *rc_out. For every other strategy it does nothing and sets
 * *rc_out to 0.
 *
 * Returns 0 on success (including "nothing to do"), -1 when set_mode is
 * selected but its symbol is missing. The caller checks availability first.
 */
int gpu_strategy_begin(const gpu_strategy_ops *ops, gpu_strategy strategy,
                       int submit_mode, int *rc_out);

typedef enum {
    GPU_STRATEGY_FENCED = 0,  /* all calls ran and the fence landed */
    GPU_STRATEGY_SUBMIT_ERROR,/* submit refused; suspend/fence not called */
    GPU_STRATEGY_NO_SUSPEND,  /* no suspend point: nothing was called */
    GPU_STRATEGY_UNAVAILABLE, /* a symbol this strategy needs is missing */
    GPU_STRATEGY_WAIT_TIMEOUT,/* wait_clear did not report clear in time */
    GPU_STRATEGY_TIMEOUT      /* the fence did not land */
} gpu_strategy_status;

typedef struct {
    gpu_strategy_status status;
    const char *api;   /* submission API actually used */
    int submit_rc;
    int suspend_rc;
    int extra_rc;      /* reset rc, wait-clear last rc, else 0 */
} gpu_strategy_result;

/*
 * Run one iteration of `strategy`:
 *
 *   plain      submit, suspend, fence
 *   wait_clear submit, suspend, bounded clear poll, fence
 *   reset      reset (iteration > 0), submit, suspend, fence
 *   set_mode   submit, suspend, fence   (the mode was set by begin())
 *   multi      SubmitDcb on iteration 0, AgrSubmitMultiDcbs afterwards, with
 *              suspend and fence in the same positions
 *
 * The module writes "rc=pending" before every driver call, so a hang names its
 * own location. `out` receives the API name and the rc of each step. `fence`
 * may be NULL when the caller fences elsewhere; it is then treated as landed.
 *
 * This is the function tests/host drives with fake function pointers to pin the
 * call order and the SKIP when a strategy's symbols are absent.
 */
gpu_strategy_status gpu_strategy_round(const gpu_entry_points *ep,
                                       const gpu_strategy_ops *ops,
                                       gpu_strategy strategy,
                                       unsigned iteration,
                                       unsigned wait_timeout_ms,
                                       gpu_submission *desc,
                                       gpu_fence_fn fence, void *fence_ctx,
                                       gpu_strategy_result *out);

#endif /* PS5_PROBE_GPU_STRATEGY_H */
