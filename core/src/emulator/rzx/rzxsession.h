#pragma once

/// @file rzxsession.h
/// @brief RZX playback and recording on one emulator (design §7-§10, §12).
/// Playback: checks the recording
/// against the machine, loads the start snapshot, installs the player's hooks
/// (IN substitution, the per-step gate, the frame-INT mask), holds the
/// shortcut and live-input locks, and removes everything when playback ends.
///
/// Owned by Emulator (PlayRzx / StopRzx / GetRzxStatus). Play and Stop may be
/// called from any thread: they pause the machine around the change, as a
/// snapshot load does. The end of playback (last frame, strict desync) is
/// handled on the emulation thread.
///
/// Worked example: Play("game.rzx") on a 48K with a recording whose start
/// snapshot is a Z80 v3 of a 128K fails with ModelMismatch and
/// requiredModel "128k"; the caller switches the model (RzxLauncher) and
/// plays again on the new machine.
///
/// Recording (StartRecording / StopRecording): the machine as it is becomes
/// the start snapshot (SZX), the recorder's hooks go in (the IN hook, the
/// per-step gate; the machine's own INT runs), the fast loaders read as off;
/// the stop writes the file. A reset, a snapshot load or the end of the
/// emulator stop it too, with the file written. Playback and recording
/// exclude each other. Worked example: StartRecording("run.rzx") on a 48K,
/// 500 frames run, StopRecording() writes run.rzx with one SZX snapshot and
/// about 500 frames; PlayFile("run.rzx") replays them without a desync.

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "emulator/rzx/rzxplayer.h"
#include "emulator/rzx/rzxrecorder.h"
#include "loaders/rzx/rzxformat.h"
#include "loaders/rzx/rzxsnapshot.h"

class Emulator;
class EmulatorContext;

namespace rzx
{
    enum class PlayError : uint8_t
    {
        None,
        BadFile,             ///< not a readable RZX file
        NoSnapshot,          ///< no start snapshot (embedded or found on disk)
        UnsupportedMachine,  ///< the snapshot's machine, or this machine, cannot play RZX
        ModelMismatch,       ///< the snapshot needs another model: requiredModel
        SnapshotLoadFailed,
        Refused,             ///< the machine cannot take a snapshot now (TTD recording, shutting down)
    };

    const char* PlayErrorName(PlayError error);

    struct PlayResult
    {
        PlayError error = PlayError::None;
        std::string message;
        std::string requiredModel;  ///< ModelMismatch: the model short name (Config::mem_model)
        uint32_t requiredRamKb = 0;

        bool Ok() const
        {
            return error == PlayError::None;
        }
    };

    /// Playback state for every surface
    struct SessionStatus
    {
        bool active = false;      ///< the player's hooks are installed
        bool loaded = false;      ///< a recording was played on this machine (status kept after the end)
        std::string path;         ///< the RZX file, or the name given with the data
        std::string creator;      ///< "Spectaculator 80.3092"
        std::string version;      ///< "0.12"
        std::string snapshot;     ///< "Z80 v3, hardware 4"
        PlayerOptions options;
        PlayerStatus player;

        bool recording = false;   ///< a recording is being made
        std::string recordPath;   ///< the file it goes to (or went to: lastRecording)
        RecorderStatus recorder;  ///< the recording in progress, or the last one
    };

    /// A recording started, or written
    struct RecordResult
    {
        bool ok = false;
        std::string message;  ///< why not, or what was written
        std::string path;
        uint64_t frames = 0;
        uint64_t bytes = 0;   ///< the file's size
    };

    class RzxSession
    {
    public:
        explicit RzxSession(Emulator& emulator);
        ~RzxSession();

        RzxSession(const RzxSession&) = delete;
        RzxSession& operator=(const RzxSession&) = delete;

        /// Parse the file and play it from its start snapshot
        PlayResult PlayFile(const std::string& path, const PlayerOptions& options);
        /// Play a parsed recording; `sourcePath` locates an external start snapshot
        PlayResult Play(std::shared_ptr<const File> file, const std::string& sourcePath,
                        const PlayerOptions& options);
        /// Stop playing; the machine continues live. False when nothing plays
        bool Stop(const std::string& reason = "stopped");

        /// Move the playback to the boundary after `frame` frames: forward by
        /// playing on, back by restoring the nearest keyframe and playing on
        /// from there. Works after the end or a desync too (the playback
        /// resumes). False with `error` when there is nothing to seek in
        bool Seek(uint64_t frame, std::string& error);

        bool IsActive() const;
        SessionStatus Status() const;

        /// Record from the machine's state now into `path` (written at the stop).
        /// Refused while an RZX plays, a TTD session records or replays, or on
        /// a machine RZX does not cover
        RecordResult StartRecording(const std::string& path);
        /// Stop recording and write the file; ok = false when nothing records
        /// or the file could not be written
        RecordResult StopRecording(const std::string& reason = "stopped");
        bool IsRecording() const;
        /// The last file a recording wrote (StopRecording, a reset, a load, or the recording's own end)
        RecordResult LastRecording() const;

        /// Time travel (PeripheralId::RzxPlayback, RZX requirements RZ-F19):
        /// the player's position goes into every checkpoint; a restore puts
        /// the player back there and installs or removes the hooks as the
        /// playback was at that point. False when no recording was played
        /// (save) or the state belongs to another recording (restore)
        bool SaveTtdState(RzxPlayer::SavedState& out, uint64_t& fingerprint) const;
        bool RestoreTtdState(const RzxPlayer::SavedState& saved, uint64_t fingerprint);

        /// The start snapshot a recording plays from (SkoolKit rule: the last
        /// snapshot before the first input block, or the first one with
        /// ignoreLaterSnapshots), with its bytes and extension resolved
        struct StartSnapshot
        {
            std::string extension;
            std::vector<uint8_t> data;
            SnapshotMachine machine;
        };
        static bool ResolveStartSnapshot(const File& file, const std::string& sourcePath,
                                         const PlayerOptions& options, StartSnapshot& snapshot, PlayResult& result);

        /// Whether a machine can replay recordings at all: the ULA frame INT
        /// and IN-only input (requirements §2)
        static bool MachineSupported(EmulatorContext* context, std::string& reason);

    private:
        bool LoadStartSnapshot(const StartSnapshot& snapshot, const std::string& sourcePath, PlayResult& result);
        void Install();
        /// The machine as an SZX image (a keyframe)
        bool CaptureState(std::vector<uint8_t>& out);
        bool RestoreState(const std::vector<uint8_t>& state, std::string& error);
        /// Emulation thread: a snapshot block of the recording replaces the machine
        bool ApplyRecordedSnapshot(const Snapshot& snapshot, uint32_t tstates, std::string& error);
        /// A snapshot block's image (embedded, or the external file next to the RZX) and its extension
        static bool SnapshotBytes(const Snapshot& snapshot, const std::string& sourcePath, std::string& extension,
                                  std::vector<uint8_t>& bytes, std::string& error);
        /// Remove the hooks and restore the machine; idempotent
        void Uninstall();
        /// Emulation thread: the player left Playing
        void OnPlayerEnded(RzxPlayer& player);
        void PostEvent(const std::string& event, const std::string& message);

        /// The machine still (held, or the emulation thread): the recorder stops, its hooks go, the file is written
        RecordResult FinishRecording(const std::string& reason);
        void InstallRecorder();
        void UninstallRecorder();
        /// Emulation thread: the recorder stopped on its own (a frame over the format's limits)
        void OnRecorderEnded(RzxRecorder& recorder);
        void PostRecordEvent(const std::string& event, const std::string& message);

        Emulator& _emulator;
        EmulatorContext* _context;

        mutable std::mutex _mutex;  ///< guards the fields below against Status() from other threads
        std::unique_ptr<RzxPlayer> _player;
        std::shared_ptr<const File> _file;
        std::string _path;
        std::string _snapshotDescription;
        PlayerOptions _options;
        bool _installed = false;
        bool _savedFrameIntMasked = false;

        std::unique_ptr<RzxRecorder> _recorder;
        std::string _recordPath;
        Snapshot _recordSnapshot;        ///< the start snapshot (SZX), taken at the start
        bool _recorderInstalled = false;
        RecordResult _lastRecording;
        RecorderStatus _lastRecorderStatus;
    };
}  // namespace rzx
