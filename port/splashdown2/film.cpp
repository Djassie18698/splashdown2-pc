// Splashdown: Rides Gone Wild (USA, SLUS-20686): the films, played by native code.
//
// The game's film player (PSXMpegVideo.cpp and PSXMediaControl.cpp in its own words) is a few small objects: a byte stream from the disc,
// a demultiplexer that fills a video ring and a sound ring, a decoder (Sony's libmpeg on the picture chip, the IPU), and the sound feed.
// Once a picture it asks the decoder for the next one, uploads it as a texture, gives the sound driver what its buffer has room for, and
// fills the rings until the time of the next picture. That control code stays: when a film starts, is skipped or ends is the game's
// decision, by the same buttons. The parts below it are here:
//   0x001C4D10 Open, 0x001C4FC0 Rewind, 0x001C5030 Close   the .PSS file: from the folder of loose files, else from the disc image
//   0x001C5650 Pump                                        takes the program stream apart: video to a queue here, sound to the game's ring
//   0x001C6580 NextPicture                                 decodes a picture (film/src/mpeg2.cpp) into the game's picture buffer
//   0x001C7410 Send                                        sound for the driver's film buffer: a copy instead of a SIF transfer
//   0x003A90C0 the drive's stream (sceCdStInit, StStart, StSeek, StStop)  answered at once: the film's bytes are read here
//   0x0038A0C8, 0x0038A4E0 sceMpegInit, sceMpegReset       nothing to do: no IPU, no DMA
// The queue and the sound ring have the sizes of the game's, and are filled packet by packet as it does, so the sound starts at the same
// picture. Everything the game reads of its objects is written as its own code would.
//
// PS2_NATIVE=film            on (the default)
// PS2_NATIVE=-film (or 0)    off: the game's player, libmpeg and the emulated IPU
// PS2_NATIVE=film=compare    the game's player plays, and every picture it makes is compared with the native decoder's
// PS2_NATIVE_FILM_PLAY=<name>  for tests: every film the game opens is this one instead, e.g. UI\NTSC\CREDITS.PSS (on and compare)

#include "disc_files.hpp"
#include "sd2film/mpeg2.hpp"

#include "iop/iop.hpp"

#include "ps2/disc.hpp"
#include "ps2/fpu.hpp"
#include "ps2/memory.hpp"
#include "ps2/native.hpp"
#include "ps2/os.hpp"
#include "ps2/system.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace ps2;

constexpr std::uint32_t kVideoRing = 0x60000u;  // the game's video ring
constexpr std::uint32_t kChunk = 0x4000u;       // what the game takes apart at a time
constexpr std::uint32_t kPictureBytes = 640u * 448u * 4u;

bool g_compare = false;
std::string g_play;

// ---- the .PSS file ----

struct Source {
    sd2files::Found where;
    std::FILE *file = nullptr;
    std::vector<std::uint8_t> block;  // the bytes from block_at on
    std::uint32_t block_at = 0;

    void close() {
        if (file) std::fclose(file);
        file = nullptr;
        block.clear();
    }
    bool open(const sd2files::Found &f) {
        close();
        where = f;
        if (!f.path.empty()) file = os::open(f.path, "rb");
        return file || disc::is_open();
    }
    bool seek(std::uint64_t to) {  // past 2 GB too: `file` can be the whole disc image
#ifdef _WIN32
        return _fseeki64(file, static_cast<long long>(to), SEEK_SET) == 0;
#else
        return fseeko(file, static_cast<off_t>(to), SEEK_SET) == 0;
#endif
    }
    // The bytes from `at` on, `want` of them or what the file has left; nothing when they cannot be read.
    const std::uint8_t *bytes(std::uint32_t at, std::uint32_t want, std::uint32_t &got) {
        got = at < where.size ? std::min(want, where.size - at) : 0;
        if (!got) return nullptr;
        if (at < block_at || at + got > block_at + block.size() || block.empty()) {
            const std::uint32_t from = at / disc::kSector * disc::kSector;
            const std::uint32_t size = std::min<std::uint32_t>(std::max<std::uint32_t>(at - from + got, 256u << 10), where.size - from);
            const std::uint32_t sectors = (size + disc::kSector - 1) / disc::kSector;
            block.assign(std::size_t{sectors} * disc::kSector, 0);
            block_at = from;
            const bool ok = file ? seek(where.start + from) && std::fread(block.data(), 1, size, file) == size
                                 : disc::read(where.lba + from / disc::kSector, sectors, block.data());
            if (!ok) {
                std::fprintf(stderr, "[film] %s cannot be read at byte %u\n", file ? where.path.c_str() : "the disc image", from);
                block.clear();
                got = 0;
                return nullptr;
            }
        }
        return block.data() + (at - block_at);
    }
};

// ---- a film that is playing ----

struct Film {
    bool open = false;
    std::string name;
    Source source;
    std::uint32_t position = 0;  // of the next packet in the file
    std::vector<std::uint8_t> video;
    std::size_t used = 0;     // bytes of `video` that are decoded
    std::size_t scan = 0;     // Mpeg2::picture_end's
    std::vector<std::uint8_t> sound;  // sound that had to wait: its ring was full while a picture still missed bytes
    sd2film::Mpeg2 decoder;
    bool ended = false;       // the last picture was given
    bool reached = false;     // that has happened since the film was opened
    std::uint32_t padding = 0;  // zero bytes behind the last picture: the game's decoder steps over them when it looks for the next one
    std::uint32_t taken = 0;    // bytes of the video that are decoded, modulo kBlock
    std::uint32_t shown = 0;  // pictures given since the start
    std::uint32_t given = 0;  // the same, over all rewinds, for the log
    std::uint64_t sound_bytes = 0, micros = 0, most = 0;

    std::size_t waiting() const { return video.size() - used; }
    void rewind_decoder() {
        video.clear();
        used = scan = 0;
        padding = taken = 0;
        decoder.reset();
        ended = false;
        shown = 0;
    }
};
Film g_film;
double g_read_micros = 0.0;  // what one piece of the file takes the game's own player; 0: nothing here takes time

constexpr std::uint32_t kBlock = 0x1000u;
constexpr std::uint32_t kPump = 0x001C5650u, kNext = 0x001C6580u, kSend = 0x001C7410u, kStream = 0x003A90C0u;

struct Count {
    std::uint64_t films = 0, pictures = 0, errors = 0, micros = 0, most = 0, sound_bytes = 0, sent = 0;
    std::uint64_t compared = 0, same = 0, answers = 0;
    std::uint64_t different_bytes = 0, bytes = 0, sum = 0;
    int largest = 0;
} g_total;

std::uint8_t *guest(std::uint32_t address, std::uint64_t size) {
    const std::uint32_t a = address & 0x1FFFFFFFu;
    return std::uint64_t{a} + size <= kRamSize ? g_ram + a : nullptr;
}

// ---- sound: the game's ring ----
// The object (0x84 bytes): +0 state (0: the 40 bytes in front of the samples are still coming), +4 those bytes, +0x2C how many are there, +0x30 the ring,
// +0x34 where the next bytes go, +0x38 bytes in it, +0x3C its size, +0x40 bytes since the start, +0x7C bytes of the film still to play.

bool give_sound(std::uint32_t object, const std::uint8_t *from, std::uint32_t bytes) {
    const std::uint32_t head = ld32(object) ? 0u : 0x28u - ld32(object + 0x2C);
    const std::uint32_t size = ld32(object + 0x3C);
    std::uint32_t write = ld32(object + 0x34);
    const std::uint32_t in = ld32(object + 0x38);
    std::uint8_t *ring = guest(ld32(object + 0x30), size), *header = guest(object + 4, 0x28);
    if (!ring || !header || !size || write >= size || head > 0x28u || head + (size - in) < bytes) return false;
    if (!ld32(object)) {
        const std::uint32_t n = std::min(bytes, head), have = 0x28u - head;
        std::memcpy(header + have, from, n);
        st32(object + 0x2C, have + n);
        if (have + n == 0x28u) {
            st32(object, 1);
            st32(object + 0x7C, ld32(object + 0x28));
        }
        from += n;
        bytes -= n;
    }
    const std::uint32_t first = std::min(bytes, size - write);
    std::memcpy(ring + write, from, first);
    std::memcpy(ring, from + first, bytes - first);
    st32(object + 0x34, (write + bytes) % size);
    st32(object + 0x38, in + bytes);
    st32(object + 0x40, ld32(object + 0x40) + bytes);
    return true;
}

void give_waiting_sound(std::uint32_t object) {
    std::vector<std::uint8_t> &s = g_film.sound;
    while (!s.empty()) {
        const std::uint32_t n = static_cast<std::uint32_t>(std::min<std::size_t>(s.size(), 0x800));
        if (!give_sound(object, s.data(), n)) return;
        s.erase(s.begin(), s.begin() + n);
    }
}

// Takes packets until about `most` bytes are done, or one does not fit, or the film's file ends. `sound`: the sound object, 0 to drop the
// sound (compare). `force`: a picture misses bytes, so a full ring does not stop it. Returns the bytes of the file it used up.
std::uint32_t pump(std::uint32_t sound, std::uint32_t most, bool force) {
    Film &f = g_film;
    if (sound) give_waiting_sound(sound);
    const std::uint32_t start = f.position;
    while (f.position - start < most) {
        std::uint32_t got = 0;
        const std::uint8_t *p = f.source.bytes(f.position, 6 + 0xFFFF, got);
        if (got < 4) {
            f.position = std::max(f.position, f.source.where.size);
            break;
        }
        if (p[0] || p[1] || p[2] != 1) {  // between packets: look for the next one
            ++f.position;
            continue;
        }
        if (p[3] == 0xB9) {  // the end of the program stream
            f.position = f.source.where.size;
            break;
        }
        if (p[3] == 0xBA) {
            f.position += got >= 14 ? 14u + (p[13] & 7u) : got;
            continue;
        }
        const std::uint32_t length = got >= 6 ? 6u + (std::uint32_t{p[4]} << 8 | p[5]) : got;
        if (p[3] < 0xBA || length > got) {
            f.position += p[3] < 0xBA ? 4u : got;
            continue;
        }
        const bool video = p[3] == 0xE0, pcm = p[3] == 0xBD;
        if ((video || pcm) && length >= 9u + (pcm ? 4u : 0u) + p[8]) {
            const std::uint8_t *data = p + 9 + p[8];
            std::uint32_t bytes = length - 9 - p[8];
            if (video) {
                if (!force && f.waiting() + bytes > kVideoRing) break;
                if (f.used > (1u << 20)) {
                    f.video.erase(f.video.begin(), f.video.begin() + static_cast<std::ptrdiff_t>(f.used));
                    f.used = 0;
                }
                f.video.insert(f.video.end(), data, data + bytes);
            } else if (sound) {
                data += 4;  // FF A0 00 00: which sound stream
                bytes -= 4;
                if (!f.sound.empty() || !give_sound(sound, data, bytes)) {
                    if (!force) break;
                    f.sound.insert(f.sound.end(), data, data + bytes);
                }
                f.sound_bytes += bytes;
            }
        }
        f.position += length;
    }
    return f.position - start;
}

// The game's own decoder takes 7 to 18 ms of the console's time for a picture, and the film's sound starts behind the first one. This is that time
// in microseconds, for one picture of `size` bytes with `zeros` padding at its end, as a sum over what is in the picture: fitted to 882 calls of
// the game's decoder in 17 films (PS2_NATIVE=film=compare). 98 of 100 are within 0.55 ms, a film's first call within 0.3 ms. What a call takes
// however many pictures it decodes (the colours of the shown one) is shown_time().
double decode_time(const Film &f, std::size_t size, std::uint32_t zeros) {
    const sd2film::Mpeg2::Work &w = f.decoder.work();
    if (!w.slices) return 0.0;
    return 0.026 * static_cast<double>(size - zeros) + 0.327 * w.coded - 2.080 * w.skipped + 1.217 * w.intra - 0.069 * w.blocks + 4.474 * w.predictions + 1.358 * w.halves +
           1.384 * w.quarters + 0.338 * f.padding;
}
double shown_time(const Film &f) { return 664.0 + 4.456 * (f.decoder.width() / 16) * (f.decoder.height() / 16); }

// The next picture to show is in the decoder: true. False: the film has no more.
// `micros`: what the game's own decoder takes for it, see decode_time(); 0 when there is none.
bool next_picture(std::uint32_t sound, double &micros) {
    Film &f = g_film;
    micros = 0.0;
    const fp::HostFloats host;
    for (;;) {
        const std::uint8_t *data = f.video.data() + f.used;
        std::size_t size = sd2film::Mpeg2::picture_end(data, f.waiting(), f.scan);
        if (!size) {
            if (pump(sound, kChunk, false) || pump(sound, kChunk, true)) continue;
            size = f.waiting();  // the file is over: what is there is the last picture
        }
        const auto result = size ? f.decoder.decode(data, size) : sd2film::Mpeg2::Result::end;
        std::uint32_t zeros = 0;
        while (zeros < size && !data[size - 1 - zeros]) ++zeros;
        micros += decode_time(f, size, zeros);
        f.padding = zeros;
        f.used += size;
        f.scan = 0;
        // The game's decoder takes its data from the ring in blocks of 0x1000 bytes, whole ones: more of the file may be needed for that.
        f.taken = (f.taken + static_cast<std::uint32_t>(size)) % kBlock;
        while (f.taken && f.waiting() < kBlock - f.taken && (pump(sound, kChunk, false) || pump(sound, kChunk, true))) {}
        if (result == sd2film::Mpeg2::Result::shown) {
            micros += shown_time(f);
            return true;
        }
        if (result == sd2film::Mpeg2::Result::end) {
            f.ended = f.reached = true;
            micros += shown_time(f);
            return f.decoder.flush();
        }
    }
}

void close_film() {
    Film &f = g_film;
    if (!f.open) return;
    ++g_total.films;
    g_total.errors += f.decoder.errors();
    g_total.sound_bytes += f.sound_bytes;
    std::fprintf(stderr, "[film] frame %llu: %s closed after %u pictures%s, %.2f ms a picture (most %.2f)%s%s\n", static_cast<unsigned long long>(frames_run()), f.name.c_str(), f.given,
                 f.reached ? ", to its end" : "", f.given ? static_cast<double>(f.micros) / f.given / 1000.0 : 0.0, static_cast<double>(f.most) / 1000.0,
                 f.decoder.errors() ? ", damaged: " : "", f.decoder.error().c_str());
    f.source.close();
    f = Film{};
}

bool open_film(const std::string &name) {
    close_film();
    sd2files::Found where;
    if (!sd2files::find(name, where) || !g_film.source.open(where)) return false;
    g_film.open = true;
    g_film.name = name;
    std::fprintf(stderr, "[film] frame %llu: %s, %u bytes, from %s\n", static_cast<unsigned long long>(frames_run()), name.c_str(), where.size,
                 g_film.source.file && !where.start ? "the folder" : "the disc image");
    return true;
}

std::string text(std::uint32_t at) {
    std::string s;
    while (s.size() < 255) {
        const char ch = static_cast<char>(ld8(at + static_cast<std::uint32_t>(s.size())));
        if (!ch) break;
        s += ch;
    }
    return s;
}

// ---- the hooks ----
// A film the game's own code opened (the group was off then, or a state says so) stays with that code: nothing is open here.

bool native_now() { return g_film.open && !g_compare; }

// The console's time a call of the game's player would take. It has to pass in the pieces the machine runs in, so that vertical blanks, the sound
// and the other threads get theirs meanwhile: until it is over the hook "returns" to its own address, where pass_time() takes the next piece.
struct Busy {
    std::uint32_t hook = 0;    // 0: nothing is waited for
    std::uint32_t caller = 0;  // where the call returns to in the end
    std::uint64_t until = 0;   // in cycles, ps2::now()
} g_busy;

bool pass_time(Cpu &c) {
    const std::uint64_t t = now();
    if (t >= g_busy.until) {
        c.r[31].sd[0] = static_cast<std::int32_t>(g_busy.caller);
        g_busy = {};
        return true;
    }
    c.r[31].sd[0] = static_cast<std::int32_t>(g_busy.hook);
    c.budget -= static_cast<std::int32_t>(std::min<std::uint64_t>(g_busy.until - t, static_cast<std::uint64_t>(std::max(c.budget, 0)) + 1u));
    return true;
}
// The first line of every hook that takes time.
bool resumes(std::uint32_t hook) { return g_busy.hook == hook; }
bool take_time(Cpu &c, std::uint32_t hook, double micros) {
    if (g_read_micros <= 0.0 || micros <= 0.0) return true;
    g_busy = {hook, c.r[31].w[0], now() + static_cast<std::uint64_t>(micros * 294.912)};
    return pass_time(c);
}

// The time the game's own player waits for the disc: it reads the file in pieces of 0x4000 bytes, each a sceCdStRead that takes 2 ms here
// (runtime/src/iop/cdvdfsv.cpp, delay(8)) plus the call itself, 2.4 ms as measured. The first piece that is read while a picture is decoded
// costs next to nothing, the decoder chip goes on meanwhile; the ones after it do. Without it a film starts 2 pictures sooner, and the frames after it are others.
// PS2_NATIVE_FILM_READ_US=<microseconds> for tests; 0: no waiting.
double disc_time(std::uint32_t from) {
    const std::uint32_t reads = (g_film.position + kChunk - 1) / kChunk - (from + kChunk - 1) / kChunk;
    return std::min<std::uint32_t>(reads, 64) * g_read_micros;
}

void answer(Cpu &c, std::int32_t v) { c.r[2].sd[0] = v; }

bool g_own_open = true;  // PS2_NATIVE_FILM_OPEN=0, for tests: without the game's own Open

bool stream_open(Cpu &c) {
    const std::uint32_t object = c.r[4].w[0], name_at = c.r[5].w[0];
    if (!g_play.empty() && g_play.size() < 0x32)  // the caller's buffer
        for (std::uint32_t i = 0; i <= g_play.size(); ++i) st8(name_at + i, i < g_play.size() ? static_cast<std::uint8_t>(g_play[i]) : 0);
    const std::string name = text(name_at);
    if (!open_film(name) || g_compare) return false;
    // The game's own Open runs: it looks the file up, allocates its stream buffer (0x28010 bytes) and starts the drive's stream, which
    // cd_stream() answers. The buffer is not used, but without it every later allocation of the game would land at another address.
    if (!c.r[6].w[0] && g_own_open) return false;
    // what the game's Open leaves in its object: the name, the first sector and size; no buffers of its own
    for (std::uint32_t i = 0; i <= name.size(); ++i) st8(object + i, i < name.size() ? static_cast<std::uint8_t>(name[i]) : 0);
    st32(object + 0x100, 0);
    st32(object + 0x104, g_film.source.where.size);
    st32(object + 0x108, g_film.source.where.lba);
    st32(object + 0x12C, 0);
    st32(object + 0x130, 0);
    answer(c, 1);
    return true;
}

bool stream_rewind(Cpu &c) {
    if (!g_film.open) return false;
    g_film.position = 0;
    g_film.sound.clear();
    g_film.rewind_decoder();
    if (g_compare) return false;
    answer(c, 1);
    return true;
}

bool stream_close(Cpu &c) {
    const bool native = native_now();
    if (native && ld32(c.r[4].w[0] + 0x12C)) return false;  // the game's Close stops the stream (cd_stream() closes the film) and frees the buffer
    close_film();
    if (!native) return false;
    answer(c, 1);
    return true;
}

// libcdvd's stream call, for sceCdStInit (5), StStart (1), StSeek (9), StStop (3): the drive has nothing to do for a film that is read here.
bool cd_stream(Cpu &c) {
    if (resumes(kStream)) return pass_time(c);
    if (!native_now()) return false;
    const std::uint32_t what = c.r[7].w[0];
    // The call to the drive's module and back. The first one of a film takes 0.24 ms for the three films at the start (whose names the game writes
    // "AppStart", the attract film's "Appstart") and 0.50 ms for all others: measured, the reason is not known.
    const double micros = what == 1 ? 504.0 : g_film.name.compare(0, 8, "AppStart") == 0 ? 238.0 : 502.0;
    if (what == 3) close_film();
    answer(c, 1);
    return take_time(c, kStream, micros);
}

bool demux_pump(Cpu &c) {
    if (resumes(kPump)) return pass_time(c);
    if (!native_now()) return false;
    const std::uint32_t from = g_film.position;
    answer(c, static_cast<std::int32_t>(pump(ld32(c.r[4].w[0] + 0x20), kChunk, false)));
    return take_time(c, kPump, disc_time(from) + 9.7);  // 9.7: a turn of the game's loop that found nothing to do
}

struct Expected {
    bool on = false, picture = false;
    std::int32_t answer = 0;
    std::uint32_t mpeg = 0, buffer = 0;
    std::vector<std::uint8_t> pixels;
} g_expected;

std::uint32_t picture_size() { return static_cast<std::uint32_t>(g_film.decoder.width() * g_film.decoder.height() * 4); }

// The decoder object: +4 libmpeg's (width, height, picture number at +0, +4, +8), +8 the picture pool, +0xC why it stopped, +0x14 the player,
// whose +0x50 is the demultiplexer. The pool: +0 its entries (0x20 bytes each: the picture's address first, its number at +0x1C), +8 the next
// entry to fill, +0xC how many are full, +0x14 the one that was filled last.
bool decoder_next(Cpu &c) {
    if (resumes(kNext)) return pass_time(c);
    if (!g_film.open) return false;
    Film &f = g_film;
    const std::uint32_t object = c.r[4].w[0], mpeg = ld32(object + 4), pool = ld32(object + 8);
    double micros = 0.0;
    if (g_compare) {
        g_expected.on = true;
        g_expected.mpeg = mpeg;
        g_expected.buffer = ld32(ld32(pool) + ld32(pool + 8) * 0x20u);
        g_expected.answer = f.ended ? 3 : ld32(object + 0xC) == 1u ? -1 : 1;
        g_expected.picture = g_expected.answer == 1 && next_picture(0, micros);
        if (g_expected.picture) {
            ++f.shown;
            ++f.given;
            g_expected.pixels.resize(picture_size());
            f.decoder.rgba_columns(g_expected.pixels.data());
        }
        return false;
    }
    if (f.ended) {
        f.rewind_decoder();
        st32(mpeg + 8, 0);
        st32(object + 0xC, 3);
        answer(c, 3);
        return true;
    }
    if (ld32(object + 0xC) == 1u) {
        answer(c, -1);
        return true;
    }
    const std::uint32_t entry = ld32(pool) + ld32(pool + 8) * 0x20u, buffer = ld32(entry);
    st32(pool + 0x14, ld32(pool + 8));
    st32(pool + 8, 0);
    st32(pool + 0xC, ld32(pool + 0xC) + 1u);
    st32(0x10000810u, 0x83);  // timer 1 counts lines from here: the game fills its rings until 500 have passed
    st32(0x10000800u, 0);
    const auto begin = std::chrono::steady_clock::now();
    const std::uint32_t from = f.position;
    if (next_picture(ld32(ld32(ld32(object + 0x14) + 0x50) + 0x20), micros)) {
        const std::uint32_t size = picture_size();
        std::uint8_t *out = size <= kPictureBytes ? guest(buffer, size) : nullptr;
        if (out) f.decoder.rgba_columns(out);
        st32(mpeg, static_cast<std::uint32_t>(f.decoder.width()));
        st32(mpeg + 4, static_cast<std::uint32_t>(f.decoder.height()));
        st32(mpeg + 8, f.shown++);
        ++f.given;
        ++g_total.pictures;
    }
    st32(entry + 0x1C, ld32(mpeg + 8));
    const auto spent = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count());
    f.micros += spent;
    f.most = std::max(f.most, spent);
    g_total.micros += spent;
    g_total.most = std::max(g_total.most, spent);
    answer(c, 1);
    return take_time(c, kNext, micros + std::max(0.0, disc_time(from) - g_read_micros) * 0.88);
}

bool decoder_next_returns(Cpu &c) {
    if (!g_compare || !g_expected.on) return false;
    g_expected.on = false;
    Film &f = g_film;
    const auto say = [&](const char *what, int a, int b) {
        static int said = 0;
        if (said++ < 40) std::fprintf(stderr, "[film] compare: %s, picture %u: %s: the game's player %d, the native one %d\n", f.name.c_str(), f.shown, what, a, b);
    };
    const std::int32_t got = static_cast<std::int32_t>(c.r[2].w[0]);
    if (got != g_expected.answer) {
        ++g_total.answers;
        say("the answer", got, g_expected.answer);
    }
    if (!g_expected.picture) return false;
    ++g_total.compared;
    if (static_cast<int>(ld32(g_expected.mpeg)) != f.decoder.width() || static_cast<int>(ld32(g_expected.mpeg + 4)) != f.decoder.height()) {
        say("the width", static_cast<int>(ld32(g_expected.mpeg)), f.decoder.width());
        return false;
    }
    if (ld32(g_expected.mpeg + 8) != f.shown - 1) say("the picture number", static_cast<int>(ld32(g_expected.mpeg + 8)), static_cast<int>(f.shown) - 1);
    const std::vector<std::uint8_t> &mine = g_expected.pixels;
    const std::uint8_t *theirs = guest(g_expected.buffer, mine.size());
    if (!theirs) return false;
    g_total.bytes += mine.size();
    if (!std::memcmp(theirs, mine.data(), mine.size())) {
        ++g_total.same;
        return false;
    }
    int largest = 0;
    std::uint64_t bad = 0;
    for (std::size_t i = 0; i < mine.size(); ++i) {
        const int d = std::abs(int{theirs[i]} - int{mine[i]});
        bad += d != 0;
        g_total.sum += static_cast<std::uint64_t>(d);
        largest = std::max(largest, d);
    }
    g_total.different_bytes += bad;
    g_total.largest = std::max(g_total.largest, largest);
    say("pixels differ (bytes, largest difference)", static_cast<int>(bad), largest);
    return false;
}

bool audio_send(Cpu &c) {
    if (resumes(kSend)) return pass_time(c);
    if (!native_now()) return false;
    const std::int32_t bytes = static_cast<std::int32_t>(c.r[7].w[0]);
    if (bytes <= 0) {
        answer(c, 0);
        return true;
    }
    const std::uint32_t to = iop::phys(c.r[5].w[0]);
    const std::uint8_t *from = guest(c.r[6].w[0], static_cast<std::uint32_t>(bytes));
    if (!from || to >= iop::kRamSize || static_cast<std::uint32_t>(bytes) > iop::kRamSize - to) return false;
    std::memcpy(iop::ram_ptr(to), from, static_cast<std::size_t>(bytes));
    g_total.sent += static_cast<std::uint64_t>(bytes);
    answer(c, bytes);
    return take_time(c, kSend, 0.9 + 0.00678 * bytes);  // the game waits for the transfer
}

bool mpeg_init(Cpu &) { return native_now(); }

bool mpeg_reset(Cpu &c) {
    if (!native_now()) return false;
    g_film.rewind_decoder();
    st32(c.r[4].w[0] + 8, 0);
    return true;
}

// ---- save states ----

constexpr std::uint32_t kStateVersion = 2;  // 1: without `padding` and what follows it

struct Fixed {
    std::uint32_t version, position, shown, ended, name, video, sound, padding, taken, busy_hook, busy_caller, busy_cycles;
};

void state_save(std::vector<std::uint8_t> &out) {
    if (!native_now()) return;
    const Film &f = g_film;
    const Fixed h{kStateVersion, f.position, f.shown, f.ended, static_cast<std::uint32_t>(f.name.size()), static_cast<std::uint32_t>(f.waiting()), static_cast<std::uint32_t>(f.sound.size()), f.padding, f.taken, g_busy.hook, g_busy.caller,
                  static_cast<std::uint32_t>(g_busy.hook && g_busy.until > now() ? g_busy.until - now() : 0)};
    const auto *p = reinterpret_cast<const std::uint8_t *>(&h);
    out.insert(out.end(), p, p + sizeof h);
    out.insert(out.end(), f.name.begin(), f.name.end());
    out.insert(out.end(), f.video.begin() + static_cast<std::ptrdiff_t>(f.used), f.video.end());
    out.insert(out.end(), f.sound.begin(), f.sound.end());
    f.decoder.save(out);
}

bool state_read(const std::uint8_t *data, std::size_t size) {
    Fixed h{};
    constexpr std::size_t kFirst = offsetof(Fixed, padding);
    if (size < sizeof h) return false;
    std::memcpy(&h, data, kFirst);
    const std::size_t head = h.version == 1 ? kFirst : sizeof h;
    std::memcpy(&h, data, head);
    data += head;
    size -= head;
    if (h.version < 1 || h.version > kStateVersion || std::uint64_t{h.name} + h.video + h.sound > size) return false;
    if (!open_film(std::string(reinterpret_cast<const char *>(data), h.name))) return false;
    data += h.name;
    g_film.video.assign(data, data + h.video);
    data += h.video;
    g_film.sound.assign(data, data + h.sound);
    data += h.sound;
    g_film.position = h.position;
    g_film.shown = h.shown;
    g_film.ended = h.ended != 0;
    g_film.padding = h.padding;
    g_film.taken = h.taken;
    if (h.busy_hook) g_busy = {h.busy_hook, h.busy_caller, now() + h.busy_cycles};
    return g_film.decoder.load(data, size - h.name - h.video - h.sound);
}

void state_load(const std::uint8_t *data, std::size_t size) {
    close_film();
    g_busy = {};
    if (!size) return;  // no film was playing, or the game's own player has it
    // The film's bytes and pictures are only here, so it goes on natively, also in a run that was started without this group.
    if (!native::activate("film")) std::fprintf(stderr, "[film] WARNING: this state was saved while a film played natively, and this run cannot do that: the film will not go on\n");
    else if (g_compare = false; !state_read(data, size)) std::fprintf(stderr, "[film] the film in this state cannot be read: it ends here\n");
}

// Run-ahead: a prediction may go through several pictures.
Film g_checkpoint;
Busy g_checkpoint_busy;
void state_checkpoint(bool save) {
    (save ? g_checkpoint_busy : g_busy) = save ? g_busy : g_checkpoint_busy;
    Film &from = save ? g_film : g_checkpoint, &to = save ? g_checkpoint : g_film;
    std::FILE *file = g_film.source.file;  // the file stays open while the prediction runs; reads always say where
    const bool closed = !save && from.open && !to.open;
    to = from;
    if (!save) to.source.file = closed ? nullptr : file;
    if (closed && !to.source.where.path.empty()) to.source.file = os::open(to.source.where.path, "rb");
}

// ---- start ----

void report() {
    close_film();
    if (g_compare)
        std::fprintf(stderr,
                     "[film] compare: %llu films, %llu pictures compared, %llu identical; %llu of %llu bytes differ, by %d at the most, mean difference %.6f; %llu other answers; %llu decoding errors\n",
                     static_cast<unsigned long long>(g_total.films), static_cast<unsigned long long>(g_total.compared), static_cast<unsigned long long>(g_total.same),
                     static_cast<unsigned long long>(g_total.different_bytes), static_cast<unsigned long long>(g_total.bytes), g_total.largest,
                     g_total.bytes ? static_cast<double>(g_total.sum) / static_cast<double>(g_total.bytes) : 0.0, static_cast<unsigned long long>(g_total.answers),
                     static_cast<unsigned long long>(g_total.errors));
    else
        std::fprintf(stderr, "[film] native films: %llu films, %llu pictures, %.2f ms each (most %.2f), %llu bytes of sound, %llu sent to the driver, %llu decoding errors\n",
                     static_cast<unsigned long long>(g_total.films), static_cast<unsigned long long>(g_total.pictures),
                     g_total.pictures ? static_cast<double>(g_total.micros) / static_cast<double>(g_total.pictures) / 1000.0 : 0.0, static_cast<double>(g_total.most) / 1000.0,
                     static_cast<unsigned long long>(g_total.sound_bytes), static_cast<unsigned long long>(g_total.sent), static_cast<unsigned long long>(g_total.errors));
}

bool start(const std::string &mode) {
    g_compare = mode == "compare";
    if (!mode.empty() && !g_compare) {
        std::fprintf(stderr, "[film] PS2_NATIVE=film=%s is not a mode (compare is)\n", mode.c_str());
        return false;
    }
    g_play = os::env("PS2_NATIVE_FILM_PLAY");
    g_own_open = os::env("PS2_NATIVE_FILM_OPEN") != "0";
    const std::string read = os::env("PS2_NATIVE_FILM_READ_US");
    g_read_micros = read.empty() ? 2428.0 : std::atof(read.c_str());
    static bool reporting = false;
    if (!reporting) {
        reporting = true;
        os::at_exit(report);
    }
    return true;
}

// The player (PSXMediaControl, PSXMpegVideo) as the disc has it; the 16:9 patch does not touch it.
constexpr native::Check kChecks[] = {
    {0x001BEC00u, 0x00000E20u, 0x214F7DC30F8FBE7Eull},
    {0x001C4CE0u, 0x000027B0u, 0xC03BB9B71CDBC1E5ull},
};

constexpr native::Hook kHooks[] = {
    {0x001C4D10u, stream_open, "PSXMpegStream::Open"},
    {0x001C4FC0u, stream_rewind, "PSXMpegStream::Rewind"},
    {0x001C5030u, stream_close, "PSXMpegStream::Close"},
    {0x001C5650u, demux_pump, "PSXMpegDemux::Pump"},
    {0x001C6580u, decoder_next, "PSXMpegDecoder::NextPicture"},
    {0x001C666Cu, decoder_next_returns, "PSXMpegDecoder::NextPicture.returns"},
    {0x001C7410u, audio_send, "PSXMpegAudio::Send"},
    {0x003A90C0u, cd_stream, "sceCdSt*"},
    {0x0038A0C8u, mpeg_init, "sceMpegInit"},
    {0x0038A4E0u, mpeg_reset, "sceMpegReset"},
};

constexpr native::Group kGroup = {"film", "Splashdown: Rides Gone Wild, SLUS-20686", true, kChecks, std::size(kChecks), kHooks, std::size(kHooks), start};
const native::Register g_register(kGroup);

constexpr native::StateHooks kState = {"film", state_save, state_load, state_checkpoint};
struct RegisterState {
    RegisterState() { native::add_state(kState); }
} g_register_state;

}
