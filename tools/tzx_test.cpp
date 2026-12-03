// PC tests for src/tape_gen.cpp (TAP/TZX -> pulse stream).
//
//   g++ -O2 -std=c++17 -D_GLIBCXX_DEBUG -Isrc tools/tzx_test.cpp src/tape_gen.cpp src/tap_decoder.cpp -o tzx_test
//   tzx_test                   run all tests
//   tzx_test file.tzx          list blocks and decode the standard-speed data in a real file
//
// Most tests encode the same signal with different TZX block types and check
// that the generated pulse trains are identical.

#include <cstdio>
#include <cstring>
#include <functional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "tap_decoder.h"
#include "tape_gen.h"

using Bytes = std::vector<uint8_t>;
using Pulses = std::vector<std::pair<bool, uint64_t>>;  // (level, T-states), adjacent levels merged

struct MemSource : TapeSource {
    Bytes data;
    explicit MemSource(Bytes d) : data(std::move(d)) {}
    uint32_t size() override { return (uint32_t)data.size(); }
    uint32_t read(uint32_t pos, uint8_t* buf, uint32_t n) override {
        if (pos >= data.size()) return 0;
        if (pos + n > data.size()) n = (uint32_t)data.size() - pos;
        memcpy(buf, &data[pos], n);
        return n;
    }
};

// --- file builders ---

void w8(Bytes& b, uint32_t v) { b.push_back((uint8_t)v); }
void w16(Bytes& b, uint32_t v) { w8(b, v); w8(b, v >> 8); }
void w24(Bytes& b, uint32_t v) { w16(b, v); w8(b, v >> 16); }
void w32(Bytes& b, uint32_t v) { w16(b, v); w16(b, v >> 16); }
void add(Bytes& b, const Bytes& more) { b.insert(b.end(), more.begin(), more.end()); }

Bytes tzx() {
    Bytes b = {'Z', 'X', 'T', 'a', 'p', 'e', '!', 0x1A, 1, 20};
    return b;
}

// flag + random data + checksum, like a ROM SAVE block
Bytes romBlock(uint8_t flag, size_t len, uint32_t seed) {
    std::mt19937 rng(seed);
    Bytes b = {flag};
    uint8_t x = flag;
    for (size_t i = 0; i < len; i++) {
        b.push_back((uint8_t)rng());
        x ^= b.back();
    }
    b.push_back(x);
    return b;
}

Bytes romHeader(const char* name) {
    Bytes b = {0x00, 0x00};  // flag, type Program
    for (int i = 0; i < 10; i++) b.push_back(i < (int)strlen(name) ? name[i] : ' ');
    for (int i = 0; i < 6; i++) b.push_back(0x10 + i);
    uint8_t x = 0;
    for (uint8_t v : b) x ^= v;
    b.push_back(x);
    return b;
}

Bytes tapFile(const std::vector<Bytes>& blocks) {
    Bytes f;
    for (auto& d : blocks) {
        w16(f, d.size());
        add(f, d);
    }
    return f;
}

Bytes b10(const Bytes& d, uint16_t pause = 1000) {
    Bytes b = {0x10};
    w16(b, pause);
    w16(b, d.size());
    add(b, d);
    return b;
}

Bytes b11(const Bytes& d, uint16_t pilot, uint16_t s1, uint16_t s2, uint16_t zero, uint16_t one, uint16_t pilots,
          uint8_t used, uint16_t pause) {
    Bytes b = {0x11};
    w16(b, pilot); w16(b, s1); w16(b, s2); w16(b, zero); w16(b, one); w16(b, pilots);
    w8(b, used); w16(b, pause); w24(b, d.size());
    add(b, d);
    return b;
}

Bytes b12(uint16_t len, uint16_t count) {
    Bytes b = {0x12};
    w16(b, len);
    w16(b, count);
    return b;
}

Bytes b13(const std::vector<uint16_t>& p) {
    Bytes b = {0x13, (uint8_t)p.size()};
    for (auto v : p) w16(b, v);
    return b;
}

Bytes b14(const Bytes& d, uint16_t zero, uint16_t one, uint8_t used, uint16_t pause) {
    Bytes b = {0x14};
    w16(b, zero); w16(b, one); w8(b, used); w16(b, pause); w24(b, d.size());
    add(b, d);
    return b;
}

Bytes b20(uint16_t pause) {
    Bytes b = {0x20};
    w16(b, pause);
    return b;
}

Bytes text(uint8_t id, const char* s) {
    Bytes b = {id, (uint8_t)strlen(s)};
    b.insert(b.end(), s, s + strlen(s));
    return b;
}

// Generalized data block that reproduces a ROM-timed block exactly.
Bytes b19rom(const Bytes& d, uint16_t pause) {
    Bytes body;
    uint32_t pilots = d[0] < 0x80 ? 8063 : 3223;
    w16(body, pause);
    w32(body, 2);  // TOTP: two pilot/sync runs
    w8(body, 2);   // NPP
    w8(body, 2);   // ASP
    w32(body, d.size() * 8);  // TOTD
    w8(body, 2);   // NPD
    w8(body, 2);   // ASD
    // pilot/sync symbols: 0 = one pilot pulse, 1 = the two sync pulses
    w8(body, 0); w16(body, 2168); w16(body, 0);
    w8(body, 0); w16(body, 667); w16(body, 735);
    // pilot/sync stream
    w8(body, 0); w16(body, pilots);
    w8(body, 1); w16(body, 1);
    // data symbols: 0 and 1 bits
    w8(body, 0); w16(body, 855); w16(body, 855);
    w8(body, 0); w16(body, 1710); w16(body, 1710);
    add(body, d);  // 1 bit per symbol, MSB first = the bytes themselves
    Bytes b = {0x19};
    w32(b, body.size());
    add(b, body);
    return b;
}

// --- running the generator ---

std::vector<uint32_t> render(const Bytes& file, GenOptions opt = {}, int startBlock = 0, TapeGen* keep = nullptr) {
    MemSource src(file);
    TapeGen local;
    TapeGen& gen = keep ? *keep : local;
    std::vector<uint32_t> words;
    if (!gen.load(src)) return words;
    gen.start(startBlock, opt);
    uint32_t buf[64];
    while (!gen.done()) {
        uint32_t n = gen.generate(buf, 64);
        words.insert(words.end(), buf, buf + n);
    }
    return words;
}

Pulses signal(const std::vector<uint32_t>& words) {
    Pulses p;
    for (uint32_t w : words) {
        if (tapeword::isMarker(w)) continue;
        bool lvl = tapeword::level(w);
        uint64_t t = tapeword::duration(w);
        if (!p.empty() && p.back().first == lvl) p.back().second += t;
        else p.push_back({lvl, t});
    }
    return p;
}

std::vector<uint8_t> markerTypes(const std::vector<uint32_t>& words) {
    std::vector<uint8_t> m;
    for (uint32_t w : words)
        if (tapeword::isMarker(w) && tapeword::type(w) != tapeword::POS) m.push_back(tapeword::type(w));
    return m;
}

// Decode a rendered pulse stream with the recorder's decoder (50 kHz, 8-bit).
std::vector<Bytes> decode(const std::vector<uint32_t>& words) {
    struct Sink : TapDecoder::Sink {
        std::vector<Bytes> blocks;
        void blockStart() override { blocks.push_back({}); }
        void blockByte(uint8_t b) override { blocks.back().push_back(b); }
        void blockEnd(bool) override {}
    } sink;
    TapDecoder dec(50000, sink);
    double carry = 0;
    for (auto& [lvl, t] : signal(words)) {
        double samples = t / 70.0 + carry;
        long n = (long)samples;
        carry = samples - n;
        for (long i = 0; i < n; i++) dec.feed(lvl ? 200 : 40);
    }
    for (int i = 0; i < 1000; i++) dec.feed(40);
    return sink.blocks;
}

// --- tests ---

int failures = 0;

void check(const char* name, bool ok, const std::string& detail = "") {
    printf("%-52s %s\n", name, ok ? "PASS" : "FAIL");
    if (!ok) {
        failures++;
        if (!detail.empty()) printf("    %s\n", detail.c_str());
    }
}

std::string diff(const Pulses& a, const Pulses& b) {
    size_t i = 0;
    while (i < a.size() && i < b.size() && a[i] == b[i]) i++;
    char s[160];
    snprintf(s, sizeof s, "sizes %zu vs %zu, first difference at pulse %zu: %s", a.size(), b.size(), i,
             i < a.size() && i < b.size()
                 ? (std::to_string(a[i].first) + "/" + std::to_string(a[i].second) + " vs " +
                    std::to_string(b[i].first) + "/" + std::to_string(b[i].second)).c_str()
                 : "one ends early");
    return s;
}

void same(const char* name, const Bytes& a, const Bytes& b, GenOptions opt = {}) {
    Pulses pa = signal(render(a, opt)), pb = signal(render(b, opt));
    check(name, pa == pb && !pa.empty(), pa == pb ? "empty signal" : diff(pa, pb));
}

int runTests() {
    Bytes hdr = romHeader("boulder");
    Bytes data = romBlock(0xFF, 6912, 1);
    Bytes small = romBlock(0xFF, 300, 2);

    // Reference: TZX standard blocks.
    Bytes ref = tzx();
    add(ref, b10(hdr));
    add(ref, b10(data));

    same("TAP == TZX standard blocks (0x10)", tapFile({hdr, data}), ref);

    {
        Bytes t = tzx();
        add(t, b11(hdr, 2168, 667, 735, 855, 1710, 8063, 8, 1000));
        add(t, b11(data, 2168, 667, 735, 855, 1710, 3223, 8, 1000));
        same("turbo 0x11 with ROM timings == 0x10", t, ref);
    }
    {
        Bytes t = tzx();
        add(t, b12(2168, 8063));
        add(t, b13({667, 735}));
        add(t, b14(hdr, 855, 1710, 8, 1000));
        add(t, b12(2168, 3223));
        add(t, b13({667, 735}));
        add(t, b14(data, 855, 1710, 8, 1000));
        same("tone 0x12 + pulses 0x13 + pure data 0x14 == 0x10", t, ref);
    }
    {
        Bytes t = tzx();
        add(t, b19rom(hdr, 1000));
        add(t, b19rom(data, 1000));
        same("generalized data 0x19 with ROM symbols == 0x10", t, ref);
    }
    {
        // Info, group and unknown (length-prefixed) blocks don't change the signal.
        Bytes t = tzx();
        add(t, text(0x30, "A description"));
        add(t, text(0x21, "Group"));
        add(t, b10(hdr));
        Bytes arch = {0x32};
        w16(arch, 3);
        add(arch, {1, 0, 0});
        add(t, arch);
        add(t, {0x22});
        Bytes unknown = {0x4B};
        w32(unknown, 5);
        add(unknown, {1, 2, 3, 4, 5});
        add(t, unknown);
        add(t, b10(data));
        same("info / group / unknown blocks are skipped", t, ref);
    }
    {
        Bytes a = tzx(), b = tzx();
        add(a, {0x24, 3, 0});
        add(a, b12(1000, 11));
        add(a, {0x25});
        add(a, b20(100));
        add(b, b12(1000, 33));
        add(b, b20(100));
        same("loop 0x24/0x25 x3 == tone x3", a, b);
    }
    {
        Bytes a = tzx(), b = tzx();
        add(a, {0x23, 2, 0});  // jump over the next block
        add(a, b12(1000, 50));
        add(a, b12(1500, 21));
        add(a, b20(100));
        add(b, b12(1500, 21));
        add(b, b20(100));
        same("jump 0x23 skips a block", a, b);
    }
    {
        // 0: call(+2, +2)  1: tone A  2: tone B  3: return
        // plays B, B, then continues after the call: A, B, (return with no call: continue)
        Bytes a = tzx(), b = tzx();
        Bytes call = {0x26};
        w16(call, 2);
        w16(call, 2);
        w16(call, 2);
        add(a, call);
        add(a, b12(1000, 11));
        add(a, b12(1500, 7));
        add(a, {0x27});
        add(a, b20(100));
        add(b, b12(1500, 7));
        add(b, b12(1500, 7));
        add(b, b12(1000, 11));
        add(b, b12(1500, 7));
        add(b, b20(100));
        same("call 0x26 / return 0x27", a, b);
    }
    {
        // CSW at 3.5 MHz: one sample = one T-state, so it must match a pulse list exactly.
        std::vector<uint16_t> pulses;
        for (int i = 0; i < 200; i++) pulses.push_back(2168);
        for (uint16_t p : {667, 735, 855, 855, 1710, 1710, 300, 9000}) pulses.push_back(p);
        Bytes rle;
        for (uint16_t p : pulses) {
            if (p < 256) w8(rle, p);
            else { w8(rle, 0); w32(rle, p); }
        }
        Bytes a = tzx(), b = tzx();
        Bytes csw = {0x18};
        w32(csw, 10 + rle.size());
        w16(csw, 100);       // pause
        w24(csw, 3500000);   // sample rate
        w8(csw, 1);          // RLE
        w32(csw, pulses.size());
        add(csw, rle);
        add(a, csw);
        add(b, b13(std::vector<uint16_t>(pulses.begin(), pulses.end())));
        add(b, b20(100));
        same("CSW 0x18 (RLE) == pulse list", a, b);
    }
    {
        // Direct recording: 8 samples high, 17 low, 3 high, 100 T-states each.
        Bytes a = tzx(), b = tzx();
        uint32_t bits = 0;  // 28 samples, MSB first
        std::vector<bool> s;
        for (int i = 0; i < 8; i++) s.push_back(true);
        for (int i = 0; i < 17; i++) s.push_back(false);
        for (int i = 0; i < 3; i++) s.push_back(true);
        Bytes samples((s.size() + 7) / 8, 0);
        for (size_t i = 0; i < s.size(); i++)
            if (s[i]) samples[i / 8] |= 0x80 >> (i % 8);
        (void)bits;
        Bytes d = {0x15};
        w16(d, 100);
        w16(d, 100);  // pause
        w8(d, s.size() % 8 ? s.size() % 8 : 8);
        w24(d, samples.size());
        add(d, samples);
        add(a, d);
        add(b, b13({800, 1700, 300}));
        add(b, b20(100));
        same("direct recording 0x15 == pulse list", a, b);
    }
    {
        // Turbo with odd used-bits: 3 bits of the last byte.
        Bytes a = tzx(), b = tzx();
        add(a, b14({0xA5, 0xE0}, 500, 1000, 3, 0));
        add(a, b20(100));
        std::vector<uint16_t> p;
        for (int bit : {1, 0, 1, 0, 0, 1, 0, 1, 1, 1, 1}) {
            p.push_back(bit ? 1000 : 500);
            p.push_back(bit ? 1000 : 500);
        }
        add(b, b13(p));
        add(b, b20(100));
        same("pure data 0x14 honours used bits in last byte", a, b);
    }
    {
        // Generalized symbol flags: force high / force low / keep level.
        Bytes body;
        w16(body, 0);
        w32(body, 0);  // no pilot
        w8(body, 0);
        w8(body, 0);
        w32(body, 3);  // 3 data symbols
        w8(body, 1);   // NPD
        w8(body, 4);   // ASD -> 2 bits per symbol
        w8(body, 0); w16(body, 1000);  // 0: edge
        w8(body, 1); w16(body, 1100);  // 1: keep level
        w8(body, 2); w16(body, 1200);  // 2: force low
        w8(body, 3); w16(body, 1300);  // 3: force high
        w8(body, 0b11000100);          // symbols 3, 0, 1
        Bytes a = tzx();
        Bytes g = {0x19};
        w32(g, body.size());
        add(g, body);
        add(a, g);
        Pulses p = signal(render(a));
        // lead-in low, then: force high 1300, edge -> low 1000, keep low 1100 (merged: low 2100)
        bool ok = p.size() >= 3 && p[1] == std::make_pair(true, (uint64_t)1300) &&
                  p[2] == std::make_pair(false, (uint64_t)2100);
        check("generalized data symbol level flags", ok);
    }
    {
        Bytes a = tzx();
        add(a, b10(small, 100));
        add(a, b20(0));
        add(a, b10(small, 100));
        add(a, {0x2A, 0, 0, 0, 0});
        auto m = markerTypes(render(a));
        std::vector<uint8_t> want = {tapeword::BLOCK, tapeword::BLOCK_END, tapeword::BLOCK, tapeword::BLOCK_END,
                                     tapeword::STOP,  tapeword::BLOCK,     tapeword::BLOCK_END, tapeword::BLOCK,
                                     tapeword::BLOCK_END, tapeword::STOP};
        check("stop blocks 0x20 (pause 0) and 0x2A emit STOP", m == want);
    }
    {
        GenOptions opt;
        opt.stopAfterData = true;
        auto m = markerTypes(render(tapFile({hdr, small}), opt));
        std::vector<uint8_t> want = {tapeword::BLOCK, tapeword::BLOCK_END, tapeword::BLOCK, tapeword::BLOCK_END,
                                     tapeword::STOP};
        check("'stop after data' stops after data, not header", m == want);
    }
    {
        GenOptions opt;
        opt.shortPilot = true;
        Pulses p = signal(render(tapFile({hdr}), opt));
        // lead-in + 3223 pilot + 2 sync + 19*16 data + pause
        check("short pilot setting shortens header pilot", p.size() == 1 + 3223 + 2 + 19 * 16 + 1,
              "pulses: " + std::to_string(p.size()));
    }
    {
        TapeGen gen;
        auto words = render(ref, {}, 1, &gen);
        auto blocks = decode(words);
        check("starting at block 2 skips the header", blocks.size() == 1 && blocks[0] == data);
    }
    {
        Bytes t = tzx();
        add(t, b10(hdr));
        add(t, b11(data, 2168, 667, 735, 855, 1710, 3223, 8, 1000));
        add(t, b19rom(small, 1000));
        auto blocks = decode(render(t));
        bool ok = blocks.size() == 3 && blocks[0] == hdr && blocks[1] == data && blocks[2] == small;
        check("decoder reads back 0x10 + 0x11 + 0x19 byte-for-byte", ok,
              "decoded " + std::to_string(blocks.size()) + " blocks");
    }
    {
        TapeGen gen;
        MemSource src(ref);
        gen.load(src);
        bool ok = gen.isTzx() && gen.blocks().size() == 2 && TapeGen::isHeader(gen.blocks()[0]) &&
                  !strcmp(gen.blocks()[0].name, "boulder   ") && gen.blocks()[1].length == data.size();
        check("index: header name and block lengths", ok);
    }
    {
        // Truncated and garbage files must not hang or crash.
        Bytes cut = ref;
        cut.resize(cut.size() / 2);
        bool ok = !render(cut).empty();
        Bytes garbage = tzx();
        std::mt19937 rng(5);
        for (int i = 0; i < 3000; i++) garbage.push_back((uint8_t)rng());
        render(garbage);
        Bytes selfJump = tzx();
        add(selfJump, {0x23, 0, 0});
        add(selfJump, b12(1000, 3));
        ok = ok && !render(selfJump).empty();
        check("truncated / garbage / self-jump files finish", ok);
    }
    return failures;
}

int listFile(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return printf("can't open %s\n", path), 1;
    Bytes data;
    int c;
    while ((c = fgetc(f)) != EOF) data.push_back((uint8_t)c);
    fclose(f);

    MemSource src(data);
    TapeGen gen;
    if (!gen.load(src)) return printf("not a TAP or TZX file\n"), 1;
    printf("%s: %s, %zu blocks\n", path, gen.isTzx() ? "TZX" : "TAP", gen.blocks().size());
    for (size_t i = 0; i < gen.blocks().size(); i++) {
        const TapBlock& b = gen.blocks()[i];
        printf("  %3zu  id %02X  len %6u  %s\n", i, b.id, b.length, TapeGen::isHeader(b) ? b.name : "");
    }
    auto words = render(data, {}, 0, &gen);
    auto pulses = signal(words);
    uint64_t total = 0;
    for (auto& p : pulses) total += p.second;
    printf("signal: %zu pulses, %.1f s, %u unsupported blocks\n", pulses.size(), total / 3.5e6,
           gen.skippedBlocks());
    auto blocks = decode(words);
    printf("standard-speed blocks decoded: %zu\n", blocks.size());
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 1) return listFile(argv[1]);
    int f = runTests();
    printf(f ? "\n%d FAILED\n" : "\nall passed\n", f);
    return f ? 1 : 0;
}
