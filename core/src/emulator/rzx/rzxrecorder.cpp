#include "emulator/rzx/rzxrecorder.h"

#include <algorithm>
#include <cstring>

namespace rzx
{
    namespace
    {
        /// IN values stored at most (the reader's bound on an input block, frame headers aside)
        constexpr size_t kMaxInValues = kMaxInputBlockSize / 2;
    }

    RzxRecorder::RzxRecorder(uint32_t tstates)
    {
        _block.tstates = tstates;
        _block.compressed = true;
        Publish();
    }

    void RzxRecorder::CloseFrame(bool interrupt)
    {
        if (!_recording)
            return;
        const size_t count = _block.inValues.size() - _frameStart;
        if (_fetches > 0xFFFF)
        {
            Fail("a frame of " + std::to_string(_fetches) +
                 " fetches: over the format's 65535 (the CPU runs too fast for RZX)");
            return;
        }
        if (count >= kRepeatFrame)
        {
            Fail("a frame of " + std::to_string(count) + " IN values: over the format's 65534");
            return;
        }
        if (_block.inValues.size() > kMaxInValues)
        {
            Fail("the recording reached " + std::to_string(_block.inValues.size()) + " IN values");
            return;
        }

        Frame frame;
        frame.fetchCount = static_cast<uint16_t>(_fetches);
        frame.inCount = static_cast<uint16_t>(count);
        frame.inOffset = _frameStart;
        // The same IN values as the frame before: stored as a repeat (RZX IN counter 65535)
        if (count > 0 && !_block.frames.empty())
        {
            const Frame& previous = _block.frames.back();
            if (previous.inCount == count &&
                std::memcmp(_block.inValues.data() + previous.inOffset, _block.inValues.data() + _frameStart, count) == 0)
            {
                frame.inOffset = previous.inOffset;
                frame.repeated = true;
                _block.inValues.resize(_frameStart);
                _repeated++;
            }
        }
        _block.frames.push_back(frame);
        _frameStart = static_cast<uint32_t>(_block.inValues.size());
        _fetches = 0;
        if (interrupt)
            _interrupts++;
        Publish();
    }

    void RzxRecorder::Fail(const std::string& reason)
    {
        // The frame in progress is dropped: the recording ends at the last frame boundary
        _block.inValues.resize(_frameStart);
        _fetches = 0;
        _recording = false;
        _stopReason = reason;
        Publish();
    }

    void RzxRecorder::NotifyEnded()
    {
        if (_endNotified)
            return;
        _endNotified = true;
        if (onEnded)
            onEnded(*this);
    }

    void RzxRecorder::Stop()
    {
        if (!_recording)
            return;
        // The frame in progress ends here: the player finishes at this boundary
        if (_fetches > 0 || _block.inValues.size() > _frameStart)
            CloseFrame(false);
        _recording = false;
        _endNotified = true;  // stopped by the owner: nothing to tell it
        Publish();
    }

    InputBlock RzxRecorder::TakeBlock()
    {
        return _block;
    }

    RecorderStatus RzxRecorder::Status() const
    {
        std::lock_guard<std::mutex> lock(_statusMutex);
        return _published;
    }

    void RzxRecorder::Publish()
    {
        std::lock_guard<std::mutex> lock(_statusMutex);
        _published.recording = _recording;
        _published.frames = _block.frames.size();
        _published.interrupts = _interrupts;
        _published.repeated = _repeated;
        _published.inValues = _block.inValues.size();
        _published.stopReason = _stopReason;
    }
}  // namespace rzx
