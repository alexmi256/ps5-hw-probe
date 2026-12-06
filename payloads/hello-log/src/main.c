/*
 * hello-log — prove that a payload can leave a machine-readable record.
 *
 * elfldr does not relay payload stdout, and sceKernelSendNotificationRequest
 * only draws on the screen, which the operator sees and the developer cannot.
 * So results go to a flat file at a shallow path that the FTP server can fetch
 * by exact name. The file is written by common/probe.c, which every other
 * payload reuses: a hang mid-test still leaves the records written so far, and
 * the verdict line is fsync'd before the process returns.
 */
#include <stddef.h>

#include "../../../common/probe.h"

int main(void)
{
    if (probe_open("hello-log", "0.1.0") != 0) {
        return 1;
    }
    probe_record("channel=flat-file path=/data/probe-hello.log");
    probe_record("note=written by the payload process, read back over FTP");
    return probe_result(0, NULL);
}
