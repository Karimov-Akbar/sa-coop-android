// The commands about files. A script names them as on the PC, from the game's folder: here that is the game's own folder of
// the phone, Android/data/<package>, and nothing outside of it. What the mod keeps there and the saves are not a script's.
#include <dirent.h>
#include <fnmatch.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>

#include "common/lib/ini/Ini.h"
#include "common/lib/util/Util.h"
#include "features/cleo/CleoThread.h"

namespace coop::cleo {

namespace {

constexpr size_t kMaxOpen = 64;
constexpr int32_t kMaxRead = 1 << 20;

bool Ends(const std::string& s, const char* with) {
    size_t n = strlen(with);
    return s.size() >= n && s.compare(s.size() - n, n, with) == 0;
}
bool Exists(const std::string& path) {
    struct stat s;
    return !stat(path.c_str(), &s);
}

// The way without its "." and doubled slashes, its first letter no slash; false for one that goes up
bool Clean(const std::string& path, std::string& out) {
    for (const std::string& part : Split(path, '/')) {
        if (part.empty() || part == ".") continue;
        if (part == "..") return false;
        out += (out.empty() ? "" : "/") + part;
    }
    return true;
}

// Android's storage takes no notice of a letter's case
bool Allowed(const std::string& fromRoot, bool write) {
    std::string p = ToLower(fromRoot) + "/";
    if (p.compare(0, 11, "files/coop/") == 0) return false;
    if (!write) return true;
    p.pop_back();
    for (const char* ending : {".b", ".so", ".apk", ".dex", ".jar"})
        if (Ends(p, ending)) return false;
    return true;
}

// "" for what is no script's. What is read is looked for in the game's data, beside them and in the scripts' folder; what
// is written goes where such a file is already, or a new one into the data (one of the scripts' folder into that).
std::string Real(const Thread& t, std::string path, bool write) {
    const std::string& cleo = Folder();
    const std::string root = cleo.substr(0, cleo.size() - 5);  // without its cleo/
    std::replace(path.begin(), path.end(), '\\', '/');
    if (!t.folder.empty() && path.find(':') == std::string::npos && path[0] != '/' && path.compare(0, 2, "./")) path = t.folder + "/" + path;
    std::string base;
    auto starts = [&](const char* with, const std::string& where) {
        size_t n = strlen(with);
        if (strncasecmp(path.c_str(), with, n) != 0) return false;
        path.erase(0, n);
        base = where;
        return true;
    };
    if (size_t at = path.find("/Android/data/"); at != std::string::npos) {  // a whole one, of the game under another name too
        at = path.find('/', at + 14);
        path = at == std::string::npos ? "" : path.substr(at + 1);
        base = "/";
    } else if (!starts("root:", "") && !starts("userfiles:", "files/") && !starts("cleo:", "cleo/") && !starts("modules:", "cleo/cleo_modules/") &&
               !starts("./", "cleo/") && path[0] == '/') {
        return {};
    }
    std::string name;
    if (!Clean(path, name)) return {};
    size_t last = name.find_last_of('/') + 1;  // a mask for a search names no file: its folder is looked for
    const std::string there = name.find_first_of("*?", last) == std::string::npos ? name : name.substr(0, last);
    std::vector<std::string> places = base == "/" ? std::vector<std::string>{""} : !base.empty() ? std::vector<std::string>{base} : std::vector<std::string>{"files/", "", "cleo/"};
    for (const std::string& place : places)
        if (Allowed(place + name, write) && Exists(root + place + there)) return root + place + name;
    std::string fresh = base.empty() && !strncasecmp(name.c_str(), "cleo/", 5) ? name : places[0] + name;
    if (!Allowed(fresh, write)) return {};
    if (write)
        for (size_t at = fresh.find('/'); at != std::string::npos; at = fresh.find('/', at + 1)) mkdir((root + fresh.substr(0, at)).c_str(), 0777);
    return root + fresh;
}

// ---- what is open, by the number the scripts have for it
struct Open {
    FILE* file = nullptr;
    DIR* folder = nullptr;
    std::string path, mask;
};
std::vector<Open> g_open;

int Keep(Open o) {
    if (!o.file && !o.folder) return 0;
    for (size_t i = 0; i < g_open.size(); ++i)
        if (!g_open[i].file && !g_open[i].folder) {
            g_open[i] = std::move(o);
            return (int)i + 1;
        }
    g_open.push_back(std::move(o));
    return (int)g_open.size();
}
Open* Of(int32_t n) { return n >= 1 && n <= (int32_t)g_open.size() ? &g_open[(size_t)n - 1] : nullptr; }
FILE* File(int32_t n) {
    Open* o = Of(n);
    return o ? o->file : nullptr;
}
void Close(int32_t n) {
    Open* o = Of(n);
    if (!o) return;
    if (o->file) fclose(o->file);
    if (o->folder) closedir(o->folder);
    *o = {};
}
bool Full() {
    return (size_t)std::count_if(g_open.begin(), g_open.end(), [](const Open& o) { return o.file || o.folder; }) >= kMaxOpen;
}

std::string NextName(Open& o) {
    while (dirent* e = o.folder ? readdir(o.folder) : nullptr) {
        struct stat s;
        if (stat((o.path + "/" + e->d_name).c_str(), &s) || S_ISDIR(s.st_mode)) continue;
        if (o.mask.empty() || !fnmatch(o.mask.c_str(), ToLower(e->d_name).c_str(), 0)) return e->d_name;
    }
    return {};
}

void OpenOne(Thread& t, uint16_t) {
    std::string name = InText(t), given;
    if (TextNext(t)) {
        given = InText(t);
    } else {  // CLEO 3 has the mode's letters in a number
        int32_t v = In(t);
        given = (uint32_t)v >= memory::kLibrary ? memory::Text((uint32_t)v) : std::string((const char*)&v, strnlen((const char*)&v, 4));
    }
    std::string mode = given.empty() || !strchr("wa", given[0]) ? "r" : given.substr(0, 1);
    if (given.find('+') != std::string::npos) mode += "+";
    std::string path = Real(t, name, mode != "r");
    Open o;
    if (!path.empty() && !t.ended && !Full()) o.file = fopen(path.c_str(), (mode + "b").c_str());
    int n = Keep(o);
    OutIf(t, n, n);
}

// Bytes of a file into a variable and the ones after it, as many as the script asks for
void ReadInto(Thread& t, uint16_t) {
    FILE* f = File(In(t));
    int32_t size = In(t);
    int32_t* to = Var(t);
    if (t.ended) return;
    size_t room = memory::RoomAt(to);
    std::vector<uint8_t> bytes((size_t)std::clamp(size, 0, kMaxRead));
    size_t n = f && !bytes.empty() ? fread(bytes.data(), 1, bytes.size(), f) : 0;
    *to = 0;
    memcpy(to, bytes.data(), std::min(n, room));
}

void WriteFrom(Thread& t, uint16_t) {
    FILE* f = File(In(t));
    int32_t size = std::clamp(In(t), 0, kMaxRead);
    std::vector<uint8_t> bytes((size_t)size);
    if (TextNext(t)) {
        std::string text = InText(t);
        memcpy(bytes.data(), text.data(), std::min(text.size(), bytes.size()));
    } else if (*t.s.ip == 1 || (*t.s.ip >= 4 && *t.s.ip <= 6)) {
        int32_t v = In(t);
        memcpy(bytes.data(), &v, std::min<size_t>(4, bytes.size()));
    } else if (const int32_t* from = Var(t)) {
        memcpy(bytes.data(), from, std::min(bytes.size(), memory::RoomAt(from)));
    }
    if (f && !t.ended && size) fwrite(bytes.data(), 1, bytes.size(), f);
}

void Block(Thread& t, uint16_t op) {
    FILE* f = File(In(t));
    int32_t size = In(t);
    auto address = (uint32_t)In(t);
    uint8_t* p = size > 0 ? memory::At(address, (size_t)size, op == 0x2301) : nullptr;
    size_t n = !f || !p ? 0 : op == 0x2301 ? fread(p, 1, (size_t)size, f) : fwrite(p, 1, (size_t)size, f);
    if (f) fseek(f, 0, SEEK_CUR);  // between a read and a write
    If(t, f && (size <= 0 || n == (size_t)size));
}

// ---- settings files
void ReadSetting(Thread& t, uint16_t op) {
    std::string file = InText(t), section = InText(t), key = InText(t), v;
    std::string path = Real(t, file, false);
    Ini ini;
    if (!path.empty() && !t.ended && ini.Load(Utf8ToWide(path))) v = ini.Get(section, key);
    if (op == 0x0AF4) {
        OutText(t, v);
        return If(t, !v.empty());
    }
    char* end = nullptr;
    if (op == 0x0AF0) Out(t, (int32_t)strtoll(v.c_str(), &end, v.find('x') != std::string::npos ? 16 : 10));
    else OutF(t, strtof(v.c_str(), &end));
    If(t, end && end != v.c_str());
}

void WriteSetting(Thread& t, uint16_t op) {
    char number[64];
    std::string v;
    if (op == 0x0AF5) {
        v = InText(t);
    } else {
        if (op == 0x0AF1) snprintf(number, sizeof number, "%d", In(t));
        else snprintf(number, sizeof number, "%f", (double)InF(t));
        v = number;
    }
    std::string file = InText(t), section = InText(t), key = InText(t);
    std::string path = Real(t, file, true);
    if (path.empty() || t.ended) return;
    Ini ini;
    ini.Load(Utf8ToWide(path));
    ini.Set(section, key, v);
    ini.Save(Utf8ToWide(path));
}

// ---- values of CLEOMod's that outlive a run, all the scripts' together
Ini g_values;
bool g_valuesRead = false, g_valuesNew = false;
constexpr char kValues[] = "values";

std::wstring ValuesPath() { return Utf8ToWide(Folder() + "values.ini"); }
Ini& Values() {
    if (!g_valuesRead) g_values.Load(ValuesPath());
    g_valuesRead = true;
    return g_values;
}
void SaveValues() {
    if (g_valuesNew) g_values.Save(ValuesPath());
    g_valuesNew = false;
}
void Value(const std::string& key, const std::string& v) {
    if (key.empty() || Values().Get(kValues, key) == v) return;
    g_values.Set(kValues, key, v);
    g_valuesNew = true;
}

// ---- a script's variables kept in a file of its own: each as its number, or as the text it leads to
std::string SavePath(const std::string& name, const char* ending) {
    for (char c : name)
        if (strchr("/\\:*?\"<>|", c) || (uint8_t)c < 32) return {};
    if (name.empty() || name[0] == '.') return {};
    mkdir((Folder() + "saves").c_str(), 0777);
    return Folder() + "saves/" + name.substr(0, 31) + ending;
}

void Variables(Thread& t, uint16_t op) {
    std::string name = InText(t);
    bool all = op <= 0x0AFA;
    std::string path = SavePath(name, all ? ".lvar" : ".var");
    if (op == 0x0AFA || op == 0x0AFD) return If(t, !path.empty() && !unlink(path.c_str()));
    std::vector<int32_t*> places;
    if (all) {
        for (int32_t& v : t.s.locals) places.push_back(&v);
    } else {
        while (!t.ended && Left(t)) places.push_back(Var(t));
        SkipRest(t);
    }
    if (t.ended) return;
    if (op == 0x0AF8 || op == 0x0AFB) {
        std::vector<uint8_t> out;
        for (const int32_t* v : places) {
            bool isText = memory::Allocated((uint32_t)*v);
            std::string text = isText ? memory::Text((uint32_t)*v) : std::string((const char*)v, 4);
            out.push_back(isText);
            out.push_back((uint8_t)text.size());
            out.insert(out.end(), text.begin(), text.end());
        }
        return If(t, !path.empty() && WriteFileBytes(Utf8ToWide(path), out.data(), out.size(), false));
    }
    std::vector<uint8_t> in;
    bool read = !path.empty() && ReadFileBytes(Utf8ToWide(path), in);
    size_t at = 0;
    for (int32_t* v : places) {
        if (at + 2 > in.size() || at + 2 + in[at + 1] > in.size()) {
            read = false;
            break;
        }
        bool isText = in[at];
        std::string text((const char*)&in[at + 2], in[at + 1]);
        at += 2 + text.size();
        if (memory::Allocated((uint32_t)*v)) memory::Free((uint32_t)*v);
        if (isText) {
            uint32_t block = memory::Allocate((int)text.size() + 1);
            memory::PutText(block, text);
            *v = (int32_t)block;
        } else if (text.size() == 4) {
            memcpy(v, text.data(), 4);
        }
    }
    If(t, read);
}

bool CopyFile(const std::string& from, const std::string& to) {
    std::vector<uint8_t> bytes;
    return !from.empty() && !to.empty() && !Exists(to) && ReadFileBytes(Utf8ToWide(from), bytes) && WriteFileBytes(Utf8ToWide(to), bytes.data(), bytes.size(), false);
}

}  // namespace

void ForgetFiles() {
    for (size_t i = 0; i < g_open.size(); ++i) Close((int32_t)i + 1);
    g_open.clear();
    SaveValues();
}

void AddFiles() {
    Add(0x0A99, [](Thread& t, uint16_t) {
        static const char* const own[] = {"root:", "userfiles:", "cleo:"};
        if (TextNext(t)) {
            t.folder = InText(t);
        } else {
            int32_t n = In(t);
            t.folder = (uint32_t)n >= memory::kLibrary ? memory::Text((uint32_t)n) : own[n == 1 || n == 2 ? n : 0];
        }
        std::replace(t.folder.begin(), t.folder.end(), '\\', '/');
        if (t.folder == "." || t.folder == "./") t.folder = "cleo:";
        if (!strcasecmp(t.folder.c_str(), "root:")) t.folder.clear();
    });
    Add(0x0A9A, OpenOne);
    Add(0x0A9B, [](Thread& t, uint16_t) { Close(In(t)); });
    Add(0x0A9C, [](Thread& t, uint16_t) {
        long size = 0;
        if (FILE* f = File(In(t))) {
            long at = ftell(f);
            fseek(f, 0, SEEK_END);
            size = ftell(f);
            fseek(f, at, SEEK_SET);
        }
        Out(t, (int32_t)size);
    });
    Add(0x0A9D, ReadInto);
    Add(0x0A9E, WriteFrom);
    Add(0x0AAB, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), false);
        If(t, !path.empty() && Exists(path));
    });
    Add(0x0AD5, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        int32_t to = In(t), from = In(t);
        If(t, f && from >= 0 && from <= 2 && !fseek(f, to, from == 0 ? SEEK_SET : from == 1 ? SEEK_CUR : SEEK_END));
    });
    Add(0x0AD6, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        If(t, !f || ferror(f) || feof(f));
    });
    Add(0x0AD7, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        uint8_t* to = t.s.ip;
        int room = TextRoom(t);
        SkipOne(t);
        int32_t size = std::clamp(In(t), 0, 256);
        if (room) size = std::min(size, room);
        char line[256];
        bool read = f && size > 1 && !t.ended && fgets(line, size, f);
        if (read) OutTextAt(t, to, line);
        If(t, read);
    });
    Add(0x0AD8, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        std::string text = InText(t);
        If(t, f && !t.ended && fwrite(text.data(), 1, text.size(), f) == text.size() && !fflush(f));
    });
    Add(0x0AD9, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        std::string text = Formatted(t);
        if (f && !t.ended) fwrite(text.data(), 1, text.size(), f), fflush(f);
    });
    Add(0x0ADA, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        std::string format = InText(t);
        int32_t* count = Var(t);
        int asked = Left(t), stored = -1, letters = 0;
        if (f && !t.ended) {
            char ahead[4096] = {};
            long at = ftell(f);
            if (fread(ahead, 1, sizeof ahead - 1, f)) stored = ScanText(t, ahead, format, letters);
            fseek(f, at + letters, SEEK_SET);
            if (int next = fgetc(f); next != EOF) ungetc(next, f);  // the end is known only past the last letter
        }
        SkipRest(t);
        if (t.ended) return;
        *count = stored;
        If(t, stored == asked);
    });

    Add(0x0AE4, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), false);
        struct stat s;
        If(t, !path.empty() && !stat(path.c_str(), &s) && S_ISDIR(s.st_mode));
    });
    Add(0x0AE5, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), true);
        If(t, !path.empty() && (!mkdir(path.c_str(), 0777) || errno == EEXIST));
    });
    Add(0x0AE6, [](Thread& t, uint16_t) {
        std::string name = InText(t), found;
        Open o;
        o.path = Real(t, name, false);
        size_t at = o.path.rfind('/') + 1;
        std::string last = o.path.substr(at);  // the PC's way has a mask at its end
        if (last.find_first_of("*?") != std::string::npos) {
            o.mask = last == "*.*" ? "*" : ToLower(last);
            o.path.erase(at - 1);
        }
        if (!o.path.empty() && !t.ended && !Full()) o.folder = opendir(o.path.c_str());
        found = NextName(o);
        int n = found.empty() ? 0 : Keep(o);
        if (!n && o.folder) closedir(o.folder);
        Out(t, n);
        OutText(t, found);
        If(t, n);
    });
    Add(0x0AE7, [](Thread& t, uint16_t) {
        Open* o = Of(In(t));
        std::string found = o ? NextName(*o) : "";
        OutText(t, found);
        If(t, !found.empty());
    });
    Add(0x0AE8, [](Thread& t, uint16_t) { Close(In(t)); });
    Add(0x0B00, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), true);
        If(t, !path.empty() && !unlink(path.c_str()));
    });
    Add(0x0B01, [](Thread& t, uint16_t) {  // an empty one: what is in a folder a script takes out file by file
        std::string path = Real(t, InText(t), true);
        In(t);
        If(t, !path.empty() && !rmdir(path.c_str()));
    });
    auto move = [](Thread& t, uint16_t) {
        std::string from = Real(t, InText(t), true), to = Real(t, InText(t), true);
        If(t, !from.empty() && !to.empty() && !Exists(to) && !rename(from.c_str(), to.c_str()));
    };
    Add(0x0B02, move);
    Add(0x0B03, move);
    Add(0x0B04, [](Thread& t, uint16_t) {
        std::string from = Real(t, InText(t), false), to = Real(t, InText(t), true);
        If(t, CopyFile(from, to));
    });

    Add(0x2300, [](Thread& t, uint16_t) {
        FILE* f = File(In(t));
        Out(t, f ? (int32_t)ftell(f) : 0);
    });
    Add(0x2301, Block);
    Add(0x2302, Block);
    Add(0x2303, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), false);
        OutText(t, path);
    });
    Add(0x2304, [](Thread& t, uint16_t) {
        int32_t which = In(t);
        bool whole = In(t);
        const Thread* o = which == -1 ? &t : AtAddress((uint32_t)which);
        OutText(t, !o ? "" : whole ? Folder() + o->file : o->file);
        If(t, o);
    });
    Add(0x2305, [](Thread& t, uint16_t) {
        std::string path = Real(t, InText(t), false);
        struct stat s = {};
        bool has = !path.empty() && !stat(path.c_str(), &s);
        struct tm at = {};
        if (has) localtime_r(&s.st_mtime, &at);
        for (int v : {at.tm_year + 1900, at.tm_mon + 1, at.tm_mday, at.tm_hour, at.tm_min, at.tm_sec, 0}) Out(t, has ? v : 0);
        If(t, has);
    });

    for (uint16_t op : {0x0AF0, 0x0AF2, 0x0AF4}) Add(op, ReadSetting);
    for (uint16_t op : {0x0AF1, 0x0AF3, 0x0AF5}) Add(op, WriteSetting);
    for (uint16_t op = 0x0AF8; op <= 0x0AFD; ++op) Add(op, Variables);

    Add(0x3A05, [](Thread&, uint16_t) { SaveValues(); });
    Add(0x3A06, [](Thread& t, uint16_t) { If(t, !Values().Get(kValues, InText(t)).empty()); });
    Add(0x3A07, [](Thread& t, uint16_t) { Value(InText(t), ""); });
    Add(0x3A08, [](Thread& t, uint16_t) {
        std::string key = InText(t);
        Value(key, std::to_string(In(t)));
    });
    Add(0x3A09, [](Thread& t, uint16_t) {
        std::string key = InText(t);
        Value(key, std::to_string(InF(t)));
    });
    Add(0x3A0A, [](Thread& t, uint16_t) {
        std::string key = InText(t);
        Value(key, InText(t));
    });
    Add(0x3A0B, [](Thread& t, uint16_t) {
        std::string v = Values().Get(kValues, InText(t));
        int32_t otherwise = In(t);
        Out(t, v.empty() ? otherwise : (int32_t)strtol(v.c_str(), nullptr, 10));
    });
    Add(0x3A0C, [](Thread& t, uint16_t) {
        std::string v = Values().Get(kValues, InText(t));
        float otherwise = InF(t);
        OutF(t, v.empty() ? otherwise : strtof(v.c_str(), nullptr));
    });
    Add(0x3A0D, [](Thread& t, uint16_t) {
        std::string v = Values().Get(kValues, InText(t)), otherwise = InText(t);
        OutText(t, v.empty() ? otherwise : v);
    });
}

}  // namespace coop::cleo
