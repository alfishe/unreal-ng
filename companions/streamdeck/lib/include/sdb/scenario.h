// Scenarios: a tree of menus (inner nodes: a layout of keys, dials and the strip) and actions (leaves).
// File format, rules and rationale: docs/inprogress/2026-10-19-streamdeck-integration/scenarios.md
#pragma once
#include <nlohmann/json.hpp>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "sdb/draw.h"
#include "sdb/models.h"

namespace sdb::scn
{

using json = nlohmann::json;

// v2 (scenarios.md): the action kind, state-bound faces, contexts on menus, path roots, target and activity settings.
// v1 documents still load (their kinds run as they did) and ConvertToV2 turns them into v2.
inline constexpr int kFormatVersion = 2;
inline constexpr int kMaxMultiDepth = 8;

// Where a menu shows the path: inherit from the parent, auto (root only: strip on touch windows, else a key).
enum class Crumbs
{
    Inherit,
    Auto,
    Strip,
    Key,
    None
};
[[nodiscard]] const char* ToString(Crumbs c);
[[nodiscard]] std::optional<Crumbs> CrumbsByName(std::string_view s);

struct Slot
{
    int row = -1, col = -1;
    [[nodiscard]] bool Valid() const
    {
        return row >= 0 && col >= 0;
    }
    bool operator==(const Slot&) const = default;
};

// A value face (scenarios.md §4.2): the key shows a readout's value as big text, the face's label as its caption.
struct FaceValue
{
    std::string readout;  // a readout path: "host.stats.cpu_percent", or a whole readout ("emulator.stats")
    std::string format;   // a template (sdb/valueface.h): "{:.0f}%", "{fps:.0f} FPS"; "" = "{}"
    std::optional<double> warn, alert;  // thresholds on the value's number: the text turns amber / red
    bool operator==(const FaceValue&) const = default;
};

struct Face
{
    std::string label, icon, svg, image, fit = "contain";
    std::string glyph;  // v2: a glyph id of data/streamdeck/icons/glyphs.json, drawn from the deck's icon pack
                        // (sdb/iconpacks.h); before image, svg and icon
    std::optional<FaceValue> value;  // v2: a live value, drawn instead of the picture (a glyph shrinks above it)
    std::string zx;  // a ZX Spectrum key ("p", "1", "space"; sdb/zxkeys.h): the label shows what it enters now (the
                     // cursor mode of the machine's editor, the shifts the deck holds); `label` before the first value
    draw::Color bg{16, 16, 28}, fg{255, 255, 255};
};

struct Action
{
    std::string kind;  // one of ActionKinds()
    json spec;         // the whole "do" object
};
// Every action kind Validate accepts and Execute runs, in the order the editor offers them:
// action webapi http multi toggle first dir delay ttd_seek run_toggle shell open keys nav brightness
// (ttd_seek, run_toggle: v1 kinds, kept by shims; ConvertToV2 replaces them by ttd.seek_by, run.pause_toggle)
[[nodiscard]] std::span<const std::string_view> ActionKinds();

struct Dial
{
    int index = 0;
    std::string label;
    std::optional<Action> turn, press;
    // turned while held down (JSON "press_turn"): runs with $ticks as a turn does (a "dir" step: left / right per
    // detent); a dial with one fires its press on the release, and only when it was not turned while held
    std::optional<Action> pressTurn;
};

// A list page (JSON "list" of a menu): keys made from a readout's array, one per item, in the menu's free slots (row
// by row, after its own keys and the back key). An item's fields go into the templates ({name}) and the steps ($id).
// More items than free slots: pages, turned by the dial `dial` (its label says PAGE n/m, a press goes to the first).
struct List
{
    std::string readout;      // a readout path to an array of objects: "ttd.branch_list.items"
    std::string key = "id";   // the item field naming it (the key's id: "<menu>#<value>")
    std::string label;        // a template (sdb/valueface.h) of the key's caption: "{name}{pinned? *|}"
    std::string show;         // a template of its big text ("" = a label key): "{age}"
    std::optional<Action> press, longPress;  // JSON "do" / "long": steps with $<field> of the item
    std::string on;           // an item field: the key lit while it is true ("active")
    std::string dim;          // an item field (a leading '!' negates): the key dimmed while it is true
    int dial = -1;            // the dial that turns the pages (-1: none)
};

// A touch zone of a strip that shows keys (content "keys"): a tap runs its action. Zones share the strip by span (six
// spans of one: a zone above each dial of a Stream Deck +). A latch zone (a shift) holds its action pressed from one
// tap until the next key is let go (a one-shot shift); tapped again it lets go; a second latch tapped while one holds
// goes with it as one combination (CAPS + SYMBOL: the Spectrum's extended mode) and both let go.
struct StripKey
{
    std::string label;
    int span = 1;
    bool latch = false;
    std::optional<Action> tap;
};

struct Strip
{
    std::string content = "title";  // breadcrumbs title text image keys none
    std::string text, image;
    std::string status;  // a live readout at the right: ttd (time travel: recording span / position), run, tape, target
    double fps = 50;     // frames a second for its time codes (Pentagon 48.83)
    std::optional<bool> target;  // v2: the target line (targeting.md §6); unset = on for decks with a strip
    std::vector<StripKey> keys;  // content "keys": the touch zones, left to right
};

struct Back
{
    enum class Mode
    {
        Inherit,
        At,
        None
    } mode = Mode::Inherit;
    Slot at;
};

struct Nav
{
    Crumbs crumbs = Crumbs::Inherit;
    Back back;
    int autoExit = -1;              // seconds, 0 off, -1 inherit
    std::string dials = "inherit";  // inherit | own
};

struct Node
{
    enum class Type
    {
        Menu,
        Action
    } type = Type::Menu;
    std::string id, title;
    std::vector<std::string> tags;  // free labels for search / agents ("debug", "ttd", "danger")
    Slot at;                        // position in the parent menu
    Face face;
    // a press held at least RuntimeOptions::holdMs (JSON "long"): this step instead of the key's own action (or
    // opening its menu). A key with one acts on its release: short = its own, long = this
    std::optional<Action> longPress;
    // menu
    std::vector<Node> items;
    std::vector<Dial> dials;
    Strip strip;
    Nav nav;
    std::string context;  // menu (v2): entering it sets this surface context (ctx.set); a ctx from the core comes here
    int width = 0;  // menu (v2): columns of its grid when it is wider than the deck's (0 = the deck's); the deck shows
                    // a window of them that dials (nav to: scroll) and swipes on the strip move
    int windowFirst = -1, windowLast = -1;  // menu (v2, wide): the deck's columns that show the window (-1: all);
                                            // the columns outside it hold pinned keys (scroll keys, shifts)
    bool readonly = false;  // menu (v2): its keys only show (monitoring): a press does nothing (no action, no press
                            // look); the back key goes back, a page key opens its page
    std::optional<List> list;  // menu: keys made from a readout's items (see List)
    // action
    Action action;
    std::string then = "stay";   // stay | back | home
    std::optional<Face> faceOn;  // toggle / state: face while on
    std::string state;           // v2: a readout path; the face is faceOn while it is true ("run.state.paused")
                                 // an action without "do" is a display-only key: its face shows a value (face.value)
    bool activity = true;        // v2: false = no activity look for this key
    bool pin = false;            // v2, in a windowed menu: `at` is the deck's slot, outside the window; it never
                                 // scrolls
    [[nodiscard]] bool IsMenu() const
    {
        return type == Type::Menu;
    }
};

// The unreal-ng WebAPI a scenario's actions go to when the document does not name one (v2 documents do not: the
// host is the daemon's configuration, `unreal-streamdeck run --host`).
[[nodiscard]] std::string DefaultHost();
void SetDefaultHost(const std::string& url);

// How the deck shows actions run by other surfaces (scenarios.md §5): the surface client's `activity`.
struct Activity
{
    bool enabled = true, flashKeys = true;
    std::string strip = "none";  // none | line
    double seconds = 1.0;
    std::vector<std::string> ignore{"ttd.seek_by"};  // Q-3: a Dial scrub already shows on the TTD strip
};

struct Settings
{
    int brightness = 50;
    std::string webapi = DefaultHost(), emulator = "auto", companionFile;  // v1; in v2 a warning
    json target = "follow";  // v2: "follow" or {"view": n}
    Activity activity;
    bool stack = true;
    Crumbs crumbs = Crumbs::Auto;
    Back back{Back::Mode::At, {0, 0}};
    bool homeOnHold = true;
    int autoExit = 0;
    bool inheritDials = true;
    std::string pack;  // v2: the icon pack of the glyph faces ("" = magicwb); a deck's own setting overrides it
};

struct Scenario
{
    std::string name;
    const Model* model = nullptr;
    int version = kFormatVersion;  // as the document says (a file without one: the current version)
    Settings settings;
    Node root;
    std::string dir;  // the file's folder ($scenario, relative paths); set by whoever loads the file, not saved
};

struct Issue
{
    std::string node, message;
    bool error = true;  // false = warning
};

// Parses and validates; nullopt when there are errors (issues says why). Warnings keep the scenario.
[[nodiscard]] std::optional<Scenario> Parse(const json& doc, std::vector<Issue>& issues);
[[nodiscard]] std::vector<Issue> Validate(const Scenario& s);
// Structure only (no validation): for tools that need the tree of a document that may have issues.
[[nodiscard]] std::optional<Scenario> ParseLoose(const json& doc);
[[nodiscard]] json ToJson(const Scenario& s);
[[nodiscard]] json ToJson(const Node& n);

// v1 -> v2 (scenarios.md §1, §2): version 2; settings webapi / emulator / companion_file dropped (the daemon's and
// the host's); run_toggle -> action run.pause_toggle, ttd_seek -> action ttd.seek_by, webapi steps with a catalogue
// action (migration.md §4: pause, resume, steps, TTD, machine start, snapshot / disk / tape loads, BASIC run) ->
// action steps; the other webapi steps stay (the REST escape hatch). `notes` says what changed and what stayed. A v2
// document comes back as it is.
[[nodiscard]] json ConvertToV2(const json& doc, std::vector<std::string>* notes = nullptr);

// Readout paths a face may bind (`state`): "<group>.<name>[.<field>]", e.g. run.state.paused, toggle.mach.turbo_toggle
[[nodiscard]] bool IsReadoutPath(std::string_view path);

[[nodiscard]] const Node* Find(const Node& root, std::string_view id);
// root .. node (empty when not found)
[[nodiscard]] std::vector<const Node*> PathTo(const Node& root, std::string_view id);

// Effective navigation for the last menu of `path` (root first).
struct ResolvedNav
{
    Crumbs crumbs = Crumbs::None;  // Strip, Key or None
    std::optional<Slot> backKey;   // reserved slot, when a back key is shown
    int autoExit = 0;
};
[[nodiscard]] ResolvedNav ResolveNav(const Scenario& s, const std::vector<const Node*>& path);

// The deck's columns a menu's grid shows: [first, first + cols); the whole deck unless the menu names a window
struct MenuWindow
{
    int first = 0, cols = 0;
};
[[nodiscard]] MenuWindow WindowOf(const Node& menu, const Model& m);
// A wide menu: wider than its window, so it scrolls
[[nodiscard]] bool IsWide(const Node& menu, const Model& m);

}  // namespace sdb::scn
