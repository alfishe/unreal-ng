// Why: where did this value come from (README §7.3). The emulator's `cause-chain` verb (GET /ttd/cause-chain) at a
// moment for a byte or a register, as a tree of links (the verb gives them depth first). A link that stopped for depth
// or the link limit can be followed: one call per input it did not follow, at the link's moment, the answers grafted
// under it. A chain is read once (the history it reads does not change); another lineage drops it. Like Find, it waits
// while the machine records and runs: the verb would pause the recording.
#pragma once

#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace studio
{

class Connection;
class Session;

/// What the chain explains: a byte (an address, a RAM page if known) or a register, at a moment
struct WhyTarget
{
    bool memory = true;
    int addr = 0;
    int physPage = -1;  // a RAM page; -1: the page mapped at the moment
    QString reg;        // "A", "HL", "BC'"
    qint64 frame = -1;  // -1: the playhead
    qint64 tinframe = 0;

    /// From a link's input text ("A=#03", "(#C003 RAM 0)=#03", "(#0038 ROM)=#F3"); false when it names neither
    static bool FromInput(const QString& input, WhyTarget& target);
    /// The name the verb would give it: "(#5C78)", "HL"
    [[nodiscard]] QString Name() const;
};

struct WhyLink
{
    /// A memory link's Z80 address: its name is "(#5C78 RAM 5)", "(#0038 ROM)" (a register's "A" is none)
    [[nodiscard]] bool Address(int& address) const;

    int parent = -1;   // index into the links, -1: a root
    int depth = 0;     // from the first root (grafted links continue their parent's depth)
    QString kind;      // store load copy computed constant port block modify return interrupt refresh initial rom device
    QString name;
    int value = 0;
    bool hasMoment = false;
    qint64 frame = 0;
    qint64 tinframe = 0;
    int pc = -1;
    QString codePage;
    QString text;
    QStringList inputs;
    QString detail;
    QString stop;      // why it does not go on ("" it does, or is a leaf)
    bool followed = false;  // Follow already grafted its inputs

    /// The stop is one a new call at the link can get past (depth, the link limit)
    [[nodiscard]] bool CanFollow() const
    {
        return !followed && hasMoment && !inputs.isEmpty() &&
               (stop == QLatin1String("depth") || stop == QLatin1String("max_links"));
    }
};

/// The links of an answer, parent indexes as given (relative to the answer), depth first
[[nodiscard]] QVector<WhyLink> ParseLinks(const QJsonValue& body);

class CauseChain : public QObject
{
    Q_OBJECT

public:
    CauseChain(Session& session, Connection& connection, QObject* parent = nullptr);

    /// Reads the chain of the target (frame -1: at the playhead); replaces the one shown
    void Ask(const WhyTarget& target);
    /// The chain of the byte an instruction wrote, after it: the machine goes to the instruction's start (a Found hit's
    /// moment), steps it (POST /ttd/step-instruction), and the chain is asked where it arrives
    void AskAfterInstruction(const WhyTarget& target, qint64 frame, qint64 tinframe);
    /// Follows a stopped link: its inputs, each a call at its moment, grafted under it
    void Follow(int link);
    void Clear();

    [[nodiscard]] const QVector<WhyLink>& Links() const
    {
        return _links;
    }
    /// The links in the order the tree shows them (depth first, grafted links under their parent)
    [[nodiscard]] QVector<int> TreeOrder() const;
    [[nodiscard]] const WhyTarget& Target() const
    {
        return _target;
    }
    [[nodiscard]] bool HasChain() const
    {
        return _hasTarget;
    }
    [[nodiscard]] bool Busy() const
    {
        return _inFlight || !_queue.isEmpty();
    }
    [[nodiscard]] bool WaitingForPause() const;
    [[nodiscard]] QString Status() const
    {
        return _status;
    }
    /// The link picked in the panel or on the row (-1 none)
    [[nodiscard]] int Selected() const
    {
        return _selected;
    }
    /// Picks a link and moves the playhead to its moment
    void Select(int link);
    /// cause-chain calls sent so far
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }

signals:
    void changed();

private:
    struct Job
    {
        WhyTarget target;
        int graftUnder = -1;  // -1: the root chain
    };
    [[nodiscard]] QString LineageKey() const;
    void OnSessionChanged(unsigned changes);
    void Pump();
    void OnAnswer(const Job& job, int status, const QJsonValue& body);

    Session& _session;
    Connection& _connection;
    WhyTarget _target;
    bool _hasTarget = false;
    QVector<WhyLink> _links;
    QVector<Job> _queue;
    bool _inFlight = false;
    int _selected = -1;
    QString _lineage;
    QString _status;
    quint64 _generation = 0;
    int _requests = 0;
};

}  // namespace studio
