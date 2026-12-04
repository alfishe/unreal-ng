// Plays a scenario on a device: input -> navigation / actions, the current menu -> key images and the strip.
// One thread (step / run) owns the device: it reads input and performs every write (macOS hidapi delivers no input
// when another thread writes the same handle). Actions run on a worker thread, one at a time, FIFO.
#pragma once
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "sdb/actions.h"
#include "sdb/device.h"
#include "sdb/navigator.h"
#include "sdb/surfacereadouts.h"
#include "sdb/valueface.h"

namespace sdb::scn
{

struct RuntimeOptions
{
    bool syncActions = false;  // run actions inside step() (tests); otherwise on the worker thread
    bool dryRun = false;       // log actions instead of running them (navigation still works)
    int holdMs = 600;          // back key held this long = home; a key with `long` held this long = its long step
    // runs the `action` kind for the system host; null = its REST fallback (sdb/actionexec.h). The daemon's surface
    // client sets its own here.
    std::shared_ptr<ActionExecutor> executor{};
    int readoutPollMs = 250;  // state-bound faces: how often the host is asked for readouts nobody pushes
};

class Runtime
{
public:
    // `host` null = the system host (WebAPI, shell, ...). The device must outlive the runtime.
    Runtime(Device& dev, Scenario s, std::unique_ptr<ActionHost> host = nullptr, RuntimeOptions opt = {});
    ~Runtime();
    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    // One iteration of the device thread: read input (up to timeoutMs), handle it, render what changed.
    void Step(int timeoutMs);
    // step() until `stop` is set; starts the action worker.
    void Run(const std::atomic<bool>& stop);

    // Thread-safe controls (API, file watcher). They are applied by the device thread on its next step.
    void Reload(Scenario s);
    void Inject(const Event& e);                                          // as if the device sent it
    bool PressNode(const std::string& id, std::string* error = nullptr);  // a key on the current page
    void Navigate(const json& request);                                   // {to: back|home|node, node}
    void SetBrightness(int percent);                                      // 0..100, sent on the next step
    [[nodiscard]] int Brightness() const;
    // The device: there or unplugged (it reconnects underneath, the runtime goes on), and a reconnect on purpose.
    [[nodiscard]] bool Connected() const
    {
        return _dev.Connected();
    }
    bool Reconnect(std::chrono::milliseconds away)
    {
        return _dev.Reconnect(away);
    }
    // Everything posted so far (Inject, PressNode, Navigate, Reload), for a caller that answers once the device thread
    // has applied it (the /press and /navigate routes): Wait returns true after the step that handled it, false on
    // the timeout or when the runtime is gone first. The ticket may outlive the runtime.
    class Ticket
    {
    public:
        bool Wait(std::chrono::milliseconds timeout) const;

    private:
        friend class Runtime;
        struct Signal
        {
            std::mutex m;
            std::condition_variable cv;
            std::uint64_t applied = 0;
            bool closed = false;
        };
        std::shared_ptr<Signal> _signal;
        std::uint64_t _seq = 0;
    };
    [[nodiscard]] Ticket Posted() const;
    [[nodiscard]] json State() const;
    [[nodiscard]] json CurrentPage() const;              // describePage of the current menu
    [[nodiscard]] json Nodes(const json& filter) const;  // listNodes of the loaded scenario

    // Called for nav {to: scenario, file} (the owner loads the file and calls reload).
    std::function<void(const std::string&)> onSwitchScenario;
    // The menu path changed (the scenario's name, the stack's ids root first): the daemon keeps it per deck, so a
    // restarted daemon opens the deck where it was. Called on the device thread; it must only store, never wait
    std::function<void(const std::string& scenario, const std::vector<std::string>& ids)> onPathChanged;
    // Before Run: open the deck on the stack these ids name (the longest prefix that exists in the scenario)
    void RestorePath(const std::vector<std::string>& ids);

    // State-bound faces (scenarios.md §4): a readout's value (true = face_on); value faces (§4.2): the value shown.
    // Pushed by the surface client (S4 / SD4) or polled from the host (ActionHost::Readout) while nobody pushes it.
    void SetReadout(const std::string& path, const json& value);
    // A context from the core (ctx, architecture §6): the deck goes to the nearest menu declaring it.
    void OnContext(const std::string& context);
    // An action another surface ran (the activity feed, scenarios.md §5): the keys bound to the same id flash, and
    // with activity.strip "line" the strip says `text` for activity.seconds.
    void ShowActivity(const std::string& actionId, const std::string& text = {});
    // The surface context the deck asked for last (ctx.set when a menu with "context" is entered; "" = none).
    [[nodiscard]] std::string Context() const;

    // The surface client (SD5, sdb/surfaceclient.h). Live: the host pushes the readouts, nothing is polled (the
    // monitor idles); not live after live: the strip's target line says the link is down, polling resumes.
    void SetLive(bool live);
    // A readout for the strip (ttd.position: the TTD timeline; run.state, media.tape, machine: the status words;
    // ttd.marks: the marks of the last seek)
    void SetStripReadout(const std::string& name, const json& value);
    // The surface's target ({instance, index, model, ram_kb, view, mode}; null: none): strip.target and status target
    void SetTarget(const json& target);
    // A lasting line on the strip, over the menu's content ("" clears it): "COMPANION REVOKED - TOUCH TO PAIR"
    void SetNotice(const std::string& text);
    // The daemon ends: the deck is left saying so (keys dark, the strip `text`) rather than frozen on a page whose
    // keys no longer answer. After Run returned, on the thread that ran it; a deck that dropped off on the way gets
    // up to 2 s to come back for it
    void ShowStopped(const std::string& text);
    [[nodiscard]] std::string Notice() const;
    // A tap on the strip while a notice shows (NOT PAIRED, REVOKED, a pairing's state): this instead of the page's
    // tap (the daemon starts a pairing). Set before Run; called on the device thread with the runtime's lock held:
    // it must only start something, never wait or call into the daemon's decks
    std::function<void()> onNoticeTap;
    // The activity look over the scenario's settings.activity (Q-3; unreal-qt's settings page, PUT /api/v1/activity):
    // "" = the scenario's, "off", "flash" (the keys bound to the action), "line" (the keys and a strip line)
    void SetActivityLook(const std::string& look);
    // The icon pack of the glyph faces over the scenario's settings.pack (the deck's setting, PUT
    // /api/v1/decks/{serial}/pack): "" = the scenario's. The keys showing a glyph are drawn again at the next step.
    void SetPack(const std::string& pack);
    [[nodiscard]] std::string PackSetting() const;  // "" = the scenario's
    [[nodiscard]] std::string Pack() const;         // the pack drawn: the setting, settings.pack, else magicwb
    [[nodiscard]] std::string ScenarioPack() const;  // the scenario's settings.pack ("" = none)
    // Draw every key, the strip and the page again at the next step, whatever was sent (the icon packs read again
    // from disk: POST /api/v1/packs/reload); a Ticket taken now is done once that step has drawn them.
    void RedrawAll();
    // What the loaded scenario needs from the core: readouts, state paths, target
    [[nodiscard]] SurfaceNeeds Needs() const;
    // After a reload is applied (the device thread, no lock held): the surface client asks Needs() again
    std::function<void()> onScenarioChanged;

    struct Stats
    {
        std::size_t keyWrites = 0, stripWrites = 0, actions = 0;
    };
    [[nodiscard]] Stats GetStats() const
    {
        std::lock_guard l(_mu);
        return _stats;
    }

private:
    struct Job
    {
        Job() = default;
        Job(Action a, std::string n, json v, std::string t, bool tg = false)
            : action(std::move(a)), node(std::move(n)), vars(std::move(v)), then(std::move(t)), toggle(tg)
        {
        }
        Action action;
        std::string node;
        json vars;
        std::string then;
        bool toggle = false;
        int phase = 0;          // +1 / -1: press / release of an action step with "hold"
        std::string state;      // the node's readout path (state-bound face)
    };
    void Handle(const Event& e, std::int64_t nowMs);
    void Activate(int key);
    void ActivateLong(int key);  // a key's `long` step (released after holdMs)
    // A dial's press: its job (a held step: the release job kept for DialUp, or sent at once with releaseNow)
    void PressDial(int index, const Dial& d, bool releaseNow);
    double TurnRate(int index, int delta, std::int64_t now);  // detents a second, smoothed
    // The page of the current menu (_mu held): Layout, then the list page's keys and its paging dial
    void Relayout();
    void FillList();
    void Enqueue(Job j);
    void RunJob(Job& j);
    void ApplyNav(const json& r);
    void Render(bool force);
    void SetBanner(const std::string& text, int ms, bool info = false);
    void FailureBanner(const Job& j, const std::string& message);
    bool SeekOnTimeline(int x, int x2, bool swipe);
    void TapStripKey(int zone, std::int64_t now);  // strip.content "keys": a tap on a zone
    void ReleaseLatches(bool afterTap);
    [[nodiscard]] bool ScrollStuck(const Node& n) const;            // the latched zones let go (afterTap: once a tap has played)
    [[nodiscard]] std::string UnavailableLocked(const Action& a) const;
    static void DimUnavailable(Rgb& img);
    int _swipeStep = 1, _swipeDir = 0;  // the timeline's swipe: seconds of the last step, its way
    std::int64_t _swipeAt = 0;
    void NoteMenu();
    [[nodiscard]] bool IsOn(const Node& n) const;
    [[nodiscard]] std::map<std::string, bool> OnStates() const;
    [[nodiscard]] ValueShown ShownLocked(const FaceValue& v) const;  // a value face's text now (_mu held)
    // A ZX key face's label now (Face::zx, sdb/zxkeys.h): the cursor readout and the shifts the deck holds (_mu held)
    [[nodiscard]] std::string ZxLabelLocked(const Face& f) const;
    // A held key, dial or latched strip zone sends input.key `key` ("caps", "symbol") (_mu held)
    [[nodiscard]] bool ZxShiftHeldLocked(std::string_view key) const;
    [[nodiscard]] json PageLocked() const;  // DescribePage and what the value faces show (_mu held)
    void PollReadouts();
    void EnsureMonitor();
    [[nodiscard]] bool PageReadsGuiLocked() const;  // a key of the page reads a gui.* path (_mu held)

    Device& _dev;
    const Model& _m;
    Scenario _s;
    Navigator _nav;
    Page _page;
    std::unique_ptr<ActionHost> _host;
    RuntimeOptions _opt;
    int _safePad = 0;
    int _faceSize = 144;  // px a face is drawn at: the key's own size

    mutable std::recursive_mutex
        _mu;  // guards (recursive: a synchronous action may navigate): s_, nav_, page_, queues, state below
    std::uint64_t _posted = 0;  // requests posted (the queues below); Ticket's sequence
    std::shared_ptr<Ticket::Signal> _steps = std::make_shared<Ticket::Signal>();
    std::deque<Event> _injected;
    std::deque<json> _navRequests;
    std::optional<Scenario> _pendingReload;
    std::map<std::string, bool> _toggles;
    std::map<std::string, json> _readouts;     // readout path -> value
    std::map<std::string, bool> _pushed;       // readouts a surface client delivers (not polled)
    std::map<int, Job> _holds;                 // keys / dials (1000 + index) held down: their release job
    std::map<int, Job> _latched;               // strip key zones latched (a one-shot shift): their release job
    int _stripTapped = -1;                     // the strip key zone just tapped, drawn pressed until _stripTappedUntil
    std::int64_t _stripTappedUntil = 0;
    std::map<int, std::int64_t> _flashUntil;   // activity flash per key
    std::string _context;                      // the context sent last (ctx.set)
    bool _contextSent = false;
    std::vector<bool> _pressed;
    std::map<int, std::int64_t> _downAt;
    std::map<int, std::string> _longArmed;  // keys with a `long` step held down: the node id pressed
    std::map<int, bool> _dialHeld;          // dials with press_turn held down: turned since the press
    // the list page (List): the current menu's item keys (Page::keys point into _listNodes, rebuilt by FillList),
    // the items their value faces read ("@<node id>"), the paging dial, the page shown
    const Node* _listMenu = nullptr;
    int _listPage = 0, _listPages = 1;
    std::vector<Node> _listNodes;
    std::map<std::string, json> _listValues;
    Dial _listDial;
    std::map<int, std::pair<std::int64_t, double>> _turnRate;  // per dial: last turn (ms), detents a second
    std::vector<std::size_t> _sentKey;                         // face hash per key (0 = never sent)
    std::size_t _sentStrip = 0;
    Rgb _stripPrev;         // the strip as last sent: the next write sends only the columns that differ
    std::string _sentPage;  // last published page JSON
    std::string _banner;
    std::string _status;   // the strip's status readout (time-travel position), until the menu changes
    bool _live = false, _wasLive = false;  // readouts pushed by the surface client; was so once
    std::map<std::string, json> _strip;    // strip readouts (SetStripReadout)
    json _target;                          // the surface's target (null: none)
    std::string _notice;                   // a lasting strip line
    std::string _activityLook;             // SetActivityLook ("" = the scenario's)
    std::string _pack;                     // SetPack ("" = the scenario's)
    bool _redrawAll = false;               // RedrawAll: the next step draws everything (under _mu)
    [[nodiscard]] std::string PackLocked() const;
    std::string _activityLine;             // activity.strip "line": what another surface did
    std::int64_t _activityUntil = 0;
    int _dialHint = -1;  // StripLive::dialHint until _dialHintUntil
    std::int64_t _dialHintUntil = 0;
    std::thread _monitor;  // the REST fallback's poller (strip.status "ttd", faces' readouts); none while live
    bool _monitorRunning = false;  // under _mu
    bool _running = false;         // Run() drives the steps (tests call Step() alone: no threads)
    std::atomic<bool> _monitorKick{false};
    [[nodiscard]] static std::string TtdReadout(const json& t, double fps);
    static constexpr size_t kStatusChars = 36;
    std::int64_t _bannerUntil = 0, _lastActivity = 0;
    bool _bannerInfo = false;  // the banner is information (calm), not an error (red)
    int _brightness = 70;
    bool _brightnessDirty = true;
    json _last = json::array();  // recent action results
    Stats _stats;

    std::mutex _qm;
    std::condition_variable _qcv;
    std::deque<Job> _jobs;
    std::atomic<bool> _cancel{false}, _workerStop{false};
    std::thread _worker;
};

}  // namespace sdb::scn
