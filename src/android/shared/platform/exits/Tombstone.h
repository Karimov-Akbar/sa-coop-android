#pragma once
// A native crash's report as Android keeps it (ApplicationExitInfo.getTraceInputStream for REASON_CRASH_NATIVE, Android
// 12 and on): debuggerd's tombstone in protobuf (system/core/debuggerd/proto/tombstone.proto). What a log line needs of
// it: the signal, the fault address, the abort message, the crashed thread's name and its frames. Read off bytes the
// system wrote, each length checked against what is left. Self-checked in E:\GTA COOP Tests\unit\test_tombstone.cpp.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace coop::exits {

struct CrashFrame {
    uint64_t relPc = 0, functionOffset = 0;
    std::string function, file;  // the file's own name, its folders left out
};
struct Crash {
    int signal = 0;
    std::string signalName, codeName, abort, thread;
    bool hasFault = false;
    uint64_t faultAddress = 0;
    std::vector<CrashFrame> frames;
    // the game's own thread at that moment (its frames run through OS_ApplicationTick) when another thread crashed:
    // 03.12.2026 the stream and sound loaders fell on memory spoilt before, and what the game thread did was the lead
    std::vector<CrashFrame> gameFrames;
};

namespace pb {
struct Field {
    uint32_t number = 0, wire = 0;
    uint64_t value = 0;          // a varint's or a fixed one's
    const uint8_t* data = nullptr;  // a length-delimited one's bytes
    size_t size = 0;
    std::string Text() const { return data ? std::string((const char*)data, size) : std::string(); }
};
struct Reader {
    const uint8_t* p;
    const uint8_t* end;
    bool ok = true;
    Reader(const uint8_t* bytes, size_t n) : p(bytes), end(bytes + n) {}
    uint64_t Varint() {
        uint64_t v = 0;
        for (int shift = 0; shift < 64; shift += 7) {
            if (p >= end) break;
            uint8_t b = *p++;
            v |= (uint64_t)(b & 0x7F) << shift;
            if (!(b & 0x80)) return v;
        }
        ok = false;
        return 0;
    }
    bool Next(Field& f) {
        if (!ok || p >= end) return false;
        uint64_t key = Varint();
        f = Field{(uint32_t)(key >> 3), (uint32_t)(key & 7)};
        size_t left = (size_t)(end - p);
        switch (f.wire) {
        case 0: f.value = Varint(); break;
        case 1:
            if (left < 8) return ok = false;
            memcpy(&f.value, p, 8), p += 8;
            break;
        case 2: {
            uint64_t n = Varint();
            if (!ok || n > (uint64_t)(end - p)) return ok = false;
            f.data = p, f.size = (size_t)n, p += n;
            break;
        }
        case 5: {
            if (left < 4) return ok = false;
            uint32_t v;
            memcpy(&v, p, 4), p += 4;
            f.value = v;
            break;
        }
        default: return ok = false;  // groups: not in this message
        }
        return ok;
    }
};
}  // namespace pb

inline std::string FileOwnName(const std::string& path) {
    size_t cut = path.find_last_of('/');
    return cut == std::string::npos ? path : path.substr(cut + 1);
}

// Tombstone: tid 6, signal_info 10 (number 1, name 2, code_name 4, has_fault_address 8, fault_address 9), abort_message
// 14, threads 16 (a map's entries: key 1, Thread 2: name 2, current_backtrace 4: rel_pc 1, function_name 4,
// function_offset 5, file_name 6). False: nothing of a crash in it (cut short, another format).
inline bool ReadTombstone(const uint8_t* bytes, size_t size, Crash& out, size_t maxFrames = 32) {
    out = Crash{};
    uint64_t tid = 0;
    std::vector<std::pair<uint64_t, pb::Field>> threads;  // by their ids, their Thread messages
    pb::Reader top(bytes, size);
    pb::Field f;
    while (top.Next(f)) {
        if (f.number == 6 && f.wire == 0) tid = f.value;
        else if (f.number == 14 && f.wire == 2) out.abort = f.Text();
        else if (f.number == 10 && f.wire == 2) {
            pb::Reader sig(f.data, f.size);
            pb::Field g;
            while (sig.Next(g)) {
                if (g.number == 1 && g.wire == 0) out.signal = (int)(int32_t)g.value;
                else if (g.number == 2 && g.wire == 2) out.signalName = g.Text();
                else if (g.number == 4 && g.wire == 2) out.codeName = g.Text();
                else if (g.number == 8 && g.wire == 0) out.hasFault = g.value != 0;
                else if (g.number == 9 && g.wire == 0) out.faultAddress = g.value;
            }
        } else if (f.number == 16 && f.wire == 2) {
            pb::Reader entry(f.data, f.size);
            pb::Field g;
            uint64_t key = 0;
            pb::Field thread;
            while (entry.Next(g)) {
                if (g.number == 1 && g.wire == 0) key = g.value;
                else if (g.number == 2 && g.wire == 2) thread = g;
            }
            if (thread.data) threads.push_back({key, thread});
        }
    }
    auto read = [](const pb::Field& t, std::string& name, std::vector<CrashFrame>& frames, size_t maxFrames) {
        pb::Reader thread(t.data, t.size);
        pb::Field g;
        while (thread.Next(g)) {
            if (g.number == 2 && g.wire == 2) name = g.Text();
            if (g.number != 4 || g.wire != 2 || frames.size() >= maxFrames) continue;
            CrashFrame frame;
            pb::Reader fr(g.data, g.size);
            pb::Field h;
            while (fr.Next(h)) {
                if (h.number == 1 && h.wire == 0) frame.relPc = h.value;
                else if (h.number == 4 && h.wire == 2) frame.function = h.Text();
                else if (h.number == 5 && h.wire == 0) frame.functionOffset = h.value;
                else if (h.number == 6 && h.wire == 2) frame.file = FileOwnName(h.Text());
            }
            frames.push_back(std::move(frame));
        }
    };
    const pb::Field* crashed = nullptr;
    for (auto& [id, t] : threads)
        if (id == tid) crashed = &t;
    if (!crashed && !threads.empty()) crashed = &threads.front().second;
    if (crashed) read(*crashed, out.thread, out.frames, maxFrames);
    for (auto& [id, t] : threads) {  // the frame loop lies some 25 calls under what it does: looked for in 64
        if (&t == crashed) continue;
        std::string name;
        std::vector<CrashFrame> frames;
        read(t, name, frames, 64);
        bool game = false;
        for (const CrashFrame& fr : frames) game = game || fr.function.find("OS_ApplicationTick") != std::string::npos;
        if (!game) continue;
        if (frames.size() > maxFrames) frames.resize(maxFrames);
        out.gameFrames = std::move(frames);
        break;
    }
    return out.signal != 0 || !out.frames.empty() || !out.abort.empty();
}

}  // namespace coop::exits
