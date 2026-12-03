#include "tap_player.h"

#include <FatFS.h>

#include "pins.h"
#include "settings.h"
#include "spsc_ring.h"
#include "tape_out.h"

namespace player {
namespace {

constexpr uint32_t CHUNK_T = tape_out::CLOCK_HZ / 100;  // long pulses go out in 10 ms pieces

// About 0.5 s of pulses even at turbo speeds, so screen redraws and flash
// reads on core 0 never starve the output.
SpscRing<uint32_t, 4096> ring;

// Shared between cores.
volatile bool startReq = false;
volatile bool stopReq = false;
volatile bool running = false;
volatile bool paused = false;
volatile bool tapeStop = false;  // the pause came from the tape itself
volatile bool eof = false;
volatile uint32_t consumed = 0;
volatile int32_t curBlock = -1;
volatile bool inBlock = false;   // between a block's first pulse and its last

// Core 0 only.
class FileSource : public TapeSource {
public:
    File file;
    uint32_t size() override { return file.size(); }
    uint32_t read(uint32_t pos, uint8_t* buf, uint32_t n) override {
        if (!file.seek(pos)) return 0;
        int got = file.read(buf, n);
        return got > 0 ? got : 0;
    }
};

FileSource source;
TapeGen gen;
bool isOpen = false;
bool finished = false;
String openPath;
uint32_t size = 0;

void fill() {
    uint32_t words[64];
    while (!eof && ring.space() >= 64) {
        uint32_t n = gen.generate(words, 64);
        ring.push(words, n);
        if (gen.done()) {
            __dmb();
            eof = true;
        }
    }
}

// --- core 1 engine ---

bool pushRaw(bool lvl, uint32_t tstates) {
    while (paused || !tape_out::canPush()) {
        if (stopReq) return false;
    }
    if (stopReq) return false;
    tape_out::push(lvl, tstates);
    return true;
}

bool nextWord(uint32_t& w) {
    for (;;) {
        if (ring.pop(w)) return true;
        if (stopReq) return false;
        // The producer may have pushed its last words just before setting eof.
        if (eof) return ring.pop(w);
    }
}

void runTape() {
    uint32_t w;
    while (nextWord(w)) {
        if (tapeword::isMarker(w)) {
            switch (tapeword::type(w)) {
                case tapeword::BLOCK:
                    curBlock = tapeword::arg(w);
                    inBlock = true;
                    break;
                case tapeword::BLOCK_END: inBlock = false; break;
                case tapeword::STOP:
                    tapeStop = true;
                    paused = true;
                    break;
                case tapeword::POS: consumed = tapeword::arg(w); break;
            }
            continue;
        }
        bool lvl = tapeword::level(w);
        for (uint32_t t = tapeword::duration(w); t;) {
            uint32_t chunk = t > CHUNK_T ? CHUNK_T : t;
            if (!pushRaw(lvl, chunk)) return;
            t -= chunk;
        }
    }
}

}  // namespace

bool scan(const char* path, std::vector<TapBlock>& out) {
    FileSource src;
    src.file = FatFS.open(path, "r");
    if (!src.file) return false;
    TapeGen g;
    bool ok = g.load(src);
    if (ok) out = g.blocks();
    src.file.close();
    return ok;
}

bool open(const char* path, int startBlock) {
    String p = path;  // path may point into openPath
    stop();
    source.file = FatFS.open(p, "r");
    if (!source.file) return false;
    if (!gen.load(source)) {
        source.file.close();
        return false;
    }
    openPath = p;
    size = source.size();

    GenOptions opt;
    opt.shortPilot = settings.shortPilot;
    opt.stopAfterData = settings.stopAfterData;
    opt.tapGapMs = blockGapMs();
    if (startBlock < 0 || startBlock >= (int)gen.blocks().size()) startBlock = 0;
    gen.start(startBlock, opt);

    ring.reset();
    eof = false;
    paused = false;
    tapeStop = false;
    stopReq = false;
    consumed = gen.blocks().empty() ? 0 : gen.blocks()[startBlock].offset;
    curBlock = -1;
    inBlock = false;
    finished = false;
    isOpen = true;
    fill();
    __dmb();
    startReq = true;
    return true;
}

bool seek(int block) {
    if (openPath.isEmpty()) return false;
    return open(openPath.c_str(), block);
}

void togglePause() {
    if (!isOpen) return;
    if (paused && inBlock) {
        // Part of this block has already been sent; the Spectrum would reject
        // the rest, so start the block again from its pilot tone.
        seek(curBlock);
        return;
    }
    tapeStop = false;
    paused = !paused;
}

void stop() {
    if (isOpen || running || startReq) {
        stopReq = true;
        while (startReq || running) tight_loop_contents();
        stopReq = false;
    }
    if (isOpen) source.file.close();
    isOpen = false;
    finished = false;
    paused = false;
    tapeStop = false;
    curBlock = -1;
}

void service() {
    if (!isOpen) return;
    fill();
    if (!startReq && !running) {  // engine reached the end of the tape
        source.file.close();
        isOpen = false;
        finished = true;
    }
}

bool busy() { return isOpen || running || startReq; }

State state() {
    if (isOpen) return paused ? State::Paused : State::Playing;
    return finished ? State::Done : State::Idle;
}

bool stoppedByTape() { return isOpen && paused && tapeStop; }
int currentBlock() { return curBlock; }
uint32_t bytesPlayed() { return consumed; }
uint32_t fileSize() { return size; }
uint32_t unsupportedBlocks() { return gen.skippedBlocks(); }
const std::vector<TapBlock>& blocks() { return gen.blocks(); }

String describe(const TapBlock& b) {
    static const char* const TYPES[] = {"Program", "Num array", "Chr array", "Bytes"};
    String name = String(b.name);
    name.trim();
    switch (b.id) {
        case 0x10:
        case 0x11: {
            String prefix = b.id == 0x11 ? "Turbo " : "";
            if (TapeGen::isHeader(b)) return prefix + (b.type < 4 ? TYPES[b.type] : "Header") + ": " + b.name;
            if (b.flag == 0xFF && b.length >= 2) return prefix + "Data " + String(b.length - 2) + " bytes";
            return prefix + "Block " + String(b.length) + " bytes";
        }
        case 0x12: return "Tone x" + String(b.length);
        case 0x13: return "Pulses x" + String(b.length);
        case 0x14: return "Pure data " + String(b.length) + " bytes";
        case 0x15: return "Direct recording";
        case 0x18: return b.type == 1 ? String("CSW recording") : String("CSW (zlib): skipped");
        case 0x19: return "Generalized data";
        case 0x20: return b.length ? "Pause " + String(b.length) + " ms" : String("Stop the tape");
        case 0x21: return "Group: " + name;
        case 0x22: return "Group end";
        case 0x23: return "Jump";
        case 0x24: return "Loop x" + String(b.length);
        case 0x25: return "Loop end";
        case 0x26: return "Call x" + String(b.length);
        case 0x27: return "Return";
        case 0x28: return "Select block";
        case 0x2A: return "Stop (48K)";
        case 0x2B: return "Set level";
        case 0x30: return "Text: " + name;
        case 0x31: return "Message: " + name;
        case 0x32: return "Archive info";
        case 0x33: return "Hardware info";
        case 0x35: return "Custom info";
        case 0x5A: return "Glue";
        default: {
            char s[16];
            snprintf(s, sizeof s, "Block %02X", b.id);
            return s;
        }
    }
}

void engineBegin() { tape_out::begin(PIN_TAPE_OUT); }

void engineLoop() {
    if (!startReq) return;
    running = true;
    __dmb();
    startReq = false;

    runTape();
    if (!stopReq) {
        // Let the final silence drain before parking the output.
        while (!tape_out::fifoEmpty() && !stopReq) tight_loop_contents();
    }
    tape_out::abort();
    curBlock = -1;
    inBlock = false;
    __dmb();
    running = false;
}

}  // namespace player
