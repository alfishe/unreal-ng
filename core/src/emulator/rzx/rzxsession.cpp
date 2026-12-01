#include "emulator/rzx/rzxsession.h"

#include <optional>

#include <atomic>
#include <cctype>
#include <filesystem>
#include <system_error>

#include "3rdparty/message-center/messagecenter.h"
#include "common/filehelper.h"
#include "emulator/config.h"
#include "emulator/cpu/core.h"
#include "emulator/cpu/z80.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/fdc/diskautostart.h"
#include "emulator/notifications.h"
#include "loaders/rzx/rzxreader.h"
#include "loaders/rzx/rzxwriter.h"
#include "loaders/snapshot/szx/loaderszx.h"
#include "loaders/snapshot/szx/szxreader.h"
#include "loaders/snapshot/szx/szxwriter.h"
#include "debugger/ttd/timetravelcontroller.h"
#include "emulator/coordinator/ports.h"

namespace rzx
{
    namespace
    {
        std::string ToUtf8(const std::filesystem::path& path)
        {
            const auto text = path.u8string();
            return std::string(text.begin(), text.end());
        }

        std::string ModelShortName(MEM_MODEL model)
        {
            const TMemModel* entry = Config::FindModelByEnum(model);
            return entry ? entry->ShortName : std::string("?");
        }

        std::string MachineName(MEM_MODEL model, uint32_t ramKb)
        {
            std::string name = ModelShortName(model);
            if (model == MM_PENTAGON && ramKb != 128)
                name += " (" + std::to_string(ramKb) + "K)";
            return name;
        }

        bool ReadWholeFile(const std::string& path, std::vector<uint8_t>& bytes)
        {
            if (!FileHelper::FileExists(path))
                return false;
            const size_t size = FileHelper::GetFileSize(path);
            bytes.resize(size);
            return size == 0 || FileHelper::ReadFileToBuffer(path, bytes.data(), size) == size;
        }
    }  // namespace

    const char* PlayErrorName(PlayError error)
    {
        switch (error)
        {
            case PlayError::None: return "none";
            case PlayError::BadFile: return "bad_file";
            case PlayError::NoSnapshot: return "no_snapshot";
            case PlayError::UnsupportedMachine: return "unsupported_machine";
            case PlayError::ModelMismatch: return "model_mismatch";
            case PlayError::SnapshotLoadFailed: return "snapshot_load_failed";
            case PlayError::Refused: return "refused";
        }
        return "?";
    }

    RzxSession::RzxSession(Emulator& emulator) : _emulator(emulator), _context(emulator.GetContext())
    {
    }

    RzxSession::~RzxSession()
    {
        // The emulator goes (its loop no longer steps): a recording keeps what it has
        if (IsRecording())
            FinishRecording("the emulator closed");
        UninstallRecorder();
        Uninstall();
    }

    bool RzxSession::MachineSupported(EmulatorContext* context, std::string& reason)
    {
        if (!context || !context->pCore || !context->pCore->GetZ80())
        {
            reason = "no machine";
            return false;
        }
        // The INT comes from the ULA frame pulse on every machine RZX was
        // recorded on; machine-owned INT logic (TSConf, Sprinter) cannot be
        // replaced by the recorded schedule
        if (context->HasStepWork(EmulatorContext::kStepWorkInterruptSource))
        {
            reason = "this machine's interrupt is not the ULA frame interrupt";
            return false;
        }
        switch (context->config.mem_model)
        {
            case MM_SPECTRUM48:
            case MM_SPECTRUM128:
            case MM_PLUS2:
            case MM_PLUS2A:
            case MM_PLUS3:
            case MM_PENTAGON:
            case MM_SCORP:
                return true;
            default:
                reason = Config::GetModelFullName(context->config.mem_model) +
                         " is not supported for RZX playback (48K, 128K, +2, +2A, +3, Pentagon, Scorpion)";
                return false;
        }
    }

    bool RzxSession::SnapshotBytes(const Snapshot& snapshot, const std::string& sourcePath, std::string& extension,
                                   std::vector<uint8_t>& bytes, std::string& error)
    {
        extension = snapshot.extension;
        if (snapshot.external)
        {
            // Next to the RZX first, then the stored name as it is
            std::vector<std::string> candidates;
            if (!sourcePath.empty())
            {
                const std::filesystem::path folder = FileHelper::ToFsPath(sourcePath).parent_path();
                const std::string name = ToUtf8(FileHelper::ToFsPath(snapshot.externalName).filename());
                candidates.push_back(FileHelper::PathCombine(ToUtf8(folder), name));
            }
            candidates.push_back(snapshot.externalName);

            bool found = false;
            for (const std::string& candidate : candidates)
            {
                if (ReadWholeFile(candidate, bytes))
                {
                    found = true;
                    if (extension.empty())
                        extension = FileHelper::GetFileExtension(candidate);
                    break;
                }
            }
            if (!found)
            {
                error = "external snapshot '" + snapshot.externalName + "' not found";
                return false;
            }
        }
        else
        {
            bytes = snapshot.data;
        }

        for (char& c : extension)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        if (extension == "zxs")
            extension = "szx";
        return true;
    }

    bool RzxSession::ResolveStartSnapshot(const File& file, const std::string& sourcePath,
                                          const PlayerOptions& options, StartSnapshot& snapshot,
                                          PlayResult& result)
    {
        // SkoolKit: each snapshot before the first input block replaces the
        // previous one, unless later snapshots are ignored
        const Snapshot* start = nullptr;
        for (const BlockRef& ref : file.order)
        {
            if (ref.type == BlockType::Input)
                break;
            if (start == nullptr || !options.ignoreLaterSnapshots)
                start = &file.snapshots[ref.index];
        }
        if (start == nullptr || file.order.empty() || file.order.front().type != BlockType::Snapshot)
        {
            result.error = PlayError::NoSnapshot;
            result.message = "the recording has no start snapshot before its first input block";
            return false;
        }

        std::string error;
        if (!SnapshotBytes(*start, sourcePath, snapshot.extension, snapshot.data, error))
        {
            result.error = PlayError::NoSnapshot;
            result.message = error;
            return false;
        }

        if (!DetectSnapshotMachine(snapshot.extension, snapshot.data, snapshot.machine, error))
        {
            result.error = PlayError::UnsupportedMachine;
            result.message = "start snapshot: " + error;
            return false;
        }
        return true;
    }

    PlayResult RzxSession::PlayFile(const std::string& path, const PlayerOptions& options)
    {
        PlayResult result;
        auto file = std::make_shared<File>();
        std::string error;
        const std::string absolutePath = FileHelper::AbsolutePath(path);
        if (!RzxReader::ParseFile(absolutePath, *file, error))
        {
            result.error = PlayError::BadFile;
            result.message = error;
            PostEvent("failed", error);
            return result;
        }
        return Play(file, absolutePath, options);
    }

    PlayResult RzxSession::Play(std::shared_ptr<const File> file, const std::string& sourcePath,
                                const PlayerOptions& options)
    {
        PlayResult result;
        if (!file)
        {
            result.error = PlayError::BadFile;
            result.message = "no recording";
            return result;
        }

        std::string reason;
        if (!MachineSupported(_context, reason))
        {
            result.error = PlayError::UnsupportedMachine;
            result.message = reason;
            PostEvent("failed", reason);
            return result;
        }
        if (IsRecording())
        {
            result.error = PlayError::Refused;
            result.message = "an RZX recording is being made: stop it first";
            PostEvent("failed", result.message);
            return result;
        }

        StartSnapshot start;
        if (!ResolveStartSnapshot(*file, sourcePath, options, start, result))
        {
            PostEvent("failed", result.message);
            return result;
        }

        const CONFIG& config = _context->config;
        if (!MachineMatches(start.machine, config.mem_model, config.ramsize))
        {
            result.error = PlayError::ModelMismatch;
            result.requiredModel = ModelShortName(start.machine.model);
            result.requiredRamKb = start.machine.ramKb;
            result.message = "the recording was made on a " + MachineName(start.machine.model, start.machine.ramKb) +
                             " (" + start.machine.description + "); this machine is a " +
                             MachineName(config.mem_model, config.ramsize) + ": switch the model first";
            PostEvent("failed", result.message);
            return result;
        }

        for (const InputBlock& input : file->inputs)
        {
            if (input.protectedFrames)
            {
                result.error = PlayError::BadFile;
                result.message = "the recording has protected (encrypted) input frames";
                PostEvent("failed", result.message);
                return result;
            }
        }

        // The machine stays still from the snapshot load to the hooks: no
        // instruction may run live in between
        // The CPU held (Emulator::CpuHold): the pause is left as it was, nothing is broadcast
        std::optional<Emulator::CpuHold> hold;
        hold.emplace(_emulator, "rzx play");

        // A previous playback ends first (its player may still be installed)
        Uninstall();

        if (!LoadStartSnapshot(start, sourcePath, result))
        {
            hold.reset();
            PostEvent("failed", result.message);
            return result;
        }

        auto player = std::make_unique<RzxPlayer>(file, options);
        std::string error;
        if (!player->Start(error))
        {
            result.error = PlayError::BadFile;
            result.message = error;
            hold.reset();
            PostEvent("failed", error);
            return result;
        }
        player->onEnded = [this](RzxPlayer& ended) { OnPlayerEnded(ended); };
        player->captureState = [this](std::vector<uint8_t>& out) { return CaptureState(out); };
        player->applySnapshot = [this](const Snapshot& snapshot, uint32_t tstates, std::string& error) {
            return ApplyRecordedSnapshot(snapshot, tstates, error);
        };

        // The first frame starts where the recording's T-state counter says,
        // counted from its INT (Fuse writes it; SkoolKit ignores it). The CPU
        // path does not depend on it; the raster alignment does
        const InputBlock& first = file->inputs.front();
        Z80& cpu = *_context->pCore->GetZ80();
        const uint32_t frameLength = _context->config.frame;
        if (frameLength > 0 && first.tstates < frameLength)
        {
            cpu.t = LoaderSZX::FramePositionFromIntCount(_context, first.tstates);
            _emulator.RestartFrame();
        }

        {
            std::lock_guard<std::mutex> lock(_mutex);
            _player = std::move(player);
            _file = file;
            _path = sourcePath;
            _snapshotDescription = start.machine.description;
            _options = options;
        }
        Install();

        // Keyframe 0: the start, so a seek can always go back to the beginning
        _player->MaybeKeyframe();

        PostEvent("started", _file->hasCreator ? "recorded with " + _file->creator.name : std::string());
        hold.reset();
        return result;
    }

    bool RzxSession::LoadStartSnapshot(const StartSnapshot& snapshot, const std::string& sourcePath,
                                       PlayResult& result)
    {
        // From memory, reported as the RZX file it came from
        if (!_emulator.LoadSnapshotData(snapshot.data, snapshot.extension, sourcePath))
        {
            result.error = PlayError::SnapshotLoadFailed;
            result.message = "the start snapshot (" + snapshot.extension + ") did not load";
            return false;
        }
        return true;
    }

    bool RzxSession::ApplyRecordedSnapshot(const Snapshot& snapshot, uint32_t tstates, std::string& error)
    {
        // Emulation thread, at the RZX frame boundary before the next input
        // block (design §7, RZ-F9): the machine is replaced as the recording
        // says, the playback goes on (frame numbering, keyframes, hooks kept)
        std::string extension;
        std::vector<uint8_t> bytes;
        if (!SnapshotBytes(snapshot, _path, extension, bytes, error))
            return false;
        SnapshotMachine machine;
        if (!DetectSnapshotMachine(extension, bytes, machine, error))
            return false;
        const CONFIG& config = _context->config;
        if (!MachineMatches(machine, config.mem_model, config.ramsize))
        {
            error = "the recording goes on on another machine (" + machine.description + ")";
            return false;
        }

        // A snapshot replaces the machine: a machine operation, a snapshot load to the rules (D42, D43): the TTD
        // session ends at the change, its history stays
        coordinator::MachineOp op;
        op.kind = coordinator::OpKind::RzxRestore;
        op.summary = "snapshot block (" + extension + ")";
        op.sessionReason = "rzx-snapshot";
        auto apply = [&](coordinator::OpStage& stage) {
            stage.CommitPoint();
            if (_emulator.ApplySnapshotData(bytes, extension, stage.error))
                return true;
            error = stage.error;
            return false;
        };
        const coordinator::OpResult applied = coordinator::RunCommit(_context->pMachineOps, std::move(op), apply);
        if (!applied.Ok())
        {
            if (error.empty())
                error = applied.reason;
            return false;
        }

        // The loaders reset the CPU: the playback keeps the frame INT masked
        Z80& cpu = *_context->pCore->GetZ80();
        cpu.frameIntMasked = true;
        cpu.int_pending = false;
        if (_context->config.frame > 0 && tstates < _context->config.frame)
            cpu.t = LoaderSZX::FramePositionFromIntCount(_context, tstates);
        _emulator.RestartFrame();

        PostEvent("snapshot", extension + " snapshot applied (" + machine.description + ")");
        return true;
    }

    bool RzxSession::Stop(const std::string& reason)
    {
        if (!IsActive())
            return false;

        // The CPU held (Emulator::CpuHold): the pause is left as it was, nothing is broadcast
        std::optional<Emulator::CpuHold> hold;
        hold.emplace(_emulator, "rzx stop");
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_player)
            {
                _player->Stop(reason);
                _player->ClearKeyframes();  // no seeking after a stop: the memory goes
            }
        }
        Uninstall();
        if (ttd::ITimeTravelHooks* ttd = _context->pTimeTravelHooks)
            ttd->NoteReplaySource(ttd::TTDReplaySource::LiveInput);
        PostEvent("stopped", reason);
        hold.reset();
        return true;
    }

    bool RzxSession::CaptureState(std::vector<uint8_t>& out)
    {
        szx::Stage stage;
        std::string error;
        if (!LoaderSZX::Capture(_context, stage, error))
            return false;
        out = SzxWriter::Write(stage);
        return !out.empty();
    }

    bool RzxSession::RestoreState(const std::vector<uint8_t>& state, std::string& error)
    {
        szx::Stage stage;
        if (!SzxReader::Parse(state.data(), state.size(), stage, error))
            return false;
        szx::Report report;
        if (!LoaderSZX::Commit(_context, stage, report, error))
            return false;
        _emulator.RestartFrame();
        return true;
    }

    bool RzxSession::Seek(uint64_t frame, std::string& error)
    {
        RzxPlayer* player = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            player = _player.get();
        }
        if (!player)
        {
            error = "no RZX recording played on this machine";
            return false;
        }
        const uint64_t total = player->Status().totalFrames;
        if (frame > total)
            frame = total;

        // The CPU held (Emulator::CpuHold): the pause is left as it was, nothing is broadcast
        std::optional<Emulator::CpuHold> hold;
        hold.emplace(_emulator, "rzx seek");

        bool ok = true;
        const bool forward = player->IsPlaying() && frame >= player->FramesDone();
        if (!forward)
        {
            // The latest keyframe that leaves frame `frame` to be played: one
            // taken at a boundary holds the frame before it done but not ended
            const Keyframe* keyframe = player->Keyframes().AtOrBefore(frame == 0 ? 0 : frame - 1);
            if (!keyframe)
            {
                error = "no keyframe to seek back from (keyframes are off)";
                ok = false;
            }
            else
            {
                // A seek back replaces the machine: a machine operation, a snapshot load to the rules (D42, D43):
                // the TTD session ends at the change, its history stays. Forward the playback just plays on
                const Keyframe copy = *keyframe;  // the store may thin while playing on
                coordinator::MachineOp op;
                op.kind = coordinator::OpKind::RzxRestore;
                op.summary = "seek to frame " + std::to_string(frame);
                op.sessionReason = "rzx-seek";
                auto restore = [&](coordinator::OpStage& stage) {
                    stage.CommitPoint();
                    Uninstall();
                    if (RestoreState(copy.state, stage.error) && player->SeekCursor(copy.cursor))
                    {
                        Install();
                        return true;
                    }
                    if (stage.error.empty())
                        stage.error = "the keyframe did not restore";
                    return false;
                };
                const coordinator::OpResult restored =
                    coordinator::RunCommit(_context->pMachineOps, std::move(op), restore);
                ok = restored.Ok();
                if (!ok)
                    error = restored.reason;
            }
        }

        // Play on to the target (at full speed, on this thread, the machine paused)
        if (ok && frame > player->FramesDone())
        {
            EmulatorContext* context = _context;
            _emulator.RunUntilCondition(
                [context, player, frame](const Z80State&) {
                    return context->rzxPlayer == nullptr || player->FramesDone() >= frame;
                },
                0, false);
        }

        if (ok)
            PostEvent("seek", "frame " + std::to_string(player->FramesDone()));
        hold.reset();
        return ok;
    }

    bool RzxSession::SaveTtdState(RzxPlayer::SavedState& out, uint64_t& fingerprint) const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_player)
            return false;
        out = _player->Save();
        fingerprint = _player->Fingerprint();
        return true;
    }

    bool RzxSession::RestoreTtdState(const RzxPlayer::SavedState& saved, uint64_t fingerprint)
    {
        // The control thread, the machine paused (a seek); the CPU is already restored
        RzxPlayer* player = nullptr;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            player = _player.get();
        }
        if (!player || player->Fingerprint() != fingerprint || !player->Restore(saved))
            return false;
        if (saved.state == PlayerState::Playing)
            Install();
        else
            Uninstall();
        return true;
    }

    bool RzxSession::IsActive() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _installed;
    }

    SessionStatus RzxSession::Status() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        SessionStatus status;
        status.active = _installed;
        status.loaded = _player != nullptr;
        status.path = _path;
        status.options = _options;
        status.snapshot = _snapshotDescription;
        if (_file)
        {
            status.version = _file->VersionText();
            if (_file->hasCreator)
                status.creator = _file->creator.name + " " + std::to_string(_file->creator.major) + "." +
                                 std::to_string(_file->creator.minor);
        }
        if (_player)
            status.player = _player->Status();
        status.recording = _recorderInstalled;
        status.recordPath = _recordPath;
        status.recorder = _recorder ? _recorder->Status() : _lastRecorderStatus;
        return status;
    }

    RecordResult RzxSession::StartRecording(const std::string& path)
    {
        RecordResult result;
        if (path.empty())
        {
            result.message = "no file name for the recording";
            return result;
        }
        result.path = FileHelper::AbsolutePath(path);
        if (IsRecording())
        {
            result.message = "already recording to " + _recordPath;
            return result;
        }
        if (IsActive())
        {
            result.message = "an RZX recording plays: stop the playback first";
            return result;
        }
        std::string reason;
        if (!MachineSupported(_context, reason))
        {
            result.message = reason;
            return result;
        }
        if (ttd::ITimeTravelHooks* ttd = _context->pTimeTravelHooks; ttd && (ttd->IsRecording() || ttd->IsReplayActive()))
        {
            result.message = "TTD is recording or replaying history: stop it first";
            return result;
        }
        const std::filesystem::path folder = FileHelper::ToFsPath(result.path).parent_path();
        std::error_code ec;
        if (!folder.empty() && !std::filesystem::is_directory(folder, ec))
        {
            result.message = "folder not found: " + FileHelper::FromFsPath(folder);
            return result;
        }

        // The machine stays still from the start snapshot to the hooks
        // The CPU held (Emulator::CpuHold): the pause is left as it was, nothing is broadcast
        std::optional<Emulator::CpuHold> hold;
        hold.emplace(_emulator, "rzx record");

        Snapshot snapshot;
        snapshot.extension = "szx";
        snapshot.compressed = true;
        if (!CaptureState(snapshot.data))
        {
            result.message = "the machine state could not be captured as SZX";
            return result;
        }

        // The input block starts where the snapshot does, counted from the INT; a start inside the INT pulse leaves
        // that pulse alone (the snapshot holds whether its interrupt was taken)
        Z80& cpu = *_context->pCore->GetZ80();
        auto recorder = std::make_unique<RzxRecorder>(LoaderSZX::IntCountFromFramePosition(_context, cpu.t));
        recorder->pulseHandled = cpu.InIntPulse(cpu.t);
        recorder->onEnded = [this](RzxRecorder& ended) { OnRecorderEnded(ended); };
        {
            std::lock_guard<std::mutex> lock(_mutex);
            _recorder = std::move(recorder);
            _recordPath = result.path;
            _recordSnapshot = std::move(snapshot);
            _lastRecorderStatus = {};
        }
        InstallRecorder();

        result.ok = true;
        result.message = "recording to " + result.path;
        PostRecordEvent("record-started", result.path);
        hold.reset();
        return result;
    }

    RecordResult RzxSession::StopRecording(const std::string& reason)
    {
        if (!IsRecording())
        {
            RecordResult result;
            result.message = "no RZX recording is being made";
            return result;
        }
        // The CPU held (Emulator::CpuHold): the pause is left as it was, nothing is broadcast
        std::optional<Emulator::CpuHold> hold;
        hold.emplace(_emulator, "rzx record stop");
        RecordResult result = FinishRecording(reason);
        hold.reset();
        return result;
    }

    bool RzxSession::IsRecording() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _recorderInstalled;
    }

    RecordResult RzxSession::LastRecording() const
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _lastRecording;
    }

    RecordResult RzxSession::FinishRecording(const std::string& reason)
    {
        RzxRecorder* recorder = nullptr;
        File file;
        RecordResult result;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            recorder = _recorder.get();
            result.path = _recordPath;
            if (recorder)
                file.snapshots.push_back(_recordSnapshot);
        }
        if (!recorder)
        {
            result.message = "no RZX recording is being made";
            return result;
        }
        UninstallRecorder();
        recorder->Stop();
        const RecorderStatus status = recorder->Status();

        file.major = 0;
        file.minor = 12;
        file.hasCreator = true;
        file.creator = {"Unreal-NG", 1, 0};
        file.inputs.push_back(recorder->TakeBlock());
        file.order = {{BlockType::Snapshot, 0}, {BlockType::Input, 0}};

        std::string error;
        result.frames = status.frames;
        const std::string why = status.stopReason.empty() ? reason : status.stopReason;
        if (RzxWriter::WriteFile(file, result.path, error))
        {
            result.ok = true;
            result.bytes = FileHelper::GetFileSize(result.path);
            result.message = std::to_string(status.frames) + " frames written to " + result.path + " (" + why + ")";
        }
        else
        {
            result.message = "the recording was not written: " + error;
        }
        {
            // The recorder stays (the emulation thread may be inside its step when it ended on its own): a new
            // recording replaces it
            std::lock_guard<std::mutex> lock(_mutex);
            _lastRecorderStatus = status;
            _lastRecording = result;
        }
        PostRecordEvent(result.ok ? "record-stopped" : "record-failed", result.message);
        return result;
    }

    void RzxSession::InstallRecorder()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_recorderInstalled || !_recorder)
            return;
        // The shortcuts that change the CPU path stay out of the recording, as they do of a playback: the disk
        // autostart rewrite is disarmed; fast tape / turbo tape / fast disk read as off while rzxRecorder is set
        if (_context->pDiskAutostart)
            _context->pDiskAutostart->Disarm();
        _context->rzxRecorder = _recorder.get();
        _context->rzxIn = _recorder.get();
        _context->SetStepWork(EmulatorContext::kStepWorkRzxRecord, true);
        _recorderInstalled = true;
    }

    void RzxSession::UninstallRecorder()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_recorderInstalled)
            return;
        _context->SetStepWork(EmulatorContext::kStepWorkRzxRecord, false);
        _context->rzxRecorder = nullptr;
        _context->rzxIn = nullptr;
        _recorderInstalled = false;
    }

    void RzxSession::OnRecorderEnded(RzxRecorder& recorder)
    {
        // Emulation thread, at the end of a step: the machine goes on live, the file keeps what was recorded
        FinishRecording(recorder.Status().stopReason);
    }

    void RzxSession::PostRecordEvent(const std::string& event, const std::string& message)
    {
        uint64_t frames = 0;
        std::string path;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            frames = _recorder ? _recorder->Status().frames : 0;
            path = _recordPath;
        }
        MessageCenter::DefaultMessageCenter().Post(
            NC_RZX_PLAYBACK, new RzxPlaybackPayload(_emulator.GetId(), event, message, frames, 0, path));
    }

    void RzxSession::Install()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (_installed || !_player)
            return;

        Z80& cpu = *_context->pCore->GetZ80();

        // The recorded schedule replaces the machine's frame INT (design §5)
        _savedFrameIntMasked = cpu.frameIntMasked;
        cpu.frameIntMasked = true;
        cpu.int_pending = false;

        // Shortcuts that change the CPU path: the disk autostart rewrite is
        // disarmed here; fast tape / turbo tape / fast disk read as off while
        // rzxPlayer is set (FeatureManager)
        if (_context->pDiskAutostart)
            _context->pDiskAutostart->Disarm();

        _context->rzxPlayer = _player.get();
        _context->rzxIn = _player.get();
        _context->SetStepWork(EmulatorContext::kStepWorkRzx, true);
        _installed = true;
    }

    void RzxSession::Uninstall()
    {
        std::lock_guard<std::mutex> lock(_mutex);
        if (!_installed)
            return;

        _context->SetStepWork(EmulatorContext::kStepWorkRzx, false);
        _context->rzxPlayer = nullptr;
        _context->rzxIn = nullptr;
        if (_context->pCore && _context->pCore->GetZ80())
            _context->pCore->GetZ80()->frameIntMasked = _savedFrameIntMasked;
        _installed = false;
    }

    void RzxSession::OnPlayerEnded(RzxPlayer& player)
    {
        // Emulation thread, at the end of a step: the machine continues live
        const PlayerStatus status = player.Status();
        Uninstall();
        if (ttd::ITimeTravelHooks* ttd = _context->pTimeTravelHooks)
            ttd->NoteReplaySource(ttd::TTDReplaySource::LiveInput);

        switch (status.state)
        {
            case PlayerState::Finished:
                PostEvent("finished", std::to_string(status.frame) + " frames played");
                break;
            case PlayerState::Desynced:
                PostEvent("desync", status.stopReason);
                break;
            default:
                PostEvent("stopped", status.stopReason);
                break;
        }
    }

    void RzxSession::PostEvent(const std::string& event, const std::string& message)
    {
        PlayerStatus status;
        {
            std::lock_guard<std::mutex> lock(_mutex);
            if (_player)
                status = _player->Status();
        }
        MessageCenter::DefaultMessageCenter().Post(
            NC_RZX_PLAYBACK, new RzxPlaybackPayload(_emulator.GetId(), event, message, status.frame,
                                                    status.totalFrames, _path));
    }
}  // namespace rzx
