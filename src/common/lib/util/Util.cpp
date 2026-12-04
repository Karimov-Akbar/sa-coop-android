#include "common/lib/util/Util.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <ctime>
#include <thread>
#endif

#include <cstdarg>
#include <cstdio>

namespace coop {

#ifdef _WIN32
std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring out(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n);
    return out;
}

std::string WideToUtf8(std::wstring_view s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    std::string out(n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), n, nullptr, nullptr);
    return out;
}

static double QpcPeriodMs() {
    static double period = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return 1000.0 / (double)f.QuadPart;
    }();
    return period;
}

uint64_t NowMs() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * QpcPeriodMs());
}

double NowSeconds() {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart * QpcPeriodMs() / 1000.0;
}

std::wstring ModuleDir(void* module) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetModuleFileNameW((HMODULE)module, buf, (DWORD)(sizeof(buf) / sizeof(buf[0])));
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L".\\" : p.substr(0, slash + 1);
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    if (!GetFileSizeEx(h, &size) || size.QuadPart > 512ll * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize((size_t)size.QuadPart);
    DWORD read = 0;
    bool ok = out.empty() || (ReadFile(h, out.data(), (DWORD)out.size(), &read, nullptr) && read == out.size());
    CloseHandle(h);
    return ok;
}

bool WriteFileBytes(const std::wstring& path, const void* data, size_t size, bool durable) {
    std::wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = size == 0 || (WriteFile(h, data, (DWORD)size, &written, nullptr) && written == size);
    ok = ok && (!durable || FlushFileBuffers(h));  // a power cut left an empty profile
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

bool FileExists(const std::wstring& path) {
    DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

void EnsureDirectory(const std::wstring& path) {
    std::wstring cur;
    for (size_t i = 0; i < path.size(); ++i) {
        wchar_t c = path[i];
        cur += c;
        if ((c == L'\\' || c == L'/') && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    if (!cur.empty()) CreateDirectoryW(cur.c_str(), nullptr);
}
#else
// POSIX (Android): wchar_t holds a whole code point, paths are UTF-8.
std::wstring Utf8ToWide(std::string_view s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        uint8_t c = (uint8_t)s[i];
        int extra = c < 0x80 ? 0 : (c >> 5) == 6 ? 1 : (c >> 4) == 14 ? 2 : (c >> 3) == 30 ? 3 : -1;
        if (extra < 0 || i + (size_t)extra >= s.size()) {
            out += L'\xFFFD';  // a broken sequence: one replacement character per byte, as MultiByteToWideChar
            ++i;
            continue;
        }
        uint32_t cp = extra ? c & (0x3F >> extra) : c;
        bool ok = true;
        for (int k = 1; k <= extra; ++k) {
            uint8_t cc = (uint8_t)s[i + k];
            if ((cc >> 6) != 2) ok = false;
            cp = (cp << 6) | (cc & 0x3F);
        }
        if (!ok) {
            out += L'\xFFFD';
            ++i;
            continue;
        }
        out += (wchar_t)cp;
        i += extra + 1;
    }
    return out;
}

std::string WideToUtf8(std::wstring_view s) {
    std::string out;
    out.reserve(s.size());
    for (wchar_t w : s) {
        uint32_t cp = (uint32_t)w;
        if (cp < 0x80) {
            out += (char)cp;
        } else if (cp < 0x800) {
            out += (char)(0xC0 | (cp >> 6));
            out += (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += (char)(0xE0 | (cp >> 12));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        } else {
            out += (char)(0xF0 | (cp >> 18));
            out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F));
            out += (char)(0x80 | (cp & 0x3F));
        }
    }
    return out;
}

uint64_t NowMs() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000 + (uint64_t)ts.tv_nsec / 1000000;
}

double NowSeconds() {
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

std::wstring ModuleDir(void* module) {
    Dl_info info{};
    if (!dladdr(module ? module : (void*)&ModuleDir, &info) || !info.dli_fname) return L"./";
    std::wstring p = Utf8ToWide(info.dli_fname);
    size_t slash = p.find_last_of(L'/');
    return slash == std::wstring::npos ? L"./" : p.substr(0, slash + 1);
}

// the PC's code builds paths with backslashes (profiles\name.bin): here they are folders as well
static std::string Native(std::wstring_view path) {
    std::string p = WideToUtf8(path);
    for (char& c : p)
        if (c == '\\') c = '/';
    return p;
}

bool ReadFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    int fd = open(Native(path).c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size > 512ll * 1024 * 1024) {
        close(fd);
        return false;
    }
    out.resize((size_t)st.st_size);
    size_t done = 0;
    while (done < out.size()) {
        ssize_t r = read(fd, out.data() + done, out.size() - done);
        if (r <= 0) break;
        done += (size_t)r;
    }
    close(fd);
    return done == out.size();
}

bool WriteFileBytes(const std::wstring& path, const void* data, size_t size, bool durable) {
    std::string target = Native(path), tmp = target + ".tmp";
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t done = 0;
    while (done < size) {
        ssize_t w = write(fd, (const uint8_t*)data + done, size - done);
        if (w <= 0) break;
        done += (size_t)w;
    }
    bool ok = done == size && (!durable || fsync(fd) == 0);  // a power cut left an empty profile
    close(fd);
    if (!ok) {
        unlink(tmp.c_str());
        return false;
    }
    return rename(tmp.c_str(), target.c_str()) == 0;
}

bool FileExists(const std::wstring& path) {
    struct stat st;
    return stat(Native(path).c_str(), &st) == 0 && !S_ISDIR(st.st_mode);
}

void EnsureDirectory(const std::wstring& path) {
    std::string p = Native(path);
    // 0770 and no chmod: Android/data/<package> folders are setgid to group ext_data_rw (USB, adb), a new folder takes
    // that group and bit, and a chmod by the app drops the bit (it is not in the group): the log after one was unreadable
    for (size_t i = 1; i <= p.size(); ++i)
        if (i == p.size() || p[i] == '/') mkdir(p.substr(0, i).c_str(), 0770);
}

void Sleep(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

uint64_t GetTickCount64() { return NowMs(); }

bool DeleteFileW(const wchar_t* path) { return unlink(Native(path).c_str()) == 0; }
#endif

uint32_t Crc32(const void* data, size_t size, uint32_t crc) {
    static uint32_t table[256];
    static bool init = false;
    if (!init) {
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    crc = ~crc;
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < size; ++i) crc = table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

std::string Trim(std::string_view s) {
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ') ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ') --b;
    return std::string(s.substr(a, b - a));
}

std::string ToLower(std::string_view s) {
    std::wstring w = Utf8ToWide(s);
#ifdef _WIN32
    CharLowerBuffW(w.data(), (DWORD)w.size());
#else
    for (wchar_t& c : w) {  // Latin and Cyrillic, what nicknames and commands use
        if ((c >= L'A' && c <= L'Z') || (c >= 0x0410 && c <= 0x042F)) c += 0x20;
        else if (c >= 0x0400 && c <= 0x040F) c += 0x50;
    }
#endif
    return WideToUtf8(w);
}

std::vector<std::string> Split(std::string_view s, char sep) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t i = 0; i <= s.size(); ++i) {
        if (i == s.size() || s[i] == sep) {
            out.emplace_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    return out;
}

std::string Format(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n < 0) return {};
    if ((size_t)n < sizeof(buf)) return std::string(buf, n);
    std::string out(n, '\0');
    va_start(ap, fmt);
    vsnprintf(out.data(), n + 1, fmt, ap);
    va_end(ap);
    return out;
}

bool ReservedFileName(std::string_view name) {
    std::string n = ToLower(std::string(name.substr(0, name.find('.'))));
    static const char* const kDevices[] = {"con", "prn", "aux", "nul"};
    for (const char* d : kDevices)
        if (n == d) return true;
    return n.size() == 4 && (n.compare(0, 3, "com") == 0 || n.compare(0, 3, "lpt") == 0) && n[3] >= '1' && n[3] <= '9';
}

std::string SanitizeNickname(std::string_view nick) {
    std::wstring w = Utf8ToWide(Trim(nick));
    std::wstring out;
    for (wchar_t c : w) {
        bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') ||
                  (c >= 0x0410 && c <= 0x044F) || c == 0x0401 || c == 0x0451 || c == L'_' || c == L'-' ||
                  c == L'.' || c == L'[' || c == L']';
        if (ok) out += c;
        if (out.size() >= 20) break;
    }
    return WideToUtf8(out);
}

}  // namespace coop
