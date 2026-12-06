#ifndef PS5_PROBE_PROBE_H
#define PS5_PROBE_PROBE_H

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
 * Open the probe's log file. The file is created (or truncated) at
 * "/data/probe-<name>.log" unless probe_set_path() overrode the path, and the
 * header line "probe=<name> version=<version>" is written and flushed.
 * Returns 0 on success, -1 if the file could not be opened or written.
 */
int probe_open(const char *name, const char *version);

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
