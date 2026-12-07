/*
 * mem-probe - report the allocator pools before running a big soak (issue #58).
 *
 * This payload owns no test region and runs no pattern. It asks the kernel what
 * it has, tries one 256 MiB flexible mapping, releases it immediately, and
 * records each answer with its return code. It is the run that goes first on
 * hardware, because the configured and available flexible sizes tell the
 * operator which chunk_mib a following ram-soak can actually obtain.
 *
 * The direct-memory and flexible-memory symbols are exported by the SDK stubs
 * (nm -D target/lib/libkernel.so). The stubs carry no prototypes, so the arity
 * used here is the public PS4/PS5 libkernel ABI for the same names,
 * cross-checked against shadPS4's memory.h and AnyPS5's flexible-memory tests:
 *
 *   size_t sceKernelGetDirectMemorySize(void);
 *   int sceKernelConfiguredFlexibleMemorySize(size_t *size);
 *   int sceKernelAvailableFlexibleMemorySize(size_t *size);
 *   int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
 *   int sceKernelReleaseFlexibleMemory(void *addr, size_t len);
 *
 * sceKernelMapNamedFlexibleMemory, sceKernelAllocateDirectMemory2 and
 * sceKernelAllocateDirectMemoryForApp are also exported but are not called
 * here; their exact signatures remain unresolved rather than guessed.
 *
 * Output is one value per line, then the verdict, always:
 *
 *   probe=mem-probe version=0.1.0
 *   direct_memory_size bytes=0x... mib=...
 *   configured_flexible_memory rc=0x... bytes=0x... mib=...
 *   available_flexible_memory rc=0x... bytes=0x... mib=...
 *   map_flexible_256mib rc=0x... address=0x... obtained_mib=...
 *   release_flexible_256mib rc=0x... | release_flexible_256mib=skipped
 *   available_flexible_after rc=0x... bytes=0x... mib=...
 *   RESULT: PASS | RESULT: FAIL <n> errors
 *
 * A refused 256 MiB map is data, not a failure: the code is recorded and the
 * probe still passes if the queries themselves worked. A release that fails is
 * a failure, because the budget was not returned. Returns from main, no exit().
 */
#define _POSIX_C_SOURCE 200809L

#include <stddef.h>
#include <stdint.h>

#include "../../../common/probe.h"

#define VERSION "0.1.0"
#define MIB ((size_t)1024u * 1024u)
#define PROBE_MIB ((size_t)256u)

/* CPU read/write + GPU read/write, matching the other memory payloads. */
#define FLEXIBLE_PROT 0x33

size_t sceKernelGetDirectMemorySize(void);
int sceKernelConfiguredFlexibleMemorySize(size_t *size);
int sceKernelAvailableFlexibleMemorySize(size_t *size);
int sceKernelMapFlexibleMemory(void **addr, size_t len, int prot, int flags);
int sceKernelReleaseFlexibleMemory(void *addr, size_t len);

static unsigned long long mib_of(size_t bytes)
{
    return (unsigned long long)(bytes / MIB);
}

int main(void)
{
    size_t direct_size;
    size_t configured = 0;
    size_t available = 0;
    size_t available_after = 0;
    void *mapped = NULL;
    int configured_rc;
    int available_rc;
    int map_rc;
    int release_rc = 0;
    int available_after_rc;
    int failed = 0;

    if (probe_open("mem-probe", VERSION) != 0) {
        return 1;
    }

    direct_size = sceKernelGetDirectMemorySize();
    probe_record("direct_memory_size bytes=0x%llx mib=%llu",
                 (unsigned long long)direct_size, mib_of(direct_size));

    configured_rc = sceKernelConfiguredFlexibleMemorySize(&configured);
    probe_record("configured_flexible_memory rc=0x%08x bytes=0x%llx mib=%llu",
                 (unsigned)configured_rc, (unsigned long long)configured,
                 mib_of(configured));
    if (configured_rc != 0) {
        failed++;
    }

    available_rc = sceKernelAvailableFlexibleMemorySize(&available);
    probe_record("available_flexible_memory rc=0x%08x bytes=0x%llx mib=%llu",
                 (unsigned)available_rc, (unsigned long long)available,
                 mib_of(available));
    if (available_rc != 0) {
        failed++;
    }

    map_rc = sceKernelMapFlexibleMemory(&mapped, PROBE_MIB * MIB,
                                        FLEXIBLE_PROT, 0);
    probe_record("map_flexible_256mib rc=0x%08x address=0x%llx obtained_mib=%llu",
                 (unsigned)map_rc, (unsigned long long)(uintptr_t)mapped,
                 (unsigned long long)(map_rc == 0 && mapped != NULL
                                          ? mib_of(PROBE_MIB * MIB)
                                          : 0u));
    if (map_rc == 0 && mapped == NULL) {
        failed++; /* success without a mapping is not a usable result */
    }

    if (map_rc == 0 && mapped != NULL) {
        release_rc = sceKernelReleaseFlexibleMemory(mapped, PROBE_MIB * MIB);
        probe_record("release_flexible_256mib rc=0x%08x",
                     (unsigned)release_rc);
        if (release_rc != 0) {
            failed++;
        }
    } else {
        probe_record("release_flexible_256mib=skipped");
    }

    available_after_rc = sceKernelAvailableFlexibleMemorySize(&available_after);
    probe_record("available_flexible_after rc=0x%08x bytes=0x%llx mib=%llu",
                 (unsigned)available_after_rc,
                 (unsigned long long)available_after,
                 mib_of(available_after));
    if (available_after_rc != 0) {
        failed++;
    }

    return probe_result(failed, NULL);
}
