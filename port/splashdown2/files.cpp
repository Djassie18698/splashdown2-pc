// Splashdown: Rides Gone Wild (USA, SLUS-20686): the game's file reads from ordinary files.
//
// The game reads the disc through one small class of its own, PSXFileIO (0x00267440..0x00267DE0). A file handle holds
// the file's first sector, its size and a position; the two functions that fetch data are
//   0x002677D0  Read(dst, bytes, file)                                 synchronous, through a 128-sector cache
//   0x00267B20  ReadSectorsAsync(buf, bytes, bufsize, file, wait, *err) starts a read of whole sectors and returns
// Both end in sceCdRead and the emulated drive. Here they read the same bytes from the disc's files in a folder
// (scripts/extract_disc.py extract <iso> <folder> writes them to <folder>/layer0), found through the table of names
// and sectors the program carries at 0x003B28D0. Nothing is kept outside the game's memory: the position stays in the
// game's handle, so a saved state loads with the hooks on or off.
//
// PS2_NATIVE=files           on: Read and ReadSectorsAsync from the folder (files=async says the same)
// PS2_NATIVE=files=sync      Read from the folder; ReadSectorsAsync stays the game's own
// PS2_NATIVE=-files (or 0)   off: the game's own code reads the disc
// PS2_NATIVE=files=compare   the game's own code reads the disc, and every result is compared with what the native
//                            read gives (bytes, return value, new position); differences are printed and counted
// Nothing in the game reaches ReadSectorsAsync: its one caller (0x002E6040, once a frame) looks at a list at +A8 of the
// user interface manager that only the constructor writes, with 0. Checked with a list put there for a test: 3300 reads
// of all files at varied positions, in menus and a race, gave the disc image's sectors, with either code.
// The folder: PS2_NATIVE_DISC=<folder>, else the --disc folder when the disc is one, else <game folder>/files. Without one the same
// bytes come straight from the disc image.

#include "disc_files.hpp"

#include "ps2/disc.hpp"
#include "ps2/memory.hpp"
#include "ps2/native.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using namespace ps2;

constexpr std::uint32_t kFileTable = 0x003B28D0u, kFileCount = 319u, kRecord = 40u;
constexpr std::uint32_t kSector = 2048u;

struct DiscFile {
    std::uint32_t lba = 0;
    std::uint32_t size = 0;
    std::string name;  // as in the program's table: \APPSTART\LOADING.RES;1
    std::string path;
    std::uint64_t start = 0;  // where it begins in `path`: 0, or its place in the disc image
    std::FILE *file = nullptr;
};

std::vector<DiscFile> g_files;  // by first sector
bool g_compare = false;
bool g_async_native = true;

struct Count {
    std::uint64_t reads = 0, bytes = 0, differences = 0, unchecked = 0, left = 0;
};
Count g_sync, g_async;
int g_printed = 0;

std::uint8_t *guest(std::uint32_t address, std::uint64_t size) {
    const std::uint32_t a = address & 0x1FFFFFFFu;  // the mirrors of main memory
    return std::uint64_t{a} + size <= kRamSize ? g_ram + a : nullptr;
}

std::uint32_t sectors_of(const DiscFile &f) { return (f.size + kSector - 1) / kSector; }

DiscFile *file_at(std::uint32_t lba) {
    const auto it = std::lower_bound(g_files.begin(), g_files.end(), lba, [](const DiscFile &f, std::uint32_t v) { return f.lba < v; });
    return it != g_files.end() && it->lba == lba ? &*it : nullptr;
}

// `size` bytes of the file from `offset`; false when the host file does not give them all.
bool read_file(DiscFile &f, std::uint32_t offset, std::uint8_t *out, std::uint32_t size) {
    if (!size) return true;
    if (std::uint64_t{offset} + size > f.size) return false;
    if (!f.file) f.file = os::open(f.path, "rb");
    if (!f.file) return false;
#ifdef _WIN32
    if (_fseeki64(f.file, static_cast<long long>(f.start + offset), SEEK_SET) != 0) return false;
#else
    if (fseeko(f.file, static_cast<off_t>(f.start + offset), SEEK_SET) != 0) return false;
#endif
    return std::fread(out, 1, size, f.file) == size;
}

// Whole sectors as the disc has them: a file's bytes, zeros after its end up to the sector's, zeros between files.
bool read_sectors(std::uint32_t lsn, std::uint32_t count, std::uint8_t *out) {
    std::memset(out, 0, std::size_t{count} * kSector);
    std::uint32_t done = 0;
    while (done < count) {
        const std::uint32_t s = lsn + done;
        auto it = std::upper_bound(g_files.begin(), g_files.end(), s, [](std::uint32_t v, const DiscFile &f) { return v < f.lba; });
        if (it != g_files.begin() && s < std::prev(it)->lba + sectors_of(*std::prev(it))) {
            DiscFile &f = *std::prev(it);
            const std::uint32_t first = s - f.lba, run = std::min(count - done, sectors_of(f) - first);
            const std::uint32_t offset = first * kSector, bytes = std::min(run * kSector, f.size - offset);
            if (!read_file(f, offset, out + std::size_t{done} * kSector, bytes)) return false;
            done += run;
        } else {
            // not in a file: zeros up to the next file
            const std::uint32_t next = it == g_files.end() ? UINT32_MAX : it->lba;
            done += std::min(count - done, next - s);
        }
    }
    return true;
}

struct Handle {
    std::uint32_t at = 0, lba = 0, pos = 0, size = 0;
};

Handle handle(std::uint32_t at) { return {at, ld32(at + 36u), ld32(at + 44u), ld32(at + 48u)}; }

// ------------------------------------------------------------------------------------------------- Read

struct PendingRead {
    bool on = false;
    std::uint32_t dst = 0;
    std::int32_t bytes = 0;
    Handle h;
};
PendingRead g_read;

void difference(Count &count, const char *what, const DiscFile *f, const Handle &h, const std::string &text) {
    ++count.differences;
    if (g_printed++ >= 40) return;
    std::fprintf(stderr, "[native] files compare: frame %llu %s differs for %s (first sector %u) at position %u: %s\n",
                 static_cast<unsigned long long>(frames_run()), what, f ? f->name.c_str() : "a file that is not in the table", h.lba, h.pos, text.c_str());
}

// What the native read answers for Read(dst, bytes, file): the count. -1: not a call it takes (the game's code runs).
std::int64_t native_read_count(std::int32_t bytes, const Handle &h) {
    if (!h.at || bytes <= 0) return -1;
    if (h.pos >= h.size) return 0;  // the game's Eof(): nothing is read
    return std::min<std::uint32_t>(static_cast<std::uint32_t>(bytes), h.size - h.pos);
}

bool psx_read(Cpu &c) {
    const std::uint32_t dst = c.r[4].w[0];
    const std::int32_t bytes = static_cast<std::int32_t>(c.r[5].w[0]);
    const Handle h = handle(c.r[6].w[0]);
    if (g_compare) {
        g_read = {true, dst, bytes, h};
        return false;
    }
    const std::int64_t n = native_read_count(bytes, h);
    if (n < 0) return false;
    if (n > 0) {
        DiscFile *f = file_at(h.lba);
        std::uint8_t *out = guest(dst, static_cast<std::uint64_t>(n));
        if (!f || !out || !read_file(*f, h.pos, out, static_cast<std::uint32_t>(n))) return false;
        watch_span(dst, static_cast<std::uint32_t>(n), "native:read");
        st32(h.at + 44u, h.pos + static_cast<std::uint32_t>(n));
    }
    ++g_sync.reads;
    g_sync.bytes += static_cast<std::uint64_t>(n);
    c.r[2].sd[0] = static_cast<std::int32_t>(n);
    return true;
}

// Compare mode, where the game's Read returns: v0 is its count, the bytes are at dst, the handle has the new position.
bool psx_read_returns(Cpu &c) {
    if (!g_compare || !g_read.on) return false;
    const PendingRead r = g_read;
    g_read.on = false;
    const std::int32_t got = static_cast<std::int32_t>(c.r[2].w[0]);
    const std::int64_t want = native_read_count(r.bytes, r.h);
    ++g_sync.reads;
    if (want < 0) {
        ++g_sync.unchecked;
        return false;
    }
    DiscFile *f = file_at(r.h.lba);
    char text[160];
    if (got != want) {
        std::snprintf(text, sizeof text, "asked for %d bytes of %u, the game's code returned %d, the native read gives %lld", r.bytes, r.h.size, got,
                      static_cast<long long>(want));
        difference(g_sync, "the count", f, r.h, text);
    }
    const std::uint32_t pos = ld32(r.h.at + 44u);
    if (pos != r.h.pos + static_cast<std::uint32_t>(want)) {
        std::snprintf(text, sizeof text, "the game's code left the position at %u, the native read at %u", pos, r.h.pos + static_cast<std::uint32_t>(want));
        difference(g_sync, "the position", f, r.h, text);
    }
    const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::int64_t>(want, std::max(got, 0)));
    if (n) {
        static std::vector<std::uint8_t> mine;
        mine.resize(n);
        const std::uint8_t *theirs = guest(r.dst, n);
        if (!f || !theirs || !read_file(*f, r.h.pos, mine.data(), n)) {
            difference(g_sync, "the data", f, r.h, "the native read could not get the bytes");
        } else if (std::memcmp(mine.data(), theirs, n) != 0) {
            std::uint32_t first = 0, bad = 0;
            for (std::uint32_t i = n; i-- > 0;)
                if (mine[i] != theirs[i]) { first = i; ++bad; }
            std::snprintf(text, sizeof text, "%u of %u bytes, the first at +%u (game %02X, file %02X)", bad, n, first, theirs[first], mine[first]);
            difference(g_sync, "the data", f, r.h, text);
        }
        g_sync.bytes += n;
    }
    return false;
}

// ------------------------------------------------------------------------------------------------- ReadSectorsAsync

std::int32_t div_sector(std::int32_t v) { return (v < 0 ? v + 2047 : v) >> 11; }  // as the game's code divides: towards zero

struct AsyncPlan {
    bool takes = false;
    std::uint32_t lsn = 0;
    std::int32_t sectors = 0;
};

// The arithmetic of 0x00267B20: which sectors it reads for (bytes, bufsize) at the handle's position.
AsyncPlan async_plan(std::int32_t bytes, std::int32_t bufsize, const Handle &h) {
    AsyncPlan p;
    if (!h.at) return p;
    p.takes = true;
    const std::int32_t left = static_cast<std::int32_t>(h.size - h.pos);
    std::int32_t want = left < bytes ? left : bytes;
    p.lsn = h.lba + static_cast<std::uint32_t>(div_sector(static_cast<std::int32_t>(h.pos)));
    p.sectors = div_sector(want + 2047) + 1;
    const std::int32_t over = p.sectors * 2048 - bufsize;
    if (over > 0) {
        want -= over + 2047;
        p.sectors = div_sector(want + 2047) + 1;
    }
    return p;
}

struct PendingAsync {
    bool on = false, started = false;
    std::uint32_t buf = 0;
    AsyncPlan plan;
    Handle h;
};
PendingAsync g_async_read;

bool psx_read_sectors(Cpu &c) {
    const std::uint32_t buf = c.r[4].w[0];
    const Handle h = handle(c.r[7].w[0]);
    const AsyncPlan p = async_plan(static_cast<std::int32_t>(c.r[5].w[0]), static_cast<std::int32_t>(c.r[6].w[0]), h);
    if (g_compare) {
        if (g_async_read.on && g_async_read.started) ++g_async.unchecked;  // the one before was never seen to finish
        g_async_read = {p.takes, false, buf, p, h};
        return false;
    }
    if (!g_async_native) {
        ++g_async.left;
        return false;
    }
    if (!p.takes) return false;
    std::uint32_t bytes = 0;
    if (p.sectors > 0) {
        bytes = static_cast<std::uint32_t>(p.sectors) * kSector;
        std::uint8_t *out = guest(buf, bytes);
        if (!out || !read_sectors(p.lsn, static_cast<std::uint32_t>(p.sectors), out)) return false;
        watch_span(buf, bytes, "native:read");
        st32(h.at + 44u, h.pos + bytes);
    }
    ++g_async.reads;
    g_async.bytes += bytes;
    c.r[2].sd[0] = static_cast<std::int32_t>(bytes);
    return true;
}

// Compare mode, where ReadSectorsAsync returns: the read has only been started.
bool psx_read_sectors_returns(Cpu &c) {
    PendingAsync &a = g_async_read;
    if (!g_compare || !a.on) return false;
    const std::int32_t got = static_cast<std::int32_t>(c.r[2].w[0]);
    const std::int32_t want = a.plan.sectors > 0 ? a.plan.sectors * 2048 : 0;
    ++g_async.reads;
    if (got == 0 && want != 0) {
        // the drive was not ready (error 6): the game asks again later, nothing was read
        a.on = false;
        ++g_async.unchecked;
        return false;
    }
    char text[160];
    if (got != want) {
        std::snprintf(text, sizeof text, "the game's code returned %d, the native read gives %d", got, want);
        difference(g_async, "the count of a sector read", file_at(a.h.lba), a.h, text);
    }
    const std::uint32_t pos = ld32(a.h.at + 44u);
    if (pos != a.h.pos + static_cast<std::uint32_t>(want)) {
        std::snprintf(text, sizeof text, "the game's code left the position at %u, the native read at %u", pos, a.h.pos + static_cast<std::uint32_t>(want));
        difference(g_async, "the position of a sector read", file_at(a.h.lba), a.h, text);
    }
    a.started = want != 0;
    a.on = a.started;
    return false;
}

// Compare mode: the drive has finished, so the sectors of the read started before are in the game's buffer.
void async_finished() {
    PendingAsync &a = g_async_read;
    if (!a.on || !a.started) return;
    a.on = false;
    const std::uint32_t bytes = static_cast<std::uint32_t>(a.plan.sectors) * kSector;
    static std::vector<std::uint8_t> mine;
    mine.resize(bytes);
    const std::uint8_t *theirs = guest(a.buf, bytes);
    DiscFile *f = file_at(a.h.lba);
    if (!theirs || !read_sectors(a.plan.lsn, static_cast<std::uint32_t>(a.plan.sectors), mine.data())) {
        difference(g_async, "the data of a sector read", f, a.h, "the native read could not get the bytes");
    } else if (std::memcmp(mine.data(), theirs, bytes) != 0) {
        std::uint32_t first = 0, bad = 0;
        for (std::uint32_t i = bytes; i-- > 0;)
            if (mine[i] != theirs[i]) { first = i; ++bad; }
        char text[160];
        std::snprintf(text, sizeof text, "%u of %u bytes, the first at +%u (game %02X, files %02X)", bad, bytes, first, theirs[first], mine[first]);
        difference(g_async, "the data of a sector read", f, a.h, text);
    }
    g_async.bytes += bytes;
}

bool psx_is_idle_returns(Cpu &c) {
    if (g_compare && c.r[2].w[0] == 1u) async_finished();
    return false;
}

bool psx_finish_returns(Cpu &c) {
    if (g_compare && c.r[2].w[0] == 0u) async_finished();
    return false;
}

// ------------------------------------------------------------------------------------------------- start

void report() {
    if (g_compare) {
        std::fprintf(stderr, "[native] files compare: %llu Read calls, %llu bytes compared, %llu differences, %llu calls not compared\n",
                     static_cast<unsigned long long>(g_sync.reads), static_cast<unsigned long long>(g_sync.bytes), static_cast<unsigned long long>(g_sync.differences),
                     static_cast<unsigned long long>(g_sync.unchecked));
        std::fprintf(stderr, "[native] files compare: %llu sector reads, %llu bytes compared, %llu differences, %llu reads not compared\n",
                     static_cast<unsigned long long>(g_async.reads), static_cast<unsigned long long>(g_async.bytes), static_cast<unsigned long long>(g_async.differences),
                     static_cast<unsigned long long>(g_async.unchecked + (g_async_read.on && g_async_read.started ? 1 : 0)));
    } else {
        std::fprintf(stderr, "[native] files: %llu Read calls (%llu bytes) and %llu sector reads (%llu bytes) from the folder\n",
                     static_cast<unsigned long long>(g_sync.reads), static_cast<unsigned long long>(g_sync.bytes), static_cast<unsigned long long>(g_async.reads),
                     static_cast<unsigned long long>(g_async.bytes));
        if (g_async.left)
            std::fprintf(stderr, "[native] files: %llu sector reads were left to the game's code (PS2_NATIVE=files takes them)\n",
                         static_cast<unsigned long long>(g_async.left));
    }
}

std::string files_root() {
    namespace fs = std::filesystem;
    std::vector<std::string> tries;
    if (const std::string env = os::env("PS2_NATIVE_DISC"); !env.empty()) tries.push_back(env);
    if (const std::string disc = native::disc_dir(); !disc.empty()) tries.push_back(disc);
    if (const std::string game = native::game_dir(); !game.empty()) tries.push_back(os::utf8(os::path(game) / "files"));
    std::error_code error;
    for (const std::string &dir : tries) {
        const fs::path layer = os::path(dir) / "layer0";  // what scripts/extract_disc.py writes
        if (fs::is_directory(layer, error)) return os::utf8(layer);
        if (fs::is_directory(os::path(dir), error)) return dir;
    }
    if (fs::is_regular_file(os::path(g_options.disc_path), error) && disc::is_open()) return g_options.disc_path;
    std::string list;
    for (const std::string &dir : tries) list += (list.empty() ? "" : ", ") + dir;
    std::fprintf(stderr, "[native] files: no folder with the disc's files (looked at: %s). Make one with scripts/extract_disc.py extract <disc image> <folder> "
                         "and name it with PS2_NATIVE_DISC=<folder>, or put it in the game folder as 'files'\n", list.empty() ? "nothing, no --game-dir" : list.c_str());
    return {};
}

bool start(const std::string &mode) {
    g_compare = mode == "compare";
    g_async_native = mode.empty() || mode == "async";
    if (!g_async_native && !g_compare && mode != "sync") {
        std::fprintf(stderr, "[native] files: PS2_NATIVE=files=%s is not a mode (compare, async and sync are)\n", mode.c_str());
        return false;
    }
    const std::string root = files_root();
    if (root.empty()) return false;
    const bool image = root == g_options.disc_path && !std::filesystem::is_directory(os::path(root));
    for (DiscFile &f : g_files)
        if (f.file) std::fclose(f.file);
    g_files.clear();
    std::error_code error;
    for (std::uint32_t i = 0; i < kFileCount; ++i) {
        const std::uint32_t at = kFileTable + i * kRecord;
        DiscFile f;
        f.lba = ld32(at + 8u);
        f.size = ld32(at + 32u);
        for (std::uint32_t p = ld32(at); f.name.size() < 128; ++p) {
            const char ch = static_cast<char>(ld8(p));
            if (!ch) break;
            f.name += ch;
        }
        // \APPSTART\LOADING.RES;1 -> APPSTART/LOADING.RES
        std::string rel = f.name.substr(0, f.name.find(';'));
        std::replace(rel.begin(), rel.end(), '\\', '/');
        while (!rel.empty() && rel.front() == '/') rel.erase(rel.begin());
        const std::filesystem::path path = os::path(root) / os::path(rel);
        if (image) {
            const auto entry = disc::find(rel);
            if (!entry || entry->sector != f.lba || entry->size != f.size) {
                std::fprintf(stderr, "[native] files: %s is not in the disc image where the program's table says\n", rel.c_str());
                g_files.clear();
                return false;
            }
            f.path = root;
            f.start = std::uint64_t{f.lba} * kSector;
            g_files.push_back(std::move(f));
            continue;
        }
        f.path = os::utf8(path);
        const std::uintmax_t size = std::filesystem::file_size(path, error);
        if (error || size != f.size) {
            std::fprintf(stderr, "[native] files: %s in %s %s (the program's table says %u bytes): the folder is not this disc\n", rel.c_str(), root.c_str(),
                         error ? "is missing" : "has another size", f.size);
            g_files.clear();
            return false;
        }
        g_files.push_back(std::move(f));
    }
    std::sort(g_files.begin(), g_files.end(), [](const DiscFile &a, const DiscFile &b) { return a.lba < b.lba; });
    std::fprintf(stderr, "[native] files: %zu files of the disc in %s%s\n", g_files.size(), root.c_str(), g_compare ? ", compare mode: the game's code reads, the files are checked against it" : "");
    static bool reporting = false;
    if (!reporting) {
        reporting = true;
        os::at_exit(report);
    }
    return true;
}

// The bytes the hooks rely on: PSXFileIO's code and the file table. The values are of SLUS_206.86 as it is on the disc;
// a 16:9 patch does not touch either.
constexpr native::Check kChecks[] = {
    {0x00267440u, 0x000009C0u, 0x849E21AED805F27Dull},
    {kFileTable, kFileCount * kRecord, 0x97F734860B3C9973ull},
};

constexpr native::Hook kHooks[] = {
    {0x002677D0u, psx_read, "PSXFileIO::Read"},
    {0x00267AE8u, psx_read_returns, "PSXFileIO::Read.returns"},
    {0x00267B20u, psx_read_sectors, "PSXFileIO::ReadSectorsAsync"},
    {0x00267C28u, psx_read_sectors_returns, "PSXFileIO::ReadSectorsAsync.returns"},
    {0x00267C80u, psx_is_idle_returns, "PSXFileIO::IsIdle.returns"},
    {0x00267CD0u, psx_finish_returns, "PSXFileIO::Finish.returns"},
};

constexpr native::Group kGroup = {"files", "Splashdown: Rides Gone Wild, SLUS-20686", true, kChecks, std::size(kChecks), kHooks, std::size(kHooks), start};
const native::Register g_register(kGroup);

}

bool sd2files::find(const std::string &name, Found &out) {
    const std::string want = "\\" + name + ";1";  // as the game's Open builds it
    for (std::uint32_t i = 0; i < kFileCount; ++i) {
        const std::uint32_t at = kFileTable + i * kRecord, text = ld32(at);
        bool same = true;
        for (std::uint32_t k = 0; k <= want.size() && same; ++k)
            same = std::toupper(ld8(text + k)) == std::toupper(k < want.size() ? static_cast<unsigned char>(want[k]) : 0);
        if (!same) continue;
        out = {ld32(at + 8u), ld32(at + 32u), {}, 0};
        if (const DiscFile *f = file_at(out.lba)) {
            out.path = f->path;
            out.start = f->start;
        }
        return true;
    }
    return false;
}
