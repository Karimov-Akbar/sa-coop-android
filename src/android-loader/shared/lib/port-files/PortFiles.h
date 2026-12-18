#pragma once
// What the loader asks of a file in AML's mods before it puts a ported mod in place of the player's copy (Loader.c,
// PlacePorts): plain C and POSIX, checked by E:/GTA COOP Tests/unit/test_port_files.c.
#include <ctype.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#ifndef O_BINARY  // Windows, for the test
#define O_BINARY 0
#endif
#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

// `word` (lower case) anywhere in `name`, case aside
static inline int PortNameHas(const char* name, const char* word) {
    size_t w = strlen(word);
    for (const char* p = name; *p; ++p) {
        size_t i = 0;
        while (i < w && p[i] && tolower((unsigned char)p[i]) == word[i]) ++i;
        if (i == w) return 1;
    }
    return 0;
}

// a 64-bit ELF file (AML on arm64 loads no other)
static inline int PortIsElf64(const char* path) {
    unsigned char head[5];
    int fd = open(path, O_RDONLY | O_BINARY | O_CLOEXEC);
    if (fd < 0) return 0;
    int ok = read(fd, head, sizeof head) == (int)sizeof head && memcmp(head, "\x7f" "ELF", 4) == 0 && head[4] == 2;
    close(fd);
    return ok;
}

// the file carries `needle` (up to 64 characters), also across the reads' 64 KB boundaries
static inline int PortFileCarries(const char* path, const char* needle) {
    int fd = open(path, O_RDONLY | O_BINARY | O_CLOEXEC);
    if (fd < 0) return 0;
    size_t n = strlen(needle), keep = 0;
    char buf[65536 + 64];
    int found = 0;
    long got;
    while (!found && n && n <= 64 && (got = (long)read(fd, buf + keep, 65536)) > 0) {
        size_t have = keep + (size_t)got;
        for (size_t i = 0; !found && i + n <= have; ++i) found = buf[i] == needle[0] && memcmp(buf + i, needle, n) == 0;
        keep = have < n - 1 ? have : n - 1;
        memmove(buf, buf + have - keep, keep);
    }
    close(fd);
    return found;
}
