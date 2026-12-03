#pragma once
#include <stdint.h>

#include <vector>

// Turns a .TAP or .TZX file into a stream of pulse words for the tape output.
// No Arduino dependencies, so it can be tested on a PC (see tools/tzx_test.cpp).

struct TapBlock {
    uint32_t offset;  // TAP: the 2-byte length field; TZX: the block ID byte
    uint32_t length;  // data blocks: flag + data + checksum; others: see TapeGen::load()
    uint8_t id;       // TZX block ID; TAP blocks are reported as 0x10
    uint8_t flag;     // data blocks: first byte (0x00 = header, 0xFF = data)
    uint8_t type;     // headers: 0 Program, 1 Num array, 2 Char array, 3 Bytes
    char name[11];    // headers: file name; text/group blocks: first 10 characters
};

// Random-access byte source (a file on the Pico, memory in tests).
class TapeSource {
public:
    virtual ~TapeSource() = default;
    virtual uint32_t size() = 0;
    virtual uint32_t read(uint32_t pos, uint8_t* buf, uint32_t n) = 0;
};

// Output words. Pulse: bit 0 = level, bits 1..30 = duration in T-states.
// Marker (bit 31 set): bits 24..30 = type, bits 0..23 = argument.
namespace tapeword {
constexpr uint32_t MARKER = 0x80000000u;
constexpr uint32_t MAX_T = 0x3FFFFFFFu;
enum : uint8_t {
    BLOCK = 1,      // arg = block index; the block's signal starts
    BLOCK_END = 2,  // the block's signal is complete (its pause follows)
    STOP = 3,       // stop the tape here (TZX stop blocks, "stop after data")
    POS = 4,        // arg = file position reached, for the progress bar
};
inline uint32_t pulse(bool level, uint32_t t) { return (t << 1) | (level ? 1u : 0u); }
inline uint32_t marker(uint8_t type, uint32_t arg) { return MARKER | (uint32_t)type << 24 | (arg & 0xFFFFFF); }
inline bool isMarker(uint32_t w) { return w & MARKER; }
inline uint8_t type(uint32_t w) { return (w >> 24) & 0x7F; }
inline uint32_t arg(uint32_t w) { return w & 0xFFFFFF; }
inline bool level(uint32_t w) { return w & 1; }
inline uint32_t duration(uint32_t w) { return w >> 1; }
}  // namespace tapeword

struct GenOptions {
    bool shortPilot = false;     // standard header blocks use the 2 s data pilot
    bool stopAfterData = false;  // STOP after each standard data block
    uint32_t tapGapMs = 1000;    // pause after TAP blocks (TZX blocks carry their own)
    uint32_t leadInMs = 500;
};

class TapeGen {
public:
    static constexpr size_t MAX_BLOCKS = 1024;

    // Detects TAP / TZX and indexes the blocks. False if it's neither.
    bool load(TapeSource& src);
    bool isTzx() const { return tzx_; }
    const std::vector<TapBlock>& blocks() const { return blocks_; }
    uint32_t skippedBlocks() const { return skipped_; }  // unsupported blocks met so far

    void start(int block, const GenOptions& opt);
    // Writes up to `max` words (max >= 8). Returns how many; check done() afterwards.
    uint32_t generate(uint32_t* out, uint32_t max);
    bool done() const { return phase_ == Phase::Done; }

    static bool isHeader(const TapBlock& b) {
        return (b.id == 0x10 || b.id == 0x11) && b.flag == 0x00 && b.length == 19;
    }

private:
    enum class Phase : uint8_t {
        LeadIn, BlockStart, Pilot, Pulses, Data, Direct, Csw, GenPilot, GenData, BlockEnd, Pause, Done
    };

    // Reading (through a small cache).
    uint8_t at(uint32_t pos);
    uint16_t u16(uint32_t pos) { return at(pos) | at(pos + 1) << 8; }
    uint32_t u24(uint32_t pos) { return u16(pos) | (uint32_t)at(pos + 2) << 16; }
    uint32_t u32(uint32_t pos) { return u16(pos) | (uint32_t)u16(pos + 2) << 16; }
    bool loadTable(std::vector<uint8_t>& table, uint32_t pos, uint32_t len);

    // Output.
    void out(bool level, uint32_t t);
    void pulse(uint32_t t);
    void mark(uint8_t type, uint32_t arg = 0);
    void pause(uint32_t ms);

    void step();
    void beginBlock();
    void beginData(uint32_t pos, uint32_t len, uint16_t zero, uint16_t one, uint8_t usedBits);
    bool symbolStep(const std::vector<uint8_t>& table, uint8_t pulses, uint16_t count);
    uint8_t readSymbol(uint32_t index);

    TapeSource* src_ = nullptr;
    uint32_t size_ = 0;
    bool tzx_ = false;
    std::vector<TapBlock> blocks_;
    uint8_t cache_[256];
    uint32_t cacheBase_ = 0xFFFFFFFFu;

    GenOptions opt_;
    Phase phase_ = Phase::Done;
    int cur_ = 0;
    bool level_ = false;  // level of the last word sent
    uint32_t* out_ = nullptr;
    uint32_t outN_ = 0;
    uint32_t skipped_ = 0;

    // Pilot, pulse list and data (standard, turbo, pure tone/pulses/data).
    uint16_t pilotLen_ = 0;
    uint32_t pilotLeft_ = 0;
    uint16_t pulses_[255];
    uint16_t pulseCount_ = 0, pulseIdx_ = 0;
    uint16_t zeroLen_ = 0, oneLen_ = 0;
    uint8_t usedBits_ = 8;
    uint32_t dataStart_ = 0, dataPos_ = 0, dataEnd_ = 0;
    uint8_t bitIdx_ = 0, half_ = 0, curByte_ = 0;
    uint32_t pauseMs_ = 0;
    bool stopAfter_ = false;

    // Direct recording and CSW.
    uint16_t tps_ = 0;
    bool runLevel_ = false;
    uint32_t runLen_ = 0;
    uint64_t cswT16_ = 0;  // T-states per CSW sample, 16.16 fixed point

    // Generalized data (0x19).
    std::vector<uint8_t> pilotSyms_, dataSyms_;
    uint8_t npp_ = 0, npd_ = 0, nb_ = 0;
    uint16_t asp_ = 0, asd_ = 0;
    uint32_t totp_ = 0, totd_ = 0;
    uint32_t prlePos_ = 0, prleIdx_ = 0, dsPos_ = 0, symIdx_ = 0;
    uint16_t repLeft_ = 0;
    uint8_t sym_ = 0, symPulse_ = 0;
    bool inSym_ = false;

    // Flow control (loops, calls).
    int loopStart_ = -1;
    uint16_t loopLeft_ = 0;
    int callBlock_ = -1;
    uint16_t callIdx_ = 0, callN_ = 0;
};
