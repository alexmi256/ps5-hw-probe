#ifndef PS5_PROBE_PROBE_H
#define PS5_PROBE_PROBE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Shared output channel for hardware-probe payloads.
 *
 * Payload stdout never reaches the loader socket (see docs/02-architecture.md,
 * "Output channel"), so a payload leaves its verdict in a flat file at a path
 * the runner can fetch by exact name. Every record is flushed as it is written
 * so that a console that hangs mid-test still leaves the records produced so
 * far, and the verdict line is fsync'd before the process returns.
 *
 * No console headers, no SCE types: this header and probe.c compile for the
 * payload and for the host test suite from the same source.
 */

/*
 * How probe_open_flags() treats an existing log. The default is append: a
 * rerun keeps the previous records, so evidence from an earlier run is still
 * reachable. A payload that wants a fresh file may ask for PROBE_LOG_TRUNCATE,
 * which truncates once at the start of the run. Either decision is recorded in
 * a "log=append path=..." or "log=truncated path=..." line.
 *
 * Truncate removes earlier runs, not the identity of the run that is starting.
 * A runner such as tools/burn-in.sh appends a "run=<epoch>-<pid> profile=...
 * size_mib=... seconds=..." marker before launching, and probe_open_flags()
 * keeps the last such marker when it truncates. The file therefore still names
 * its own run, which is what lets the runner refuse a second overlapping run.
 */
#define PROBE_LOG_APPEND 0u
#define PROBE_LOG_TRUNCATE 1u

/* The config-file spelling of the same choice: log_mode=append|truncate. */
typedef enum {
    PROBE_LOG_MODE_APPEND = 0,
    PROBE_LOG_MODE_TRUNCATE = 1
} probe_log_mode;

/*
 * Open the probe's log file and write the header records, flushed immediately:
 *
 *   probe=<name> version=<version>
 *   log=append|truncated path=<resolved path>
 *   run=<epoch>-<pid> profile=... size_mib=... seconds=...   (truncate only,
 *                                                             when the runner
 *                                                             left a marker)
 *
 * The path is "/data/probe-<name>.log" unless probe_set_path() overrode it.
 * probe_open() is the same call with PROBE_LOG_APPEND, so an existing log is
 * preserved by default. Returns 0 on success, -1 if the file could not be
 * opened or written.
 */
int probe_open(const char *name, const char *version);
int probe_open_flags(const char *name, const char *version, unsigned flags);

/* probe_open_flags() with a config-file mode instead of raw bits. */
int probe_open_mode(const char *name, const char *version, probe_log_mode mode);

/* "append" or "truncate": the config-file spelling, for a config record. */
const char *probe_log_mode_name(probe_log_mode mode);

/*
 * Whether the per-iteration records (the submit/dispatch/frame lines) for
 * 0-based `iteration` should be written. `log_every` is the config value; 0 is
 * treated as 1. Every Nth iteration is written, and `last` is always written
 * whatever the interval is, so the final frame/dispatch is never sampled away.
 *
 * The per-iteration records themselves stay O(1) lines: sampling changes how
 * often that fixed-size group is written, never how much one iteration writes.
 */
int probe_log_iteration(uint64_t iteration, unsigned log_every, int last);

/*
 * Whether a histogram should be written after a full-region verify. A clean
 * non-final verify is silent; an iteration with mismatches writes one; the
 * final verify always writes exactly one, clean or not. The caller still owns
 * the 16 bucket records and must not emit them twice for the final verify.
 */
int probe_log_histogram(int verified, size_t mismatches, int last);

/*
 * The probe name and version passed to the last successful open, or "unknown"
 * before one. The GPU busy marker records them so an operator reading the file
 * over FTP can tell which payload left it behind.
 */
const char *probe_name(void);
const char *probe_version(void);

/*
 * The log path resolved by the last probe_open()/probe_open_flags() call, or
 * the override set by probe_set_path() when no open has happened yet. This is
 * the path a payload must print, rather than reconstructing the filename from
 * the probe name and letting the two drift apart. Returns NULL only when
 * neither an override nor an open has supplied a path.
 */
const char *probe_path(void);

/*
 * Write one "key=value" line (probe_record appends the newline) and flush it
 * immediately. Returns 0 on success, -1 on failure or if the log is not open.
 */
int probe_record(const char *fmt, ...);

/*
 * Write the verdict and close the log, then return the process exit code.
 *
 *   failed < 0  -> "RESULT: SKIP <reason>"    (reason formatted from fmt)
 *   failed == 0 -> "RESULT: PASS"
 *   failed > 0  -> "RESULT: FAIL <n> errors"
 *
 * The exit code is 0 for PASS and SKIP, 1 for FAIL. `fmt` is used only for
 * SKIP and must be non-NULL there; it is ignored for PASS and FAIL. The line
 * is flushed, fsync'd, and the file is closed before returning. If the log was
 * never opened (or probe_open() failed), probe_result() returns 1 without
 * writing: a payload that cannot write its verdict has not passed.
 */
int probe_result(int failed, const char *fmt, ...);

/*
 * Override the log path used by probe_open(). Host tests only: a payload uses
 * the fixed /data path. Call before probe_open(); the path string must remain
 * valid until probe_open() has run.
 */
void probe_set_path(const char *path);

#endif /* PS5_PROBE_PROBE_H */
