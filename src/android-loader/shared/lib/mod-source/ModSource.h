#pragma once
// Which libcoop.so the loader gives to AML: the APK's own, or the one the launcher downloaded since
// (src/android-launcher, ModUpdate: <folder>/libcoop.so and <folder>/mod.txt, "<version> <protocol> <bytes> <sha256> ...",
// checked there by its signature and hash). Plain C and POSIX, checked by E:/GTA COOP Tests/unit/test_mod_source.c.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

// "0.3.10" against "0.3.9": -1, 0, 1 as the launcher's Releases.compare; a missing part is a zero
static inline int ModVersionCompare(const char* a, const char* b) {
    while (*a || *b) {
        char *ea, *eb;
        long x = strtol(a, &ea, 10), y = strtol(b, &eb, 10);
        if (x != y) return x < y ? -1 : 1;
        while (*ea && *ea != '.') ++ea;
        while (*eb && *eb != '.') ++eb;
        a = *ea ? ea + 1 : ea;
        b = *eb ? eb + 1 : eb;
    }
    return 0;
}

// the downloaded mod's path into `out` and its version into `version` when it is whole and not older than the APK's
// (`own`); 0 otherwise: the APK's is taken. Of the same version it is another build of it (a release over a test build):
// the launcher drops it when an APK came after it.
static inline int ModFromUpdate(const char* folder, const char* own, char* out, size_t outSize, char version[32]) {
    char note[600];
    snprintf(note, sizeof note, "%s/mod.txt", folder);
    FILE* f = fopen(note, "r");
    if (!f) return 0;
    unsigned protocol = 0;
    long long size = 0;
    int got = fscanf(f, "%31s %u %lld", version, &protocol, &size);
    fclose(f);
    if (got != 3 || size <= 0 || version[0] < '0' || version[0] > '9' || ModVersionCompare(version, own) < 0) return 0;
    if (snprintf(out, outSize, "%s/libcoop.so", folder) >= (int)outSize) return 0;
    struct stat st;
    return stat(out, &st) == 0 && (long long)st.st_size == size;
}
