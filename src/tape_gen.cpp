#include "tape_gen.h"

#include <string.h>

namespace {

constexpr uint32_t T_PER_MS = 3500;
constexpr uint32_t MAX_SYMBOL_TABLE = 16384;  // bytes; bigger generalized blocks are skipped

// ROM loader timings.
constexpr uint16_t T_PILOT = 2168, T_SYNC1 = 667, T_SYNC2 = 735, T_BIT0 = 855, T_BIT1 = 1710;
constexpr uint32_t PILOT_HEADER = 8063, PILOT_DATA = 3223;

}  // namespace

// --- reading ---

uint8_t TapeGen::at(uint32_t pos) {
    if (pos >= size_) return 0;
    if (pos < cacheBase_ || pos - cacheBase_ >= sizeof cache_) {
        cacheBase_ = pos & ~(uint32_t)(sizeof cache_ - 1);
        uint32_t n = size_ - cacheBase_ < sizeof cache_ ? size_ - cacheBase_ : sizeof cache_;
        src_->read(cacheBase_, cache_, n);
    }
    return cache_[pos - cacheBase_];
}

bool TapeGen::loadTable(std::vector<uint8_t>& table, uint32_t pos, uint32_t len) {
    if (len > MAX_SYMBOL_TABLE || pos + len > size_) return false;
    table.resize(len);
    return len == 0 || src_->read(pos, table.data(), len) == len;
}

// --- indexing ---

bool TapeGen::load(TapeSource& src) {
    src_ = &src;
    size_ = src.size();
    cacheBase_ = 0xFFFFFFFFu;
    blocks_.clear();
    phase_ = Phase::Done;

    static const char SIG[] = "ZXTape!\x1A";
    tzx_ = size_ >= 10;
    for (int i = 0; tzx_ && i < 8; i++) tzx_ = at(i) == (uint8_t)SIG[i];

    auto headerInfo = [&](TapBlock& b, uint32_t data, uint32_t len) {
        b.length = len;
        b.flag = len ? at(data) : 0;
        if (b.flag == 0x00 && len == 19) {
            b.type = at(data + 1);
            for (int i = 0; i < 10; i++) b.name[i] = (char)at(data + 2 + i);
        }
    };
    auto textInfo = [&](TapBlock& b, uint32_t text, uint32_t len) {
        b.length = len;
        for (uint32_t i = 0; i < 10 && i < len; i++) b.name[i] = (char)at(text + i);
    };

    uint32_t pos = tzx_ ? 10 : 0;
    while (pos < size_ && blocks_.size() < MAX_BLOCKS) {
        TapBlock b = {};
        b.offset = pos;
        uint32_t next;
        if (!tzx_) {
            if (pos + 2 > size_) break;
            b.id = 0x10;
            headerInfo(b, pos + 2, u16(pos));
            next = pos + 2 + b.length;
            if (!b.length) {
                pos = next;
                continue;
            }
        } else {
            b.id = at(pos);
            uint32_t o = pos + 1;
            switch (b.id) {
                case 0x10: headerInfo(b, o + 4, u16(o + 2)); next = o + 4 + b.length; break;
                case 0x11: headerInfo(b, o + 0x12, u24(o + 0x0F)); next = o + 0x12 + b.length; break;
                case 0x12: b.length = u16(o + 2); next = o + 4; break;
                case 0x13: b.length = at(o); next = o + 1 + 2 * b.length; break;
                case 0x14: b.length = u24(o + 7); next = o + 0x0A + b.length; break;
                case 0x15: b.length = u24(o + 5); next = o + 8 + b.length; break;
                case 0x18:
                    b.length = u32(o);
                    b.type = at(o + 9);  // compression: 1 = RLE, 2 = Z-RLE
                    next = o + 4 + b.length;
                    break;
                case 0x19: b.length = u32(o); next = o + 4 + b.length; break;
                case 0x20: b.length = u16(o); next = o + 2; break;  // pause in ms
                case 0x21: textInfo(b, o + 1, at(o)); next = o + 1 + at(o); break;
                case 0x22: next = o; break;
                case 0x23: next = o + 2; break;
                case 0x24: b.length = u16(o); next = o + 2; break;  // repetitions
                case 0x25: next = o; break;
                case 0x26: b.length = u16(o); next = o + 2 + 2 * b.length; break;
                case 0x27: next = o; break;
                case 0x28: next = o + 2 + u16(o); break;
                case 0x2A: next = o + 4 + u32(o); break;
                case 0x2B: next = o + 4 + u32(o); break;
                case 0x30: textInfo(b, o + 1, at(o)); next = o + 1 + at(o); break;
                case 0x31: textInfo(b, o + 2, at(o + 1)); next = o + 2 + at(o + 1); break;
                case 0x32: next = o + 2 + u16(o); break;
                case 0x33: next = o + 1 + 3 * at(o); break;
                case 0x34: next = o + 8; break;
                case 0x35: next = o + 0x14 + u32(o + 0x10); break;
                case 0x40: next = o + 4 + u24(o + 1); break;
                case 0x5A: next = o + 9; break;
                default: next = o + 4 + u32(o); break;  // TZX 1.10+: unknown blocks start with a length
            }
        }
        for (char& c : b.name)
            if (c && (c < 32 || c > 126)) c = '?';
        b.name[10] = 0;
        blocks_.push_back(b);
        if (next <= pos || next > size_) break;  // malformed or truncated: stop indexing here
        pos = next;
    }
    return tzx_ || !blocks_.empty();
}

// --- output ---

void TapeGen::out(bool level, uint32_t t) {
    level_ = level;
    if (!t) return;
    out_[outN_++] = tapeword::pulse(level, t > tapeword::MAX_T ? tapeword::MAX_T : t);
}

void TapeGen::pulse(uint32_t t) {
    if (t) out(!level_, t);
}

void TapeGen::mark(uint8_t type, uint32_t arg) { out_[outN_++] = tapeword::marker(type, arg); }

// TZX rule: finish the last edge with at least 1 ms of the opposite level, then rest low.
void TapeGen::pause(uint32_t ms) {
    if (!ms) return;
    uint32_t t = ms * T_PER_MS;
    if (!level_) {
        out(true, T_PER_MS);
        if (t <= T_PER_MS) return;
        t -= T_PER_MS;
    }
    out(false, t);
}

// --- generation ---

void TapeGen::start(int block, const GenOptions& opt) {
    opt_ = opt;
    cur_ = block >= 0 && block < (int)blocks_.size() ? block : 0;
    level_ = false;
    loopStart_ = callBlock_ = -1;
    loopLeft_ = callIdx_ = callN_ = 0;
    skipped_ = 0;
    phase_ = Phase::LeadIn;
}

uint32_t TapeGen::generate(uint32_t* out, uint32_t max) {
    out_ = out;
    outN_ = 0;
    // A step writes at most 4 words; the step limit keeps a malformed file
    // (e.g. a jump to itself) from hanging the caller.
    for (int steps = 0; phase_ != Phase::Done && outN_ + 4 <= max && steps < 20000; steps++) step();
    return outN_;
}

void TapeGen::beginData(uint32_t pos, uint32_t len, uint16_t zero, uint16_t one, uint8_t usedBits) {
    dataStart_ = dataPos_ = pos;
    dataEnd_ = pos + len > size_ ? size_ : pos + len;
    zeroLen_ = zero;
    oneLen_ = one;
    usedBits_ = usedBits >= 1 && usedBits <= 8 ? usedBits : 8;
    bitIdx_ = half_ = 0;
}

void TapeGen::beginBlock() {
    if (cur_ < 0 || cur_ >= (int)blocks_.size()) {
        phase_ = Phase::Done;
        return;
    }
    const TapBlock& b = blocks_[cur_];
    uint32_t o = b.offset + 1;
    pilotLeft_ = 0;
    pulseCount_ = pulseIdx_ = 0;
    dataPos_ = dataEnd_ = 0;
    pauseMs_ = 0;
    stopAfter_ = false;

    auto signal = [&](Phase first) {
        mark(tapeword::BLOCK, cur_);
        mark(tapeword::POS, b.offset);
        phase_ = first;
    };
    auto standard = [&](uint32_t data, uint32_t len, uint32_t pauseMs) {
        uint8_t flag = at(data);
        pilotLen_ = T_PILOT;
        pilotLeft_ = flag < 0x80 && !opt_.shortPilot ? PILOT_HEADER : PILOT_DATA;
        pulses_[0] = T_SYNC1;
        pulses_[1] = T_SYNC2;
        pulseCount_ = 2;
        beginData(data, len, T_BIT0, T_BIT1, 8);
        pauseMs_ = pauseMs;
        stopAfter_ = opt_.stopAfterData && flag >= 0x80;
        signal(Phase::Pilot);
    };
    auto next = [&]() { cur_++; };  // phase stays BlockStart

    if (!tzx_) {
        standard(b.offset + 2, b.length, opt_.tapGapMs);
        return;
    }

    switch (b.id) {
        case 0x10: standard(o + 4, u16(o + 2), u16(o)); break;
        case 0x11:
            pilotLen_ = u16(o);
            pulses_[0] = u16(o + 2);
            pulses_[1] = u16(o + 4);
            pulseCount_ = 2;
            pilotLeft_ = u16(o + 0x0A);
            beginData(o + 0x12, u24(o + 0x0F), u16(o + 6), u16(o + 8), at(o + 0x0C));
            pauseMs_ = u16(o + 0x0D);
            signal(Phase::Pilot);
            break;
        case 0x12:
            pilotLen_ = u16(o);
            pilotLeft_ = u16(o + 2);
            signal(Phase::Pilot);
            break;
        case 0x13:
            pulseCount_ = at(o);
            for (int i = 0; i < pulseCount_; i++) pulses_[i] = u16(o + 1 + 2 * i);
            signal(Phase::Pulses);
            break;
        case 0x14:
            beginData(o + 0x0A, u24(o + 7), u16(o), u16(o + 2), at(o + 4));
            pauseMs_ = u16(o + 5);
            signal(Phase::Data);
            break;
        case 0x15:
            tps_ = u16(o);
            pauseMs_ = u16(o + 2);
            beginData(o + 8, u24(o + 5), 0, 0, at(o + 4));
            runLen_ = 0;
            signal(Phase::Direct);
            break;
        case 0x18: {
            pauseMs_ = u16(o + 4);
            uint32_t rate = u24(o + 6);
            if (at(o + 9) != 1 || !rate) {  // Z-RLE needs zlib: not supported
                skipped_++;
                signal(Phase::BlockEnd);
                break;
            }
            cswT16_ = ((uint64_t)T_PER_MS * 1000 << 16) / rate;
            dataPos_ = o + 14;
            dataEnd_ = o + 4 + u32(o) > size_ ? size_ : o + 4 + u32(o);
            signal(Phase::Csw);
            break;
        }
        case 0x19: {
            pauseMs_ = u16(o + 4);
            totp_ = u32(o + 6);
            npp_ = at(o + 10);
            asp_ = at(o + 11) ? at(o + 11) : 256;
            totd_ = u32(o + 12);
            npd_ = at(o + 16);
            asd_ = at(o + 17) ? at(o + 17) : 256;
            uint32_t p = o + 18;
            bool ok = true;
            if (totp_) {
                uint32_t len = asp_ * (1u + 2u * npp_);
                ok = loadTable(pilotSyms_, p, len);
                p += len;
                prlePos_ = p;
                p += 3 * totp_;
            }
            if (ok && totd_) {
                uint32_t len = asd_ * (1u + 2u * npd_);
                ok = loadTable(dataSyms_, p, len);
                p += len;
                dsPos_ = p;
                for (nb_ = 0; (1u << nb_) < asd_; nb_++) {}
            }
            prleIdx_ = symIdx_ = 0;
            repLeft_ = 0;
            inSym_ = false;
            if (!ok) skipped_++;
            signal(!ok ? Phase::BlockEnd : totp_ ? Phase::GenPilot : Phase::GenData);
            break;
        }
        case 0x20:
            pauseMs_ = u16(o);
            stopAfter_ = pauseMs_ == 0;  // a zero pause means "stop the tape"
            signal(Phase::BlockEnd);
            break;
        case 0x2A:  // stop the tape if in 48K mode - we always are
            stopAfter_ = true;
            signal(Phase::BlockEnd);
            break;
        case 0x2B:
            level_ = at(o + 4) != 0;
            next();
            break;
        case 0x23: {
            int16_t rel = (int16_t)u16(o);
            if (rel) cur_ += rel;
            else next();  // a jump to itself would never end
            break;
        }
        case 0x24:
            loopLeft_ = u16(o);
            loopStart_ = cur_ + 1;
            next();
            break;
        case 0x25:
            if (loopStart_ >= 0 && loopLeft_ > 1) {
                loopLeft_--;
                cur_ = loopStart_;
            } else {
                loopStart_ = -1;
                next();
            }
            break;
        case 0x26:
            callN_ = u16(o);
            callBlock_ = cur_;
            callIdx_ = 0;
            if (callN_) cur_ += (int16_t)u16(o + 2);
            else next();
            break;
        case 0x27:
            if (callBlock_ >= 0 && ++callIdx_ < callN_) {
                cur_ = callBlock_ + (int16_t)u16(blocks_[callBlock_].offset + 3 + 2 * callIdx_);
            } else if (callBlock_ >= 0) {
                cur_ = callBlock_ + 1;
                callBlock_ = -1;
            } else {
                next();
            }
            break;
        default:  // descriptions, archive info, glue, ...: nothing to play
            next();
            break;
    }
}

uint8_t TapeGen::readSymbol(uint32_t index) {
    uint32_t bit = index * nb_;
    uint8_t v = 0;
    for (uint8_t i = 0; i < nb_; i++, bit++) v = (uint8_t)(v << 1 | ((at(dsPos_ + bit / 8) >> (7 - bit % 8)) & 1));
    return v;
}

// Emits one pulse of the current generalized-data symbol. True when the symbol is done.
bool TapeGen::symbolStep(const std::vector<uint8_t>& table, uint8_t pulses, uint16_t count) {
    if (sym_ >= count || symPulse_ >= pulses) return true;
    const uint8_t* def = &table[sym_ * (1u + 2u * pulses)];
    uint16_t t = def[1 + 2 * symPulse_] | def[2 + 2 * symPulse_] << 8;
    if (!t) return true;  // a zero-length pulse ends the symbol early
    if (symPulse_ == 0) {
        switch (def[0] & 3) {
            case 0: out(!level_, t); break;  // edge, then the pulse
            case 1: out(level_, t); break;   // continue the current level
            case 2: out(false, t); break;    // force low
            case 3: out(true, t); break;     // force high
        }
    } else {
        pulse(t);
    }
    return ++symPulse_ >= pulses;
}

void TapeGen::step() {
    switch (phase_) {
        case Phase::LeadIn:
            out(false, opt_.leadInMs * T_PER_MS);
            phase_ = Phase::BlockStart;
            break;

        case Phase::BlockStart: beginBlock(); break;

        case Phase::Pilot:
            if (!pilotLeft_) {
                phase_ = Phase::Pulses;
                break;
            }
            pulse(pilotLen_);
            pilotLeft_--;
            break;

        case Phase::Pulses:
            if (pulseIdx_ >= pulseCount_) {
                phase_ = dataPos_ < dataEnd_ ? Phase::Data : Phase::BlockEnd;
                break;
            }
            pulse(pulses_[pulseIdx_++]);
            break;

        case Phase::Data: {
            if (dataPos_ >= dataEnd_) {
                phase_ = Phase::BlockEnd;
                break;
            }
            if (!bitIdx_ && !half_) {
                curByte_ = at(dataPos_);
                if (((dataPos_ - dataStart_) & 255) == 0) mark(tapeword::POS, dataPos_);
            }
            bool bit = (curByte_ >> (7 - bitIdx_)) & 1;
            pulse(bit ? oneLen_ : zeroLen_);
            if (++half_ == 2) {
                half_ = 0;
                uint8_t bits = dataPos_ + 1 == dataEnd_ ? usedBits_ : 8;
                if (++bitIdx_ >= bits) {
                    bitIdx_ = 0;
                    dataPos_++;
                }
            }
            break;
        }

        case Phase::Direct: {
            if (dataPos_ >= dataEnd_) {
                if (runLen_) out(runLevel_, runLen_);
                runLen_ = 0;
                phase_ = Phase::BlockEnd;
                break;
            }
            if (!bitIdx_) curByte_ = at(dataPos_);
            bool lvl = (curByte_ >> (7 - bitIdx_)) & 1;
            if (runLen_ && lvl == runLevel_) {
                runLen_ += tps_;
            } else {
                if (runLen_) out(runLevel_, runLen_);
                runLevel_ = lvl;
                runLen_ = tps_;
            }
            uint8_t bits = dataPos_ + 1 == dataEnd_ ? usedBits_ : 8;
            if (++bitIdx_ >= bits) {
                bitIdx_ = 0;
                dataPos_++;
            }
            break;
        }

        case Phase::Csw: {
            if (dataPos_ >= dataEnd_) {
                phase_ = Phase::BlockEnd;
                break;
            }
            uint32_t n = at(dataPos_++);
            if (!n) {
                n = u32(dataPos_);
                dataPos_ += 4;
            }
            pulse((uint32_t)((n * cswT16_) >> 16));
            break;
        }

        case Phase::GenPilot:
            if (!inSym_) {
                if (!repLeft_) {
                    if (prleIdx_ >= totp_) {
                        phase_ = totd_ ? Phase::GenData : Phase::BlockEnd;
                        break;
                    }
                    uint32_t p = prlePos_ + 3 * prleIdx_++;
                    sym_ = at(p);
                    repLeft_ = u16(p + 1);
                    break;
                }
                inSym_ = true;
                symPulse_ = 0;
            }
            if (symbolStep(pilotSyms_, npp_, asp_)) {
                inSym_ = false;
                repLeft_--;
            }
            break;

        case Phase::GenData:
            if (!inSym_) {
                if (symIdx_ >= totd_) {
                    phase_ = Phase::BlockEnd;
                    break;
                }
                sym_ = readSymbol(symIdx_++);
                inSym_ = true;
                symPulse_ = 0;
            }
            if (symbolStep(dataSyms_, npd_, asd_)) inSym_ = false;
            break;

        case Phase::BlockEnd:
            mark(tapeword::BLOCK_END);
            phase_ = Phase::Pause;
            break;

        case Phase::Pause:
            pause(pauseMs_);
            if (stopAfter_) mark(tapeword::STOP);
            cur_++;
            phase_ = Phase::BlockStart;
            break;

        case Phase::Done: break;
    }
}
