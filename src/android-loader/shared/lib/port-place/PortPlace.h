#pragma once
// Putting another author's AML mod into mods/, for the loader (Loader.c, PlacePorts) and for the mod itself: a libcoop.so of
// the launcher's update brings JPatch to an APK that has none (src/android, features/aml-compat/JPatch.cpp). Plain C, C++ too.
// Whoever includes it has g_package (char[], the game's package) and Log(fmt, ...) before it.
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include "shared/lib/mod-settings/ModSettings.h"
#include "shared/lib/port-files/PortFiles.h"

static int CopyFile(const char* from, const char* to) {
    int in = open(from, O_RDONLY | O_CLOEXEC);
    if (in < 0) return 0;
    char tmp[600];
    snprintf(tmp, sizeof tmp, "%s.part", to);
    int out = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0660);
    int ok = out >= 0;
    char buf[65536];
    ssize_t n = 0;
    while (ok && (n = read(in, buf, sizeof buf)) > 0) ok = write(out, buf, (size_t)n) == n;
    if (n < 0) ok = 0;
    close(in);
    if (out >= 0 && close(out) != 0) ok = 0;
    if (ok) ok = rename(tmp, to) == 0;
    if (!ok) unlink(tmp);
    return ok;
}

// Which file a copy in mods/ came from: its size, its time and when it was made here. The time alone says nothing of an
// APK's library (every entry the patcher writes has one date, and the system gives it to the file): a build of the same
// size as the last one was taken for it, and the old mod stayed (12.12)
static void MarkOf(char mark[64], const struct stat* st) {
    snprintf(mark, 64, "%lld %lld %lld", (long long)st->st_size, (long long)st->st_mtime, (long long)st->st_ctime);
}

// a switch of SA:COOP's coop.ini (`section` with its brackets): on unless the section says 0
static int SwitchedOn(const char* section, const char* key) {
    char path[600], line[256];
    snprintf(path, sizeof path, "/storage/emulated/%u/Android/data/%s/files/coop/coop.ini", (unsigned)getuid() / 100000u,
             g_package);
    FILE* f = fopen(path, "r");
    if (!f) return 1;
    int inSection = 0, wanted = 1;
    while (fgets(line, sizeof line, f)) {
        char* p = line;
        while (*p == ' ' || *p == '	') ++p;
        if (*p == '[') {
            inSection = strncmp(p, section, strlen(section)) == 0;
        } else if (inSection && strncmp(p, key, strlen(key)) == 0) {
            char* eq = strchr(p, '=');
            if (eq) {
                ++eq;
                while (*eq == ' ' || *eq == '	') ++eq;
                wanted = *eq != '0';
            }
        }
    }
    fclose(f);
    return wanted;
}

typedef struct {
    const char *file, *word, *guid, *section;
} Port;

static const Port kJPatch = {"libJPatch64.so", "jpatch", "net.rusjj.jpatch", "[jpatch]"};
// What of JPatch is off with SA:COOP till the player turns it on: gangs another to each game, more people and cars than the
// players' games share, saving and fires, which SA:COOP has hold of, models let go that the copies of players need, an aim
// by the phone's tilt that nobody asked for, a frame drawn without the wait for the last one (the game's queue to its
// render thread is another one than 2.10's), weapons taken at a death, which SA:COOP gives back, and the cheats' own list.
// Four of SCMFixes go wrong on 64 bits by themselves: they take a command's values for 8 bytes each, the game keeps them by
// 4. MouseFix writes past the table of keys of this build, and one of its hooks, which it shares with MeleeLockOnAnyPed,
// would go with it.
// New ones go to the end: the mark counts those already put in.
static const ModSetting kJPatchTogether[] = {
    {"Gameplay", "MIX_HostileGangs", "1", "0"},
    {"Gameplay", "MorePeds", "1", "0"},
    {"Gameplay", "BuffMaxPedsCount", "1", "0"},
    {"Gameplay", "BuffMaxCarsCount", "1", "0"},
    {"Gameplay", "PedsCatchingInFire", "1", "0"},
    {"Gameplay", "SafeSaving", "1", "0"},
    {"Gameplay", "IS_UnloadUnusedModels", "1", "0"},
    {"Gameplay", "GyroscopeAiming_FirstPerson", "1", "0"},
    {"Gameplay", "GyroscopeAiming_ThirdPerson", "1", "0"},
    {"Gameplay", "OptimizeFrameOverlap", "1", "0"},
    {"Gameplay", "WeaponPenaltyIfDied", "1", "0"},
    {"Gameplay", "FixCheats", "1", "0"},
    {"SCMFixes", "FixGymWorkoutDate", "1", "0"},
    {"SCMFixes", "MichelleDatingFix", "1", "0"},
    {"SCMFixes", "FixHighFPSOpcode034D", "1", "0"},
    {"SCMFixes", "FixHighFPSOpcode034E", "1", "0"},
    {"Gameplay", "MouseFix", "1", "0"},
};

static void WriteMark(const char* path, const char* mark) {
    FILE* f = fopen(path, "w");
    if (!f) return;
    fputs(mark, f);
    fclose(f);
}

// 1: ours is in mods/
static int PlacePort(const char* apkDir, const char* mods, const Port* port) {
    char from[600], to[600], markPath[600], mark[64], was[64] = {0};
    snprintf(from, sizeof from, "%s/%s", apkDir, port->file);
    struct stat st;
    if (stat(from, &st) != 0) return 0;  // an APK without it
    snprintf(to, sizeof to, "%s/%s", mods, port->file);
    snprintf(markPath, sizeof markPath, "%s/.%s-from-apk", mods, port->file);
    MarkOf(mark, &st);
    FILE* f = fopen(markPath, "r");
    if (f) {
        if (!fgets(was, sizeof was, f)) was[0] = 0;
        fclose(f);
    }
    long long wasSize = -1;
    if (sscanf(was, "%lld", &wasSize) != 1) wasSize = -1;
    struct stat there;
    int placed = stat(to, &there) == 0, ours = placed && wasSize == (long long)there.st_size;
    // 22.12: a tester had put in the very file the APK carries. As the player's own copy it kept a message at every start,
    // the switch did nothing and SA:COOP's settings did not go in
    if (port->section && placed && !ours && there.st_size == st.st_size && PortSameBytes(from, to)) {
        ours = 1;
        snprintf(was, sizeof was, "%s", mark);
        WriteMark(markPath, mark);
        Log("%s in %s is the APK's own file", port->file, mods);
    }
    if (was[0] && !ours) unlink(markPath);  // the player took ours out, or put his own in its place
    int theirs = 0;
    DIR* dir = opendir(mods);
    if (dir) {
        struct dirent* e;
        while ((e = readdir(dir))) {
            const char* name = e->d_name;
            size_t len = strlen(name);
            if (len < 4 || strcmp(name + len - 3, ".so") != 0 || !PortNameHas(name, port->word)) continue;
            if (ours && strcmp(name, port->file) == 0) continue;
            char path[600], bak[620];
            snprintf(path, sizeof path, "%s/%s", mods, name);
            if (!PortIsElf64(path) || !PortFileCarries(path, port->guid)) continue;
            if (port->section) {
                theirs = 1;
                Log("%s: the player's own copy is taken, not the APK's", name);
                continue;
            }
            snprintf(bak, sizeof bak, "%s/%.*s.2.10.bak", mods, (int)(len - 3), name);
            // 19.12: a player's two stayed as they were and the game fell with them, with no word here why
            if (rename(path, bak) == 0 || (CopyFile(path, bak) && unlink(path) == 0)) {
                theirs = 1;
                Log("%s: the player's copy made for 2.10 is now %.*s.2.10.bak", name, (int)(len - 3), name);
            } else {
                Log("%s: the player's copy made for 2.10 could not be moved away: %s", name, strerror(errno));
            }
        }
        closedir(dir);
    }
    int wanted = port->section ? !theirs && SwitchedOn(port->section, "enabled") : 0;
    if (port->section && !wanted) {
        if (ours) unlink(to), unlink(markPath);
        if (!theirs) Log("%s turned off", port->file);
        return 0;
    }
    int latest = ours && strcmp(was, mark) == 0;
    if (port->section ? latest : !theirs && (!ours || latest)) return ours;  // nothing of theirs, or ours is this APK's
    if (!CopyFile(from, to)) {
        Log("could not put %s from the APK into %s", port->file, mods);
        return ours;
    }
    WriteMark(markPath, mark);
    Log("%s from the APK put into %s", port->file, mods);
    return 1;
}

static void PlaceJPatch(const char* apkDir, const char* mods) {
    enum { COUNT = sizeof kJPatchTogether / sizeof kJPatchTogether[0] };
    if (!PlacePort(apkDir, mods, &kJPatch)) return;
    char path[600], mark[600];
    int put = 0;
    snprintf(mark, sizeof mark, "%s/.%s-settings", mods, kJPatch.file);
    FILE* f = fopen(mark, "r");
    if (f) {
        if (fscanf(f, "%d", &put) != 1 || put < 0) put = 0;
        fclose(f);
    }
    if (put >= COUNT) return;
    snprintf(path, sizeof path, "/storage/emulated/%u/Android/data/%s/configs", (unsigned)getuid() / 100000u, g_package);
    mkdir(path, 0770);
    snprintf(path + strlen(path), sizeof path - strlen(path), "/%s.ini", kJPatch.guid);  // Config of AML's SDK: the mod's GUID
    if (!ModSettingsPut(path, kJPatchTogether + put, (size_t)(COUNT - put))) {
        Log("could not put SA:COOP's settings of JPatch into %s: %s", path, strerror(errno));
        return;
    }
    if ((f = fopen(mark, "w"))) {
        fprintf(f, "%d", COUNT);
        fclose(f);
    }
    Log("SA:COOP's settings of JPatch put into %s", path);
}
