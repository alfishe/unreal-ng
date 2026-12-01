#pragma once

/// @file rzxrecorder.h
/// @brief RZX recording on the emulation thread (design §12, RZ-F16): the IN
/// values and fetch counts of every interrupt interval, as the frames an
/// RzxPlayer replays. The same hooks as playback (Z80::in through IRzxInTap,
/// the R-delta fetch count and the frame boundary in
/// Z80::StepInstructionWithWork); the machine's own frame interrupt runs.
///
/// A frame is closed where the player will end it, at an instruction boundary:
///   - the CPU accepts a maskable interrupt: the frame ends before that step
///     (the acknowledge is no fetch), the player forces the interrupt there;
///   - the INT pulse is on and IFF1 is clear at a boundary (not after a DD / FD
///     prefix): the frame ends there without an interrupt, once per pulse;
///     an EI later in the same pulse lets the CPU accept it: one more frame.
/// Worked example: a program that runs `DI : loop: IN A,(#FE) : JR loop`
/// gives one frame per video frame, each closed at the first boundary inside
/// the pulse, with about 69888 / 23 IN values of #BF / #FF and twice as many
/// fetches; frames with the same IN values are stored as repeats.

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>

#include "emulator/rzx/rzxintap.h"
#include "loaders/rzx/rzxformat.h"

namespace rzx
{
    struct RecorderStatus
    {
        bool recording = false;     ///< frames are being recorded
        uint64_t frames = 0;        ///< frames closed
        uint64_t interrupts = 0;    ///< of them, closed by an accepted interrupt
        uint64_t repeated = 0;      ///< of them, stored as a repeat of the frame before
        uint64_t inValues = 0;      ///< IN values stored (repeats not counted)
        std::string stopReason;     ///< why it stopped on its own ("" while recording, or after Stop)
    };

    class RzxRecorder final : public IRzxInTap
    {
    public:
        /// `tstates`: the T-states since the INT at the start (the input block's
        /// field: the player starts its first frame there)
        explicit RzxRecorder(uint32_t tstates);

        uint8_t OnIn(uint16_t, uint8_t deviceValue, uint16_t) override
        {
            if (_recording) [[likely]]
                _block.inValues.push_back(deviceValue);
            return deviceValue;
        }

        /// R increments of the step just executed (acknowledge excluded)
        void AddFetches(uint32_t fetches)
        {
            _fetches += fetches;
        }

        /// Close the current frame at this boundary; `interrupt`: the CPU takes
        /// the interrupt now. A frame over the format's limits ends the recording
        void CloseFrame(bool interrupt);

        /// The INT pulse at this boundary was dealt with (a frame closed in it,
        /// or none to close): the CPU clears it outside the pulse
        bool pulseHandled = false;

        bool IsRecording() const
        {
            return _recording;
        }
        /// The recording stopped on its own and the owner was not told yet: the
        /// CPU calls NotifyEnded() at the end of the step
        bool EndPending() const
        {
            return !_recording && !_endNotified;
        }
        void NotifyEnded();
        /// Called once on the emulation thread when the recording stops on its own
        std::function<void(RzxRecorder&)> onEnded;

        /// Stop recording (the machine paused, or the emulation thread); the
        /// frame in progress is closed when it has anything in it
        void Stop();
        /// End the recording here for `reason` (something RZX cannot hold, as an NMI): the frame in
        /// progress is dropped, the file ends at the last boundary; the owner is told (onEnded)
        void Abort(const std::string& reason)
        {
            if (_recording)
                Fail(reason);
        }

        /// The frames recorded so far as an input block (after Stop: all of them)
        InputBlock TakeBlock();

        /// Thread-safe copy, published once per frame
        RecorderStatus Status() const;

    private:
        void Fail(const std::string& reason);
        void Publish();

        InputBlock _block;
        uint32_t _frameStart = 0;   ///< first IN value of the frame in progress
        uint32_t _fetches = 0;
        bool _recording = true;
        bool _endNotified = false;
        uint64_t _interrupts = 0;
        uint64_t _repeated = 0;
        std::string _stopReason;

        mutable std::mutex _statusMutex;
        RecorderStatus _published;
    };
}  // namespace rzx
