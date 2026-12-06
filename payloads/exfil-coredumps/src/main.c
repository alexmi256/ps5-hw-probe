/*
 * exfil-coredumps — copy crash dumps to a path the host can fetch.
 *
 * Why this exists: ftpsrv v0.22 (the build autoloaded on firmware 13.60) has no
 * directory listing and cannot traverse below path depth 3, so the dumps under
 * /devlog/system/sce_coredumps.0/<TITLEID>_<tick>/ are unreachable from the
 * host. A payload can read them, so it copies them somewhere shallow and leaves
 * a manifest naming what it took.
 *
 * Measured on firmware 13.60: by the time this ran, the directory was already
 * empty (the console deletes coredumps quickly). The listing code is kept
 * because it is how that was established: a dirent block can still name
 * deleted entries, so listing and reading disagree after a cleanup.
 *
 * Non-destructive: reads the source tree, writes only under /data/crash/.
 * Exit codes: 0 = copied at least one dump, 2 = found nothing, 1 = could not
 * open the source directory.
 */
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define SRC "/devlog/system/sce_coredumps.0"
#define DST "/data/crash"
#define MANIFEST DST "/manifest.txt"

static int copy_file(const char *from, const char *to)
{
    FILE *in = fopen(from, "rb");
    if (in == NULL) {
        return -1;
    }
    FILE *out = fopen(to, "wb");
    if (out == NULL) {
        fclose(in);
        return -1;
    }
    static char buf[1 << 16];
    size_t n;
    long total = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
        if (fwrite(buf, 1, n, out) != n) {
            fclose(in);
            fclose(out);
            return -1;
        }
        total += (long)n;
    }
    fclose(in);
    fclose(out);
    return (int)(total / 1024);
}

static void list_dir(FILE *man, const char *path)
{
    DIR *d = opendir(path);
    if (d == NULL) {
        fprintf(man, "list %s: opendir failed errno=%d\n", path, errno);
        return;
    }
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') {
            continue;
        }
        if (n++ < 15) {
            fprintf(man, "list %s: %s\n", path, e->d_name);
        }
    }
    fprintf(man, "list %s: %d entries\n", path, n);
    closedir(d);
}

int main(void)
{
    mkdir(DST, 0777);
    FILE *man = fopen(MANIFEST, "w");
    if (man == NULL) {
        return 1;
    }

    list_dir(man, "/devlog");
    list_dir(man, "/devlog/system");
    list_dir(man, SRC);
    fflush(man);

    DIR *root = opendir(SRC);
    if (root == NULL) {
        fprintf(man, "error=opendir %s\n", SRC);
        fclose(man);
        return 1;
    }

    int copied = 0;
    struct dirent *entry;
    while ((entry = readdir(root)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        char dir[512];
        snprintf(dir, sizeof dir, "%s/%s", SRC, entry->d_name);

        DIR *sub = opendir(dir);
        if (sub == NULL) {
            fprintf(man, "opendir-failed %s errno=%d\n", entry->d_name, errno);
            fflush(man);
            continue;
        }
        struct dirent *file;
        int seen = 0;
        while ((file = readdir(sub)) != NULL) {
            if (file->d_name[0] == '.') {
                continue;
            }
            if (seen++ < 12) {
                fprintf(man, "seen %s/%s\n", entry->d_name, file->d_name);
                fflush(man);
            }
            if (strstr(file->d_name, "prosperodmp") == NULL &&
                strstr(file->d_name, "core") == NULL) {
                continue;
            }
            char from[640], to[640];
            snprintf(from, sizeof from, "%s/%s", dir, file->d_name);
            snprintf(to, sizeof to, "%s/%s", DST, file->d_name);

            int kib = copy_file(from, to);
            if (kib < 0) {
                fprintf(man, "failed %s\n", file->d_name);
            } else {
                fprintf(man, "copied %s %dKiB\n", file->d_name, kib);
                copied++;
            }
            fflush(man);
        }
        closedir(sub);
    }
    closedir(root);

    fprintf(man, "total=%d\n", copied);
    fclose(man);
    sync();
    return copied > 0 ? 0 : 2;
}
