/*
 * hello-log — prove that a payload can leave a machine-readable record.
 *
 * elfldr does not relay payload stdout, and sceKernelSendNotificationRequest
 * only draws on the screen, which the operator sees and the developer cannot.
 * So results go to a flat file at a shallow path that the FTP server can fetch
 * by exact name.
 */
#include <stdio.h>
#include <unistd.h>

#define LOG "/data/probe-hello.log"

int main(void)
{
    FILE *f = fopen(LOG, "w");
    if (f == NULL) {
        return 1;
    }
    fprintf(f, "probe=hello-log version=0.1.0\n");
    fprintf(f, "channel=flat-file path=%s\n", LOG);
    fprintf(f, "note=written by the payload process, read back over FTP\n");
    fprintf(f, "RESULT: PASS\n");
    fflush(f);
    fclose(f);
    sync();
    return 0;
}
