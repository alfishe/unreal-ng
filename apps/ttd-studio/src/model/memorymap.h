// The Memory block's data (README §7.6): memory activity of the visible window as an address x time grid, from the
// emulator's `activity` verb (GET /ttd/activity, the coverage index). One call in flight; nothing is asked while the
// block is hidden or while recording. A play reads on: the page it turns to is asked before the turn.
#pragma once

#include <QJsonValue>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QVector>

namespace studio
{
class Connection;
class Session;

/// One answer of the verb
struct MemoryGrid
{
    enum Kind
    {
        kExecuted = 0,
        kWritten = 1,
        kRead = 2,
        kKinds = 3
    };
    struct Row
    {
        int page = -1;  // the space ram's page (kRomPage: ROM and cache), -1 in the space cpu
        quint32 from = 0;
        quint32 to = 0;
        QString label;
    };
    static constexpr int kRomPage = 256;

    QString space;  // "cpu" or "ram" ("" no answer)
    qint64 from = -1;
    qint64 to = -1;
    qint64 bucket = 1;  // frames per column
    int columns = 0;
    QVector<Row> rows;
    QVector<quint32> cells[kKinds];  // rows x columns, row-major; empty: the kind not answered
    quint32 max[kKinds] = {0, 0, 0};
    bool covered = false;  // the coverage index holds some frame of the window
    qint64 coveredFrom = -1;
    qint64 coveredTo = -1;
    qint64 unmapped = 0;  // cpu: frames without the CPU's mapping, skipped

    [[nodiscard]] bool Valid() const
    {
        return !space.isEmpty() && columns > 0;
    }
    [[nodiscard]] quint32 Cell(int kind, int row, int column) const
    {
        const QVector<quint32>& c = cells[kind];
        return c.isEmpty() ? 0 : c[row * columns + column];
    }
};
[[nodiscard]] MemoryGrid ParseActivity(const QJsonValue& body);

class MemoryMap : public QObject
{
    Q_OBJECT

public:
    MemoryMap(Session& session, Connection& connection, QObject* parent = nullptr);

    /// The block is shown over that window (frames, inclusive) at about that many columns; columns <= 0: hidden,
    /// nothing asked. The call goes once the window has been still for kSettleMs
    void Want(qint64 from, qint64 to, int columns);
    /// "auto" (the verb picks: the CPU's 64 KB when the frames carry its mapping, else per page), "cpu" or "ram"
    void SetSpace(const QString& space);
    [[nodiscard]] QString Space() const
    {
        return _space;
    }
    /// The space the bands apply to: the last answer's ("cpu" or "ram"), kept while another grid is asked ("" none
    /// yet); a space picked other than auto counts at once
    [[nodiscard]] QString AnsweredSpace() const
    {
        return _answeredSpace;
    }
    /// Address bands, a power of two: over 64 KB in the space cpu, per 16 KB page in the space ram
    void SetRows(int rows);
    [[nodiscard]] int Rows() const
    {
        return _rows;
    }
    void SetPageRows(int rows);
    [[nodiscard]] int PageRows() const
    {
        return _pageRows;
    }
    [[nodiscard]] const MemoryGrid& Grid() const
    {
        return _grid;
    }
    /// Why nothing is asked now ("" when calls may go)
    [[nodiscard]] QString Waiting() const;
    [[nodiscard]] bool Busy() const
    {
        return _inFlight || _settle.isActive();
    }
    [[nodiscard]] int Requests() const
    {
        return _requests;
    }
    /// Answers taken (the grid replaced): a picture drawn from the grid is current while this stays
    [[nodiscard]] int Answers() const
    {
        return _answers;
    }
    [[nodiscard]] QString LastError() const
    {
        return _error;
    }

    static constexpr int kSettleMs = 150;
    static constexpr int kMaxColumns = 2000;  // the verb's limit

signals:
    void changed();

private:
    [[nodiscard]] QString Key() const;
    void OnSessionChanged(unsigned changes);
    void Pump();
    void Reset();

    Session& _session;
    Connection& _connection;
    MemoryGrid _grid;
    QString _gridKey;  // the lineage and choices the grid belongs to ("" none)
    QString _space = QStringLiteral("auto");
    QString _answeredSpace;
    int _rows = 32;
    int _pageRows = 8;
    qint64 _wantFrom = -1;
    qint64 _wantTo = -1;
    int _wantColumns = 0;
    qint64 _askedFrom = -1;  // the window last asked for the key in _gridKey
    qint64 _askedTo = -1;
    int _askedColumns = 0;
    bool _inFlight = false;
    quint64 _generation = 0;
    int _requests = 0;
    int _answers = 0;
    QString _error;
    QTimer _settle;
};

}  // namespace studio
