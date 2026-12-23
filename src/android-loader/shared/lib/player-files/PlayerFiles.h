#pragma once
// The game's files the player has in place of the APK's: which of them answers a name the game asks (Loader.c). They lie
// in Android/data/<package>/files (audio, texdb, models...: the folder the authors of such mods name) and, the mods the
// launcher added, in files/graphics/<name>. Plain C and POSIX, checked by E:/GTA COOP Tests/unit/test_player_files.c.
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    char *key, *path;  // the name as the game asks it (lower case, '/'), the file as it lies in the folder
} PlayerFile;

typedef struct {
    PlayerFile* list;  // sorted by key, read only once the scan is over: the game opens files from several threads
    size_t count, room;
    char root[400];
    int scripts;     // files of data/script, not taken
    int unreadable;  // the app may not read them, or they are empty, or of 2 GB and more: the game counts in 32 bits
    int fell;        // the last start did not get through with them: they are left alone
    unsigned long long sum;  // of the names, sizes and times, in whatever order the folder gives them
} PlayerFiles;

enum { FILE_GAMES, FILE_PLAYERS, FILE_NONE };  // FILE_NONE: the game is told there is no such file

// `name` as the game may ask it: without case and with '/'. 0: not a name of ours (a whole path, "..", too long)
static inline int PlayerFileKey(const char* name, char* key, size_t size) {
    size_t n = 0;
    if (!name || *name == '/' || *name == '\\' || strstr(name, "..")) return 0;
    for (; name[n]; ++n) {
        if (n + 1 >= size) return 0;
        key[n] = name[n] == '\\' ? '/' : (char)tolower((unsigned char)name[n]);
    }
    key[n] = 0;
    return n > 0;
}

static inline int PlayerFileOrder(const void* a, const void* b) {
    return strcmp(((const PlayerFile*)a)->key, ((const PlayerFile*)b)->key);
}

// the file in the player's folder for that key, NULL when there is none
static inline const char* PlayerFileFind(const PlayerFiles* f, const char* key) {
    PlayerFile want = {(char*)key, NULL};
    const PlayerFile* hit = f->count ? (const PlayerFile*)bsearch(&want, f->list, f->count, sizeof want, PlayerFileOrder) : NULL;
    return hit ? hit->path : NULL;
}

static inline void PlayerFilesFolder(PlayerFiles* f, const char* rel, int depth) {
    char path[700], key[256];
    snprintf(path, sizeof path, "%s%s", f->root, rel);
    DIR* dir = opendir(path);
    if (!dir) return;
    struct dirent* e;
    while ((e = readdir(dir))) {
        if (e->d_name[0] == '.') continue;
        // the folders of the game's data alone: the same place holds the saves, the settings and our own files
        static const char* const kFolders[] = {"anim", "audio", "data", "models", "texdb", "text", "textures"};
        size_t k = 0, folders = sizeof kFolders / sizeof kFolders[0];
        while (!depth && k < folders && strcasecmp(e->d_name, kFolders[k]) != 0) ++k;
        char sub[256];
        struct stat st;
        if (k == folders || snprintf(sub, sizeof sub, "%s%s", rel, e->d_name) >= (int)sizeof sub ||
            snprintf(path, sizeof path, "%s%s", f->root, sub) >= (int)sizeof path || stat(path, &st) != 0 ||
            !PlayerFileKey(sub, key, sizeof key))
            continue;
        if (S_ISDIR(st.st_mode)) {
            size_t n = strlen(sub);
            if (depth < 6 && n + 2 < sizeof sub) {
                strcpy(sub + n, "/");
                PlayerFilesFolder(f, sub, depth + 1);
            }
            continue;
        }
        if (!depth || !S_ISREG(st.st_mode)) continue;
        if (strncmp(key, "data/script/", 12) == 0) {  // the mod stands on the addresses of this build's script
            ++f->scripts;
            continue;
        }
        if (st.st_size <= 0 || (long long)st.st_size > 0x7FFFFFFF || access(path, R_OK) != 0) {
            ++f->unreadable;
            continue;
        }
        if (f->count == f->room) {
            size_t room = f->room ? f->room * 2 : 64;
            PlayerFile* more = (PlayerFile*)realloc(f->list, room * sizeof *more);
            if (!more) break;
            f->list = more, f->room = room;
        }
        PlayerFile one = {strdup(key), strdup(path)};
        if (!one.key || !one.path) break;
        f->list[f->count++] = one;
        unsigned long long h = 14695981039346656037ull;  // FNV-1a
        for (const char* c = key; *c; ++c) h = (h ^ (unsigned char)*c) * 1099511628211ull;
        h = (h ^ (unsigned long long)st.st_size) * 1099511628211ull;
        f->sum += (h ^ (unsigned long long)st.st_mtime) * 1099511628211ull;
    }
    closedir(dir);
}

static inline int PlayerNameOrder(const void* a, const void* b) { return strcmp(*(char* const*)a, *(char* const*)b); }

static inline void PlayerFilesScan(PlayerFiles* f, const char* root);

// How a mod's first start went, in its ".on": empty, the game has not been started with it yet; MOD_STARTS, it has been;
// MOD_MENU, it was in its menu for a minute or was left from there: most of data is read with the world only; MOD_RAN, and
// got to its world (Loader.c). MOD_STARTS still there at the next start: the game fell, or the player closed it too soon.
// The launcher tells the two apart, and what came after MOD_MENU, and turns the mod off or lets it try again
// (GraphicsMods.java); till then one of MOD_STARTS is left out.
enum { MOD_NEW = 0, MOD_STARTS = 's', MOD_MENU = 'm', MOD_RAN = 'r' };

// `root`: the mod's folder with '/' at its end
static inline int PlayerModStart(const char* root) {
    char path[700];
    snprintf(path, sizeof path, "%s.on", root);
    FILE* f = fopen(path, "rb");
    int c = f ? fgetc(f) : EOF;
    if (f) fclose(f);
    return c == EOF ? MOD_NEW : c;
}

static inline void PlayerModTell(const char* root, int start) {
    char path[700];
    snprintf(path, sizeof path, "%s.on", root);
    FILE* f = fopen(path, "r+b");  // not "w": a mod turned off while the game runs stays off
    if (!f) return;
    fputc(start, f);
    fclose(f);
}

// The same of the folder itself, `mark` in place of a mod's folder. The player puts files there at any time, so its ".on"
// holds the sum of those it was made for: another set of them is a new mod.
static inline int PlayerFolderStart(const char* mark, unsigned long long sum) {
    char path[700];
    unsigned long long of = 0;
    snprintf(path, sizeof path, "%s.on", mark);
    FILE* f = fopen(path, "rb");
    int c = f ? fgetc(f) : EOF;
    int same = c != EOF && fscanf(f, "%llx", &of) == 1 && of == sum;
    if (f) fclose(f);
    return same ? c : MOD_NEW;
}

static inline void PlayerFolderTry(const char* mark, unsigned long long sum) {
    char path[700];
    snprintf(path, sizeof path, "%s.on", mark);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "%c%llx", MOD_STARTS, sum);
    fclose(f);
}

// The launcher's mods of `files` (with '/' at its end), each into a list of its own, `room` at most; how many. One is on
// while its folder holds a file ".on". By name, as the launcher shows them (GraphicsMods.java): the first gives a file
// that two of them have.
static inline int PlayerModsScan(PlayerFiles* lists, int room, const char* files) {
    char path[700], *names[64];
    int n = 0;
    snprintf(path, sizeof path, "%sgraphics", files);
    DIR* dir = opendir(path);
    if (!dir) return 0;
    struct dirent* e;
    while (n < 64 && (e = readdir(dir))) {
        struct stat st;
        if (e->d_name[0] == '.') continue;  // one being copied or thrown away
        snprintf(path, sizeof path, "%sgraphics/%s/.on", files, e->d_name);
        if (stat(path, &st) == 0 && (names[n] = strdup(e->d_name))) ++n;
    }
    closedir(dir);
    if (n) qsort(names, (size_t)n, sizeof *names, PlayerNameOrder);
    for (int i = 0; i < n; ++i) {
        if (i < room) {
            snprintf(path, sizeof path, "%sgraphics/%s/", files, names[i]);
            PlayerFilesScan(&lists[i], path);
            if (PlayerModStart(path) == MOD_STARTS) lists[i].fell = 1, lists[i].count = 0;
        }
        free(names[i]);
    }
    return n < room ? n : room;
}

// `root`: the folder with '/' at its end
static inline void PlayerFilesScan(PlayerFiles* f, const char* root) {
    memset(f, 0, sizeof *f);
    if (snprintf(f->root, sizeof f->root, "%s", root) >= (int)sizeof f->root) return;
    PlayerFilesFolder(f, "", 0);
    if (f->count) qsort(f->list, f->count, sizeof *f->list, PlayerFileOrder);
}

// The textures' format the game loads that set in (TextureDatabaseRuntime::Load and its callers): the player's own and
// the menu's always pvr, the others by what the video chip can do (`caps`, the game's RQCaps)
static inline const char* PlayerTexFormat(const char* set, const unsigned char* caps) {
    if (!strcmp(set, "player") || !strcmp(set, "playerhi") || !strcmp(set, "menu")) return "pvr";
    if (caps && (caps[5] & 1)) return "pvr";
    return caps && ((caps[3] & 1) || caps[4]) ? "dxt" : "etc";
}

// The file of a set of textures in this phone's format. Pictures that are not compressed suit every chip: a mod of them
// comes with the word "rename" in the format's place, for the player to change (PC Assets), and is taken as it is.
static inline const char* PlayerTexFile(const PlayerFiles* f, const char* set, const char* format, const char* ext) {
    char key[256];
    const char* path = NULL;
    for (int i = 0; i < 2 && !path; ++i) {
        snprintf(key, sizeof key, "texdb/%s/%s.%s.%s", set, set, i ? "rename" : format, ext);
        path = PlayerFileFind(f, key);
    }
    return path;
}

// Whose file of one list answers `name`; *path the player's one.
//  * X.osw.idx goes with its archive: the player's X.osw without one has none, and the game makes it of the archive
//    itself (ZIPFile::Initialize); the APK's lists the places of the APK's archive.
//  * A set of textures with its list (texdb/X/X.txt) comes whole from one place: the list numbers the textures in the
//    others. The player's is taken when it has what this phone loads, or the game would have no textures at all.
static inline int PlayerFileAnswer(const PlayerFiles* f, const char* name, const unsigned char* caps, const char** path) {
    char key[256], file[256];
    *path = NULL;
    if (!f->count || !PlayerFileKey(name, key, sizeof key)) return FILE_GAMES;
    *path = PlayerFileFind(f, key);
    size_t n = strlen(key);
    if (n > 8 && strcmp(key + n - 8, ".osw.idx") == 0) {
        key[n - 4] = 0;
        if (PlayerFileFind(f, key)) return *path ? FILE_PLAYERS : FILE_NONE;
        return *path = NULL, FILE_GAMES;
    }
    char* slash = strncmp(key, "texdb/", 6) == 0 ? strchr(key + 6, '/') : NULL;
    if (slash && slash - key < 70) {
        *slash = 0;
        const char *set = key + 6, *format = PlayerTexFormat(set, caps);
        snprintf(file, sizeof file, "texdb/%s/%s.txt", set, set);
        if (PlayerFileFind(f, file)) {
            if (!PlayerTexFile(f, set, format, "dat") || !PlayerTexFile(f, set, format, "tmb")) return *path = NULL, FILE_GAMES;
            int head = snprintf(file, sizeof file, "%s.%s.", set, format);
            if (!*path && strncmp(slash + 1, file, (size_t)head) == 0) *path = PlayerTexFile(f, set, format, slash + 1 + head);
            return *path ? FILE_PLAYERS : FILE_NONE;
        }
    }
    return *path ? FILE_PLAYERS : FILE_GAMES;
}

// ... of `n` lists, the first that has an answer of its own
static inline int PlayerFilesAnswer(const PlayerFiles* lists, int n, const char* name, const unsigned char* caps, const char** path) {
    *path = NULL;
    for (int i = 0; i < n; ++i) {
        int whose = PlayerFileAnswer(&lists[i], name, caps, path);
        if (whose != FILE_GAMES) return whose;
    }
    return FILE_GAMES;
}
