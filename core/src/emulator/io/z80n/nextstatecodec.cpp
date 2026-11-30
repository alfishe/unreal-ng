#include "stdafx.h"

#include "nextstatecodec.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <type_traits>

#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/io/z80n/nextboard.h"
#include "emulator/io/z80n/nextctc.h"
#include "emulator/io/z80n/nextcopper.h"
#include "emulator/io/z80n/nextdivmmc.h"
#include "emulator/io/z80n/nextdma.h"
#include "emulator/io/z80n/nextesxdos.h"
#include "emulator/io/z80n/nexti2c.h"
#include "emulator/io/z80n/nextinterrupts.h"
#include "emulator/io/z80n/nextmultiface.h"
#include "emulator/io/z80n/nextsprites.h"
#include "emulator/io/z80n/nextuart.h"
#include "emulator/io/z80n/nextvideoregs.h"
#include "emulator/io/sdcard/sdcardspi.h"
#include "emulator/memory/next/nextmemory.h"
#include "emulator/sound/nextaudio.h"
#include "emulator/video/next/screennext.h"
#include "emulator/ports/models/portdecoder_next.h"

namespace
{
constexpr uint8_t kImageVersion = 20;  // 20: + the frame family (ula_timing_class, ula_sixty_hz); 19: + the interrupt status record (int_status) and its fold time; 18: + the zxnDDMA state (24-bit DMA addresses, physical / 2D / transparent / fill / Layer 2 X,Y); 17: + the audio render clock; 16: + the esxDOS mode (handles, working directory, caps); 15: + the board issue, the DNA / XADC; 14: + the NR #08 contention switch waiting for hc(8); 13: + the sprite flags' pending events and last read, the membrane scan; 12: + the membrane's extended keys; 11: + the key joystick map and its address; 10: + the AY address and hold flag; 9: the CTC's run start and pending pulses, the UARTs' break state; 7: ULA+ select; 6: the UARTs

/// Plain values and arrays, in declaration order, little-endian as the host stores them (an image is read by the build that wrote it)
class Writer
{
public:
    /// Into @p out, emptied first (its capacity kept: a per-frame save allocates nothing)
    explicit Writer(std::vector<uint8_t>& out) : _out(out) { _out.clear(); }

    /// A padded type writes its undefined padding bytes: the image (and its compressed size) changes from build to build
    template <typename T>
    static constexpr bool kNoPadding = std::has_unique_object_representations_v<T> || std::is_floating_point_v<T>;

    template <typename T>
    void Put(const T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        static_assert(kNoPadding<T>, "a padded struct: write its fields");
        const auto* bytes = reinterpret_cast<const uint8_t*>(&value);
        _out.insert(_out.end(), bytes, bytes + sizeof(T));
    }
    template <typename T, size_t N>
    void PutArray(const T (&array)[N])
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        static_assert(kNoPadding<T>, "a padded struct: write its fields");
        const auto* bytes = reinterpret_cast<const uint8_t*>(array);
        _out.insert(_out.end(), bytes, bytes + sizeof(array));
    }
    template <typename T, size_t N>
    void PutArray(const std::array<T, N>& array)
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        static_assert(kNoPadding<T>, "a padded struct: write its fields");
        const auto* bytes = reinterpret_cast<const uint8_t*>(array.data());
        _out.insert(_out.end(), bytes, bytes + sizeof(T) * N);
    }
    void PutBytes(const uint8_t* bytes, size_t n) { _out.insert(_out.end(), bytes, bytes + n); }

private:
    std::vector<uint8_t>& _out;
};

class Reader
{
public:
    Reader(const uint8_t* data, size_t size) : _data(data), _size(size) {}
    template <typename T>
    void Get(T& value)
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        Take(reinterpret_cast<uint8_t*>(&value), sizeof(T));
    }
    template <typename T, size_t N>
    void GetArray(T (&array)[N])
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        Take(reinterpret_cast<uint8_t*>(array), sizeof(array));
    }
    template <typename T, size_t N>
    void GetArray(std::array<T, N>& array)
    {
        static_assert(std::is_trivially_copyable_v<T>, "plain values only");
        Take(reinterpret_cast<uint8_t*>(array.data()), sizeof(T) * N);
    }
    void GetBytes(uint8_t* dst, size_t n) { Take(dst, n); }
    bool Done() const { return _pos == _size && !_overrun; }

private:
    void Take(uint8_t* dst, size_t n)
    {
        if (_pos + n > _size)
        {
            _overrun = true;
            std::memset(dst, 0, n);
            return;
        }
        std::memcpy(dst, _data + _pos, n);
        _pos += n;
    }
    const uint8_t* _data;
    size_t _size;
    size_t _pos = 0;
    bool _overrun = false;
};
}  // namespace

struct NextStateCodec::Impl
{
// ---- Save ----
static void SaveVideo(Writer& w, const NextVideoRegs& v)
{
    w.PutArray(v._clip);
    w.PutArray(v._clipIndex);
    w.PutArray(v._palette);
    w.Put(v._index);
    w.Put(v._control);
    w.Put(v._ulapMode);
    w.Put(v._ulapIndex);
    w.Put(v._ulaNext);
    w.Put(v._portFf);
    w.Put(v._port123b);
    w.Put(v._l2Offset);
    w.Put(v._shadowAlias);
    w.Put(v._first);
    w.Put(v._haveFirst);
}
static void LoadVideo(Reader& r, NextVideoRegs& v)
{
    r.GetArray(v._clip);
    r.GetArray(v._clipIndex);
    r.GetArray(v._palette);
    r.Get(v._index);
    r.Get(v._control);
    r.Get(v._ulapMode);
    r.Get(v._ulapIndex);
    r.Get(v._ulaNext);
    r.Get(v._portFf);
    r.Get(v._port123b);
    r.Get(v._l2Offset);
    r.Get(v._shadowAlias);
    r.Get(v._first);
    r.Get(v._haveFirst);
}

static void SaveSprites(Writer& w, const NextSprites& s)
{
    w.PutArray(s._attr);
    w.PutArray(s._pattern);
    w.Put(s._slot);
    w.Put(s._byte);
    w.Put(s._patternOffset);
    w.Put(s._patternHalf);
    w.Put(s._mirror);
    w.Put(s._collision);
    w.Put(s._tooMany);
    // the events still to come keep their first clock (the image has one length: the later ones of the same line fold into it)
    w.Put(s._pendingCollision.empty() ? NextSprites::kNever : s._pendingCollision.front());
    w.Put(s._pendingTooMany.empty() ? NextSprites::kNever : s._pendingTooMany.front());
    w.Put(s._lastRead);
}
static void LoadSprites(Reader& r, NextSprites& s)
{
    s.Touch();
    r.GetArray(s._attr);
    r.GetArray(s._pattern);
    r.Get(s._slot);
    r.Get(s._byte);
    r.Get(s._patternOffset);
    r.Get(s._patternHalf);
    r.Get(s._mirror);
    r.Get(s._collision);
    r.Get(s._tooMany);
    int64_t collisionAt = NextSprites::kNever, tooManyAt = NextSprites::kNever;
    r.Get(collisionAt);
    r.Get(tooManyAt);
    r.Get(s._lastRead);
    s._pendingCollision.clear();
    s._pendingTooMany.clear();
    if (collisionAt != NextSprites::kNever)
        s._pendingCollision.push_back(collisionAt);
    if (tooManyAt != NextSprites::kNever)
        s._pendingTooMany.push_back(tooManyAt);
}

static void SaveCopper(Writer& w, const NextCopper& c)
{
    w.PutArray(c._code);
    w.Put(c._pc);
    w.Put(c._address);
    w.Put(c._stored);
    w.Put(c._mode);
    w.Put(c._lastMode);
    w.Put(c._offset);
    w.Put(c._pending);
    w.Put(c._running);
    w.Put(c._t);
    w.Put(c._hcPerLine);
    w.Put(c._lines);
    w.Put(c._frameClocks);
    w.Put(c._lastMoveAt);
    w.Put(c._observed);
}
static void LoadCopper(Reader& r, NextCopper& c)
{
    r.GetArray(c._code);
    r.Get(c._pc);
    r.Get(c._address);
    r.Get(c._stored);
    r.Get(c._mode);
    r.Get(c._lastMode);
    r.Get(c._offset);
    r.Get(c._pending);
    r.Get(c._running);
    r.Get(c._t);
    r.Get(c._hcPerLine);
    r.Get(c._lines);
    r.Get(c._frameClocks);
    r.Get(c._lastMoveAt);
    r.Get(c._observed);
    c._idleUntil = 0;  // derived: the next run works it out again
}

static void SaveXilinx(Writer& w, const NextXilinx& x)
{
    w.Put(x._select);
    w.Put(x._dnaEnabled);
    w.Put(x._adcEnabled);
    w.Put(x._dnaOut);
    w.Put(x._dnaShifted);
    w.Put(x._drpWrite);
    w.Put(x._drpAddress);
    w.Put(x._d0);
    w.Put(x._d1);
    w.PutArray(x._control);
}
static void LoadXilinx(Reader& r, NextXilinx& x)
{
    r.Get(x._select);
    r.Get(x._dnaEnabled);
    r.Get(x._adcEnabled);
    r.Get(x._dnaOut);
    r.Get(x._dnaShifted);
    r.Get(x._drpWrite);
    r.Get(x._drpAddress);
    r.Get(x._d0);
    r.Get(x._d1);
    r.GetArray(x._control);
}

static void SaveBoard(Writer& w, const NextBoard& b)
{
    w.Put(b._selected);
    w.PutArray(b._regs);
    w.Put(b._timing);
    w.Put(b._resetPending);
    w.Put(b._resetType);
    w.Put(b._resetHard);
    for (unsigned i = 0; i < NextKeyJoystick::kEntries; i++)
        w.Put(b._keyJoystick.Entry(i));
    w.Put(b._keyJoystick.Address());
    w.Put(b._keyJoystick.Selected());
    SaveXilinx(w, b._xilinx);
}
static void LoadBoard(Reader& r, NextBoard& b)
{
    r.Get(b._selected);
    r.GetArray(b._regs);
    r.Get(b._timing);
    r.Get(b._resetPending);
    r.Get(b._resetType);
    b.LatchVideoFrameSync();  // the effective video bits are not in the image: they follow the registers
    r.Get(b._resetHard);
    for (unsigned i = 0; i < NextKeyJoystick::kEntries; i++)
    {
        uint8_t entry = 0;
        r.Get(entry);
        b._keyJoystick.SetEntry(i, entry);
    }
    uint16_t address = 0;
    bool selected = false;
    r.Get(address);
    r.Get(selected);
    b._keyJoystick.Restore(address, selected);
    LoadXilinx(r, b._xilinx);
}

static void SaveMemory(Writer& w, const NextMemory& m)
{
    w.PutArray(m._mmu);
    w.Put(m._allRam);
    w.Put(m._rom);
    w.Put(m._machineType);
    w.Put(m._alt);
    w.Put(m._dffd);
    w.Put(m._divView.mapped);
    w.Put(m._divView.mapram);
    w.Put(m._divView.bank);
    w.Put(m._mfActive);
    w.Put(m._l2View.read);
    w.Put(m._l2View.write);
    w.Put(m._l2View.segment);
    w.Put(m._l2View.bank);
    w.Put(m._l2View.offset);
    w.Put(m._configMode);
    w.Put(m._bootRom);
    w.Put(m._bootRomLoaded);
    w.Put(m._cfgBank);
}
static void LoadMemory(Reader& r, NextMemory& m)
{
    r.GetArray(m._mmu);
    r.Get(m._allRam);
    r.Get(m._rom);
    r.Get(m._machineType);
    r.Get(m._alt);
    r.Get(m._dffd);
    r.Get(m._divView.mapped);
    r.Get(m._divView.mapram);
    r.Get(m._divView.bank);
    r.Get(m._mfActive);
    r.Get(m._l2View.read);
    r.Get(m._l2View.write);
    r.Get(m._l2View.segment);
    r.Get(m._l2View.bank);
    r.Get(m._l2View.offset);
    r.Get(m._configMode);
    r.Get(m._bootRom);
    r.Get(m._bootRomLoaded);
    r.Get(m._cfgBank);
}

static void SaveDma(Writer& w, const NextDma& d)
{
    w.Put(d._aToB);
    w.Put(d._portAAddress);
    w.Put(d._portBAddress);
    w.Put(d._blockLength);
    w.Put(d._portAIsIo);
    w.Put(d._portBIsIo);
    w.Put(d._portAMode);
    w.Put(d._portBMode);
    w.Put(d._portATiming);
    w.Put(d._portBTiming);
    w.Put(d._prescaler);
    w.Put(d._mode);
    w.Put(d._autoRestart);
    w.Put(d._ceWait);
    w.Put(d._readMask);
    w.Put(d._transferring);
    w.Put(d._waiting);
    w.Put(d._z80Compat);
    w.Put(d._finishPending);
    w.Put(d._atLeastOne);
    w.Put(d._endOfBlock);
    w.Put(d._src);
    w.Put(d._dst);
    w.Put(d._counter);
    w.Put(d._nextByteAt);
    w.Put(static_cast<uint8_t>(d._seq));
    w.Put(d._readSeq);
    w.Put(d._regTemp);
    w.Put(d._extended);
    w.Put(d._extA);
    w.Put(d._extB);
    w.Put(d._phys);
    w.Put(d._2d);
    w.Put(d._transparent);
    w.Put(d._fill);
    w.Put(d._l2xy);
    w.Put(d._hidden);
    w.Put(d._l2x);
    w.Put(d._l2y);
    w.Put(d._rowLen);
    w.Put(d._rows);
    w.Put(d._strideA);
    w.Put(d._strideB);
    w.Put(d._transValue);
    w.Put(d._fillValue);
    w.Put(d._row);
    w.Put(d._col);
    w.Put(d._rowSrc);
    w.Put(d._rowDst);
}
static void LoadDma(Reader& r, NextDma& d)
{
    r.Get(d._aToB);
    r.Get(d._portAAddress);
    r.Get(d._portBAddress);
    r.Get(d._blockLength);
    r.Get(d._portAIsIo);
    r.Get(d._portBIsIo);
    r.Get(d._portAMode);
    r.Get(d._portBMode);
    r.Get(d._portATiming);
    r.Get(d._portBTiming);
    r.Get(d._prescaler);
    r.Get(d._mode);
    r.Get(d._autoRestart);
    r.Get(d._ceWait);
    r.Get(d._readMask);
    r.Get(d._transferring);
    r.Get(d._waiting);
    r.Get(d._z80Compat);
    r.Get(d._finishPending);
    r.Get(d._atLeastOne);
    r.Get(d._endOfBlock);
    r.Get(d._src);
    r.Get(d._dst);
    r.Get(d._counter);
    r.Get(d._nextByteAt);
    uint8_t seq = 0;
    r.Get(seq);
    d._seq = static_cast<NextDma::Seq>(seq);
    r.Get(d._readSeq);
    r.Get(d._regTemp);
    r.Get(d._extended);
    r.Get(d._extA);
    r.Get(d._extB);
    r.Get(d._phys);
    r.Get(d._2d);
    r.Get(d._transparent);
    r.Get(d._fill);
    r.Get(d._l2xy);
    r.Get(d._hidden);
    r.Get(d._l2x);
    r.Get(d._l2y);
    r.Get(d._rowLen);
    r.Get(d._rows);
    r.Get(d._strideA);
    r.Get(d._strideB);
    r.Get(d._transValue);
    r.Get(d._fillValue);
    r.Get(d._row);
    r.Get(d._col);
    r.Get(d._rowSrc);
    r.Get(d._rowDst);
}

static void SaveCtc(Writer& w, const NextCtc& c)
{
    for (const NextCtc::Channel& ch : c._ch)
    {
        w.Put(ch.control);
        w.Put(ch.tc);
        w.Put(ch.counter);
        w.Put(ch.waitTc);
        w.Put(ch.running);
        w.Put(ch.waitTrigger);
        w.Put(ch.runStart);
        w.Put(ch.phase);
        w.Put(ch.zeros);
        for (uint64_t at : ch.pending)
            w.Put(at);
        w.Put(ch.pendingCount);
    }
    w.Put(c._vector);
    w.Put(c._now);
}
static void LoadCtc(Reader& r, NextCtc& c)
{
    for (NextCtc::Channel& ch : c._ch)
    {
        r.Get(ch.control);
        r.Get(ch.tc);
        r.Get(ch.counter);
        r.Get(ch.waitTc);
        r.Get(ch.running);
        r.Get(ch.waitTrigger);
        r.Get(ch.runStart);
        r.Get(ch.phase);
        r.Get(ch.zeros);
        for (uint64_t& at : ch.pending)
            r.Get(at);
        r.Get(ch.pendingCount);
    }
    r.Get(c._vector);
    r.Get(c._now);
    c._quietUntil = 0;  // derived from the channels just loaded
}

/// The UARTs: registers, FIFOs, shifters, the line timing and the break state; not the peers (an ESP module's own state is the machine
/// serial peer's blob, the Pi's the second one's, a joystick connector device's the joystick peer's); the connector's route is NR #0B
static void SaveUart(Writer& w, const NextUart& u)
{
    // asleep, the look the sleep holds (NextUart::Wake): what per-instruction looks would have left
    const uint64_t now = u._asleep ? std::max(u._now, u._sleepLook) : u._now;
    for (const NextUart::Channel& c : u._ch)
    {
        w.Put(c.prescalerMsb);
        w.Put(c.prescalerLsb);
        w.Put(c.frame);
        w.PutArray(c.rx);
        w.Put(c.rxHead);
        w.Put(c.rxCount);
        w.PutArray(c.tx);
        w.Put(c.txHead);
        w.Put(c.txCount);
        w.Put(c.txBusy);
        w.Put(c.txByte);
        w.Put(c.txDone);
        w.Put(c.rxBusy);
        w.Put(c.rxByte);
        w.Put(c.rxDone);
        w.Put(c.rxFreeAt);
        w.Put(c.txFreeAt);
        w.Put(c.txReadyAt);
        w.Put(u._asleep ? now : c.lastLook);
        w.Put(c.errOverflow);
        w.Put(c.errFraming);
        w.Put(c.rtsOut);
        w.Put(c.rxLevel);
        w.Put(c.txLevel);
        w.Put(c.sent);
        w.Put(c.received);
        w.Put(c.lost);
        w.Put(c.rxLow);
        w.Put(c.lowSince);
        w.Put(c.lowFramed);
        w.Put(c.lowPaused);
        w.Put(c.breakIn);
    }
    w.Put(u._selected);
    w.Put(now);
}
static void LoadUart(Reader& r, NextUart& u)
{
    u._asleep = false;
    for (NextUart::Channel& c : u._ch)
    {
        r.Get(c.prescalerMsb);
        r.Get(c.prescalerLsb);
        r.Get(c.frame);
        r.GetArray(c.rx);
        r.Get(c.rxHead);
        r.Get(c.rxCount);
        r.GetArray(c.tx);
        r.Get(c.txHead);
        r.Get(c.txCount);
        r.Get(c.txBusy);
        r.Get(c.txByte);
        r.Get(c.txDone);
        r.Get(c.rxBusy);
        r.Get(c.rxByte);
        r.Get(c.rxDone);
        r.Get(c.rxFreeAt);
        r.Get(c.txFreeAt);
        r.Get(c.txReadyAt);
        r.Get(c.lastLook);
        r.Get(c.errOverflow);
        r.Get(c.errFraming);
        r.Get(c.rtsOut);
        r.Get(c.rxLevel);
        r.Get(c.txLevel);
        r.Get(c.sent);
        r.Get(c.received);
        r.Get(c.lost);
        r.Get(c.rxLow);
        r.Get(c.lowSince);
        r.Get(c.lowFramed);
        r.Get(c.lowPaused);
        r.Get(c.breakIn);
        c.toldValid = false;  // the peer is told the line again at the next change
        c.breakTold = (c.frame & NextUart::kFrameBreak) != 0;  // the peer's own state (its blob) says what it was told
        // a restored ring that is out of range would index outside the arrays
        c.rxHead %= NextUart::kRxFifo;
        c.rxCount = std::min<uint16_t>(c.rxCount, NextUart::kRxFifo);
        c.txHead %= NextUart::kTxFifo;
        c.txCount = std::min<uint8_t>(c.txCount, NextUart::kTxFifo);
    }
    r.Get(u._selected);
    u._selected &= 1;
    r.Get(u._now);
    u._pollClean = false;  // the levels and the counts were replaced
}

// The frame timing field by field: the struct has a padding tail since it carries the 60 Hz flag, and padding bytes are not
// defined (a raw copy made the blob - and its compressed size - differ between compilers). The layout is the one of the
// 8 x uint32 it always was; the flag is derived: the only frames shorter than 61000 T-states are the 60 Hz ones
static void PutTiming(Writer& w, const NextTiming& t)
{
    w.Put(t.frame);
    w.Put(t.line);
    w.Put(t.intStart);
    w.Put(t.intLength);
    w.Put(t.intLine);
    w.Put(t.intHc);
    w.Put(t.minVactive);
    w.Put(t.minHactive);
}
static void GetTiming(Reader& r, NextTiming& t)
{
    r.Get(t.frame);
    r.Get(t.line);
    r.Get(t.intStart);
    r.Get(t.intLength);
    r.Get(t.intLine);
    r.Get(t.intHc);
    r.Get(t.minVactive);
    r.Get(t.minHactive);
    t.sixty = t.frame < 61000;
}

static void SaveInterrupts(Writer& w, const NextInterruptSource& i)
{
    PutTiming(w, i._timing);
    w.Put(i._control);
    w.PutArray(i._nmiReturn);
    w.Put(i._enable0);
    w.Put(i._enableCtc);
    w.Put(i._enableUart);
    w.PutArray(i._dma);
    w.Put(i._lineControl);
    w.Put(i._lineValue);
    w.Put(i._counterOffset);
    w.Put(i._pending);
    w.Put(i._inService);
    w.Put(i._status);
    w.Put(i._statusAt);
    w.Put(i._lastT);
    w.Put(i._pulseOn);
    w.Put(i._pulseFrame);
    w.Put(i._pulseStart);
}
static void LoadInterrupts(Reader& r, NextInterruptSource& i)
{
    GetTiming(r, i._timing);
    r.Get(i._control);
    r.GetArray(i._nmiReturn);
    r.Get(i._enable0);
    r.Get(i._enableCtc);
    r.Get(i._enableUart);
    r.GetArray(i._dma);
    r.Get(i._lineControl);
    r.Get(i._lineValue);
    r.Get(i._counterOffset);
    i._lineStartKnown = false;  // LineStartT is made again from the loaded fields
    r.Get(i._pending);
    r.Get(i._inService);
    r.Get(i._status);
    r.Get(i._statusAt);
    r.Get(i._lastT);
    r.Get(i._pulseOn);
    r.Get(i._pulseFrame);
    r.Get(i._pulseStart);
}

static void SaveI2c(Writer& w, const NextI2c& i)
{
    w.Put(i._scl);
    w.Put(i._sda);
    w.Put(i._slaveSda);
    const Ds1307& d = i._rtc;
    w.PutArray(d._reg);
    w.Put(static_cast<uint8_t>(d._state));
    w.Put(d._lastScl);
    w.Put(d._lastSda);
    w.Put(d._shift);
    w.Put(d._bits);
    w.Put(d._pointer);
    w.Put(d._sdaOut);
    w.Put(d._readMode);
    w.Put(d._pointerSet);
}
static void LoadI2c(Reader& r, NextI2c& i)
{
    r.Get(i._scl);
    r.Get(i._sda);
    r.Get(i._slaveSda);
    Ds1307& d = i._rtc;
    r.GetArray(d._reg);
    uint8_t state = 0;
    r.Get(state);
    d._state = static_cast<Ds1307::State>(state);
    r.Get(d._lastScl);
    r.Get(d._lastSda);
    r.Get(d._shift);
    r.Get(d._bits);
    r.Get(d._pointer);
    r.Get(d._sdaOut);
    r.Get(d._readMode);
    r.Get(d._pointerSet);
}

static void SaveSmall(Writer& w, const NextMultiface& m, const NextDivMmc& d)
{
    w.Put(m._nmiActive);
    w.Put(m._invisible);
    w.Put(m._mfEnable);
    w.Put(d._control);
    w.Put(d._automap);
    w.Put(d._buttonNmi);
}
static void LoadSmall(Reader& r, NextMultiface& m, NextDivMmc& d)
{
    r.Get(m._nmiActive);
    r.Get(m._invisible);
    r.Get(m._mfEnable);
    r.Get(d._control);
    r.Get(d._automap);
    r.Get(d._buttonNmi);
}

static void SaveAudio(Writer& w, const NextAudio* a)
{
    // The three chips through their own TTD serializer (registers, generators, envelope, noise), then what the Next adds: pan, the selected
    // chip, the mode bits and the four DACs, then the render clock. The DC filters are not state (output only)
    for (unsigned i = 0; i < NextAudio::kChips; i++)
    {
        std::vector<uint8_t> chip(a->_chips[i]->TTDStateSize());
        a->_chips[i]->TTDSaveState(chip.data());
        w.PutBytes(chip.data(), chip.size());
    }
    w.PutArray(a->_pan);
    w.Put(a->_selected);
    w.Put(a->_turboSound);
    w.Put(a->_dacEnabled);
    w.Put(a->_ym);
    w.Put(a->_acb);
    w.Put(a->_speakerExcluded);
    w.Put(a->_monoMask);
    w.PutArray(a->_dac);
    w.PutArray(a->_addr);
    w.Put(a->_held);
    // The render clock: the generators tick on a 16 T grid from where the clock started, so the next tick's time
    // and the frame's start are state too (a replay that restarted the clock at its frame start would tick off-grid,
    // and one without a clock until the next frame would skip the frame's ticks)
    w.Put(a->_timeKnown);
    w.Put(a->_tickT);
    w.Put(a->_frameStartT);
}
static void LoadAudio(Reader& r, NextAudio* a)
{
    for (unsigned i = 0; i < NextAudio::kChips; i++)
    {
        std::vector<uint8_t> chip(a->_chips[i]->TTDStateSize());
        r.GetBytes(chip.data(), chip.size());
        a->_chips[i]->TTDLoadState(chip.data());
    }
    r.GetArray(a->_pan);
    r.Get(a->_selected);
    r.Get(a->_turboSound);
    r.Get(a->_dacEnabled);
    r.Get(a->_ym);
    r.Get(a->_acb);
    r.Get(a->_speakerExcluded);
    r.Get(a->_monoMask);
    r.GetArray(a->_dac);
    r.GetArray(a->_addr);
    r.Get(a->_held);
    r.Get(a->_timeKnown);
    r.Get(a->_tickT);
    r.Get(a->_frameStartT);
}

static void SaveSd(Writer& w, const SdCardSpi& card)
{
    std::vector<uint8_t> state(SdCardSpi::STATE_SIZE);
    card.saveState(state.data());
    w.PutBytes(state.data(), state.size());
}
static void LoadSd(Reader& r, SdCardSpi& card)
{
    std::vector<uint8_t> state(SdCardSpi::STATE_SIZE);
    r.GetBytes(state.data(), state.size());
    card.loadState(state.data());
}

static void SaveEsxDos(Writer& w, const NextEsxDos& x)
{
    for (const NextEsxDos::Handle& h : x._handles)
    {
        w.Put(h.kind);
        w.Put(h.mode);
        w.Put(h.filter);
        w.Put(h.headerSize);
        w.Put(h.headerDirty);
        w.Put(h.root);
        w.Put(h.entryOffset);
        w.Put(h.entryLba);
        w.Put(h.position);
        w.Put(h.mapped);
    }
    w.PutArray(x._cwd);
    w.Put(x._caps);
}
static void LoadEsxDos(Reader& r, NextEsxDos& x)
{
    for (NextEsxDos::Handle& h : x._handles)
    {
        r.Get(h.kind);
        r.Get(h.mode);
        r.Get(h.filter);
        r.Get(h.headerSize);
        r.Get(h.headerDirty);
        r.Get(h.root);
        r.Get(h.entryOffset);
        r.Get(h.entryLba);
        r.Get(h.position);
        r.Get(h.mapped);
    }
    r.GetArray(x._cwd);
    x._cwd[sizeof(x._cwd) - 1] = '\0';
    if (x._cwd[0] != '/')
        x._cwd[0] = '/';
    r.Get(x._caps);
}

static void SaveExtendedInput(Writer& w, const NextExtendedInput& e)
{
    w.Put(e.PcKeys());
    w.Put(e.Pad(true));
    w.Put(e.Right());
    w.Put(e.MembraneKeys());
    w.Put(e.ScanIndex());
    for (unsigned age = 0; age < NextExtendedInput::kScanDepth; age++)
        w.Put(e.ScanKeys(age));
}
static void LoadExtendedInput(Reader& r, NextExtendedInput& e)
{
    uint16_t keys = 0, right = 0, membrane = 0;
    uint8_t left = 0;
    r.Get(keys);
    r.Get(left);
    r.Get(right);
    r.Get(membrane);
    e.SetPcKeys(keys);
    e.SetPad(true, left);
    e.SetRight(right);
    e.SetMembraneKeys(membrane);
    uint64_t scan = 0;
    std::array<uint16_t, NextExtendedInput::kScanDepth> scans{};
    r.Get(scan);
    for (uint16_t& keys : scans)
        r.Get(keys);
    e.SetScan(scan, scans);
}

static void SaveDecoder(Writer& w, const PortDecoder_Next& p)
{
    w.Put(p._nr08NoContention);
    w.Put(p._nr08Pending);
    w.Put(p._nr08PendingValue);
    w.Put(p._nr08ApplyAt);
    w.Put(p._nr08PendingFrame);
    w.Put(p._ratio);
    w.Put(p._pendingTiming);
    w.Put(p._context->emulatorState.ula_timing_class);  // the frame family NR #03 chose (48K, 128K, +3, Pentagon)
    w.Put(p._context->emulatorState.ula_sixty_hz);
    w.Put(p._spiSelected);
    w.Put(p._spiRx);
    w.Put(p._spiPending);
    w.Put(p._spiPendingValid);
    w.Put(p._spiBusyUntil);
    w.Put(p._spiBusyRatio);
    w.Put(p._spiTooFast);
}
static void LoadDecoder(Reader& r, PortDecoder_Next& p)
{
    r.Get(p._nr08NoContention);
    r.Get(p._nr08Pending);
    r.Get(p._nr08PendingValue);
    r.Get(p._nr08ApplyAt);
    r.Get(p._nr08PendingFrame);
    r.Get(p._ratio);
    r.Get(p._pendingTiming);
    r.Get(p._context->emulatorState.ula_timing_class);
    r.Get(p._context->emulatorState.ula_sixty_hz);
    r.Get(p._spiSelected);
    r.Get(p._spiRx);
    r.Get(p._spiPending);
    r.Get(p._spiPendingValid);
    r.Get(p._spiBusyUntil);
    r.Get(p._spiBusyRatio);
    r.Get(p._spiTooFast);
}
};

std::vector<uint8_t> NextStateCodec::Save(const PortDecoder_Next& p)
{
    std::vector<uint8_t> image;
    SaveInto(p, image);
    return image;
}

void NextStateCodec::SaveInto(const PortDecoder_Next& p, std::vector<uint8_t>& image)
{
    Writer w(image);
    w.Put(kImageVersion);
    w.Put(p._board->_issue);  // another board is another FPGA image: its state does not load
    Impl::SaveBoard(w, *p._board);
    Impl::SaveMemory(w, *static_cast<const NextMemory*>(p._context->pMemory));
    Impl::SaveVideo(w, p._board->_video);
    Impl::SaveSprites(w, p._board->_sprites);
    Impl::SaveCopper(w, p._board->_copper);
    Impl::SaveDma(w, p._dma);
    Impl::SaveCtc(w, p._ctc);
    Impl::SaveInterrupts(w, *p._interrupts);
    Impl::SaveI2c(w, p._i2c);
    Impl::SaveSmall(w, *p._multiface, *p._divMmc);
    Impl::SaveDecoder(w, p);
    Impl::SaveExtendedInput(w, p._extendedInput);
    if (p._audio)
        Impl::SaveAudio(w, p._audio.get());
    Impl::SaveSd(w, p._sd[0]);
    Impl::SaveSd(w, p._sd[1]);
    Impl::SaveUart(w, p._uart);
    Impl::SaveEsxDos(w, *p._esxDos);
}

bool NextStateCodec::Load(PortDecoder_Next& p, const uint8_t* data, size_t size, size_t imageSize)
{
    // The length is fixed for a machine: an image of another length is another machine's
    if (imageSize == 0)
        imageSize = Save(p).size();
    if (!data || size != imageSize || data[0] != kImageVersion || data[1] != static_cast<uint8_t>(p._board->_issue))
        return false;
    Reader r(data, size);
    uint8_t version = 0;
    r.Get(version);
    NextBoardIssue issue{};
    r.Get(issue);
    Impl::LoadBoard(r, *p._board);
    NextMemory& memory = *static_cast<NextMemory*>(p._context->pMemory);
    Impl::LoadMemory(r, memory);
    Impl::LoadVideo(r, p._board->_video);
    Impl::LoadSprites(r, p._board->_sprites);
    Impl::LoadCopper(r, p._board->_copper);
    Impl::LoadDma(r, p._dma);
    Impl::LoadCtc(r, p._ctc);
    Impl::LoadInterrupts(r, *p._interrupts);
    Impl::LoadI2c(r, p._i2c);
    Impl::LoadSmall(r, *p._multiface, *p._divMmc);
    Impl::LoadDecoder(r, p);
    Impl::LoadExtendedInput(r, p._extendedInput);
    if (p._audio)
        Impl::LoadAudio(r, p._audio.get());
    Impl::LoadSd(r, p._sd[0]);
    Impl::LoadSd(r, p._sd[1]);
    Impl::LoadUart(r, p._uart);
    Impl::LoadEsxDos(r, *p._esxDos);
    // The frame's geometry is the family's (ApplyTiming), the interrupt source holds the timing it was given
    CONFIG& config = p._context->config;
    const NextTiming& timing = p._interrupts->_timing;
    config.frame = timing.frame;
    config.t_line = timing.line;
    config.intstart = timing.intStart;
    config.intlen = timing.intLength;
    p.UpdateUartRoute(false);  // the joystick connector's UART follows NR #0B, which the image holds
    p.SyncPiLine();            // and UART 1's pins NR #A0
    p.ApplySystemClock();      // CLK_28 is NR #11's (and the frame's real time, from config.frame)
    p.ArmDmaBusTurn(p._dma.Active() && p._dma.Mode() == 2);  // a burst block between machine cycles from the first instruction on
    if (p._screenNext)
        p._screenNext->RestartSpriteFrame();  // the next frame start is not the end of a frame the engine ran
    memory.Remap();  // the slot table, the windows and the contention flags follow the image
    return r.Done();
}

void NextStateCodec::AfterRestore(PortDecoder_Next& p)
{
    // The contention follows the frame family, the speed and NR #08 bit 6, all in the image: left as at the moment of the seek, a
    // replay into a frame of another family ran its screen writes on the other pattern (the +3's gate array for the 128K's ULA)
    p.UpdateContention();
    // The CPU's frame length and INT window come from config.frame, which the image's family set after the CPU was restored
    if (Core* core = p._context->pCore)
        if (Z80* z80 = core->GetZ80())
            z80->RecomputeFrameTiming();
}
