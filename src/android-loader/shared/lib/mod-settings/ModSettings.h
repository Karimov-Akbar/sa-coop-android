#pragma once
// Settings of an AML mod put into its file (configs/<guid>.ini) before AML starts (Loader.c, PlaceJPatch): AML's own reader
// (its include/JINI.h) keeps the rest of the file as it is, and so does this. Plain C, checked by
// E:/GTA COOP Tests/unit/test_mod_settings.c.
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// `now` goes in where the file has no such key, or has the mod's own default `was`: what the player chose stays
typedef struct {
    const char *section, *key, *was, *now;
} ModSetting;

static inline int ModSettingSpace(char c) { return c == ' ' || c == '\t' || c == '\f' || c == '\v'; }

// the text with that setting in it, the old one freed; NULL: out of memory
static inline char* ModSettingPut(char* text, const ModSetting* s, int* changed) {
    const char *after = NULL, *from = NULL, *to = NULL;  // behind the section's line; the key's value
    int in = 0;
    for (const char* p = text; *p;) {
        const char *end = p + strcspn(p, "\r\n"), *next = end + (end[0] == '\r' && end[1] == '\n' ? 2 : *end ? 1 : 0), *c = p;
        while (c < end && ModSettingSpace(*c)) ++c;
        const char* close = c < end && *c == '[' ? (const char*)memchr(c, ']', (size_t)(end - c)) : NULL;
        const char* eq = in && c < end && *c != '[' && *c != ';' && *c != '#' ? (const char*)memchr(c, '=', (size_t)(end - c)) : NULL;
        if (close) {
            in = (size_t)(close - c - 1) == strlen(s->section) && !memcmp(c + 1, s->section, (size_t)(close - c - 1));
            if (in && !after) after = next;
        } else if (eq) {
            const char* k = eq;
            while (k > c && ModSettingSpace(k[-1])) --k;
            if ((size_t)(k - c) == strlen(s->key) && !memcmp(c, s->key, (size_t)(k - c))) {
                for (from = eq + 1; from < end && ModSettingSpace(*from); ++from) {
                }
                for (to = from; to < end && *to != ';' && *to != '#'; ++to) {
                }
                while (to > from && ModSettingSpace(to[-1])) --to;
            }
        }
        p = next;
    }
    size_t n = strlen(text), room = n + strlen(s->section) + strlen(s->key) + strlen(s->now) + 16;
    if (from && ((size_t)(to - from) != strlen(s->was) || memcmp(from, s->was, (size_t)(to - from)))) return text;
    char* out = (char*)malloc(room);
    if (!out) return free(text), (char*)NULL;
    if (from) {
        snprintf(out, room, "%.*s%s%s", (int)(from - text), text, s->now, to);
    } else if (after) {
        snprintf(out, room, "%.*s%s%s = %s\n%s", (int)(after - text), text, strchr("\r\n", after[-1]) ? "" : "\n", s->key, s->now, after);
    } else {
        snprintf(out, room, "%s%s%s[%s]\n%s = %s\n", text, n && !strchr("\r\n", text[n - 1]) ? "\n" : "", n ? "\n" : "", s->section, s->key, s->now);
    }
    free(text);
    *changed = 1;
    return out;
}

// 1: the file has them now. 0: left as it was (it cannot be read or written, or is no text)
static inline int ModSettingsPut(const char* path, const ModSetting* list, size_t count) {
    enum { MOST = 1 << 20 };
    char* text = (char*)calloc(1, MOST + 1);
    if (!text) return 0;
    FILE* f = fopen(path, "rb");
    size_t n = 0;
    if (f) {
        n = fread(text, 1, MOST + 1, f);
        int bad = ferror(f);
        fclose(f);
        if (bad || n > MOST || strlen(text) != n) return free(text), 0;
    } else if (errno != ENOENT) {
        return free(text), 0;
    }
    int changed = 0, ok = 1;
    for (size_t i = 0; text && i < count; ++i) text = ModSettingPut(text, &list[i], &changed);
    if (!text) return 0;
    if (changed) {
        char part[700];
        snprintf(part, sizeof part, "%s.part", path);
        f = fopen(part, "wb");
        n = strlen(text);
        ok = f && fwrite(text, 1, n, f) == n;
        if (f && fclose(f) != 0) ok = 0;
#ifdef _WIN32  // its rename does not replace: for the test
        if (ok) remove(path);
#endif
        ok = ok && rename(part, path) == 0;
        if (!ok) remove(part);
    }
    free(text);
    return ok;
}
