#include "fakeconnection.h"
#include "model/session.h"
#include "model/thumbnails.h"

#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTest>
#include <gtest/gtest.h>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionValue(qint64 frame, const QString& state = QStringLiteral("detached"))
{
    return QJsonObject{{"frame", frame}, {"tinframe", 0}, {"first", 0}, {"end", 1000}, {"state", state},
                       {"history", true}, {"paused", true}, {"fps", 50.0}};
}

QJsonObject Png(int width = 352, int height = 288)
{
    QImage image(width, height, QImage::Format_RGB32);
    image.fill(Qt::darkCyan);
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    image.save(&buffer, "PNG");
    return QJsonObject{{"data", QString::fromLatin1(bytes.toBase64())}};
}

/// A session attached to kId with a history 0..1000 at frame 500, its own start-up calls answered, and the strip
struct Strip
{
    test::FakeConnection connection;
    Session session{connection};
    Thumbnails thumbnails{session, connection};

    Strip()
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        connection.Push("ttd.position", kId, PositionValue(500));
        // The Program monitor's own picture (frame 499): answered, so only the strip's calls stay
        AnswerFrame(499, 200, Png());
    }

    /// The session's next UI tick (its changes reach the strip on it)
    void Tick()
    {
        QSignalSpy spy(&session, &Session::changed);
        spy.wait(200);
    }

    /// The pending screen-at calls' frames
    QVector<qint64> PendingFrames() const
    {
        QVector<qint64> frames;
        for (const int i : connection.Pending("ttd/screen-at"))
            frames.append(connection.calls[i].body.toObject().value("frame").toInteger());
        return frames;
    }

    bool AnswerFrame(qint64 frame, int status, const QJsonValue& body)
    {
        for (const int i : connection.Pending("ttd/screen-at"))
        {
            auto& call = connection.calls[i];
            if (call.body.toObject().value("frame").toInteger() != frame)
                continue;
            call.answered = true;
            const Reply reply = std::move(call.reply);  // it may call again: the list grows
            reply(status, body);
            return true;
        }
        return false;
    }
};
}  // namespace

TEST(TtdStudioFilmstrip, SlotsKeepTheirFramesWhenThePanMovesAndSnapToAGrid)
{
    // 10 frames per px, 60 px cells: 600 frames a slot, frames on a 500 grid
    const QVector<FilmSlot> a = FilmSlots(1000, 10, 600, 60, 0, 100000);
    const QVector<FilmSlot> b = FilmSlots(1250, 10, 600, 60, 0, 100000);
    ASSERT_FALSE(a.isEmpty());
    for (const FilmSlot& slot : a)
        EXPECT_EQ(slot.frame % 500, 0) << slot.frame;
    // A pan of 25 px moves every slot 25 px left; the cells both views share show the same frames
    int shared = 0;
    for (const FilmSlot& s : a)
        for (const FilmSlot& t : b)
            if (s.index == t.index)
            {
                EXPECT_EQ(s.frame, t.frame);
                EXPECT_DOUBLE_EQ(s.x0 - 25, t.x0);
                ++shared;
            }
    EXPECT_GE(shared, 9);
    // Slots are contiguous and only frames of the range
    const QVector<FilmSlot> clipped = FilmSlots(0, 10, 600, 60, 1300, 3000);
    for (const FilmSlot& slot : clipped)
    {
        EXPECT_GE(slot.frame, 1300);
        EXPECT_LE(slot.frame, 3000);
    }
    for (int i = 1; i < a.size(); ++i)
        EXPECT_DOUBLE_EQ(a[i].x0, a[i - 1].x1);
}

TEST(TtdStudioFilmstrip, OrderAsksTheCoarseGridFirstThenTheNearest)
{
    const QVector<FilmSlot> cells = FilmSlots(0, 1, 800, 50, 0, 100000);  // 16 cells of 50 frames
    const QVector<qint64> order = FilmOrder(cells, 420);
    ASSERT_EQ(order.size(), cells.size());
    // The first four are every 4th slot, the nearest to x 420 (slot 8: 400..450) first
    EXPECT_EQ(order[0], 400);
    for (int i = 0; i < 4; ++i)
        EXPECT_EQ(order[i] / 50 % 4, 0) << order[i];
}

TEST(TtdStudioFilmstrip, AsksOneFrameAtATimeAndKeepsWhatCame)
{
    Strip strip;
    ASSERT_TRUE(strip.thumbnails.Waiting().isEmpty()) << strip.thumbnails.Waiting().toStdString();
    strip.thumbnails.Want({100, 200, 300});
    EXPECT_EQ(strip.PendingFrames(), QVector<qint64>({100})) << "one call in flight";
    ASSERT_TRUE(strip.AnswerFrame(100, 200, Png()));
    EXPECT_EQ(strip.PendingFrames(), QVector<qint64>({200}));
    ASSERT_TRUE(strip.AnswerFrame(200, 200, Png()));
    ASSERT_TRUE(strip.AnswerFrame(300, 200, Png()));
    EXPECT_TRUE(strip.PendingFrames().isEmpty());
    const QImage thumb = strip.thumbnails.Thumb(200);
    ASSERT_FALSE(thumb.isNull());
    EXPECT_EQ(thumb.height(), Thumbnails::kHeight);
    // Asked again (a repaint, a pan back): nothing goes out
    const int sent = strip.thumbnails.Requests();
    strip.thumbnails.Want({300, 200, 100});
    EXPECT_EQ(strip.thumbnails.Requests(), sent);
}

TEST(TtdStudioFilmstrip, WaitsWhileARecordingRunsOrTheMachinePlaysAndFillsOnAPause)
{
    Strip strip;
    strip.connection.Push("ttd.position", kId, PositionValue(500, QStringLiteral("recording")));
    strip.thumbnails.Want({100, 200});
    EXPECT_EQ(strip.thumbnails.Requests(), 0) << "screen-at would pause the recording";
    EXPECT_EQ(strip.thumbnails.Waiting(), "recording");

    // The recording stopped, the machine plays the history: screen-at would hold it for its replay (a dropped frame)
    strip.connection.Push("ttd.position", kId, PositionValue(500));
    strip.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    strip.Tick();
    EXPECT_EQ(strip.thumbnails.Requests(), 0) << "the machine comes first";
    EXPECT_EQ(strip.thumbnails.Waiting(), "playing");
    // The playhead passes a cell: the Program's live picture (free for the machine) fills it
    strip.connection.Push("ttd.position", kId, PositionValue(201));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !strip.connection.Pending("capture/screen").isEmpty(); }, 1000));
    ASSERT_TRUE(strip.connection.Answer("capture/screen", 200, Png()));
    ASSERT_TRUE(QTest::qWaitFor([&] { return !strip.thumbnails.Thumb(200).isNull(); }, 1000)) << "frame 200's picture";
    EXPECT_TRUE(strip.thumbnails.Thumb(100).isNull()) << "a cell the playhead did not pass waits";
    EXPECT_EQ(strip.thumbnails.Requests(), 0);
    // It pauses: the strip fills
    strip.connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    strip.Tick();
    EXPECT_EQ(strip.PendingFrames(), QVector<qint64>({100}));
}

TEST(TtdStudioFilmstrip, ANewListReplacesTheOldAndARefusedFrameIsNotAskedAgain)
{
    Strip strip;
    strip.thumbnails.Want({100, 200});
    ASSERT_EQ(strip.PendingFrames(), QVector<qint64>({100}));
    // The pointer moved (a repaint asks again, nearest first): the new order wins for the next call
    strip.thumbnails.Want({640, 200});
    ASSERT_TRUE(strip.AnswerFrame(100, 200, Png()));
    EXPECT_EQ(strip.PendingFrames(), QVector<qint64>({640}));
    ASSERT_TRUE(strip.AnswerFrame(640, 200, Png()));
    EXPECT_FALSE(strip.thumbnails.Thumb(100).isNull()) << "an answer to the old list is kept";

    // A barrier cuts frame 200: refused once, then left alone
    ASSERT_TRUE(strip.AnswerFrame(200, 409, QJsonObject{{"message", "a replay barrier"}}));
    const int sent = strip.thumbnails.Requests();
    strip.thumbnails.Want({200});
    EXPECT_EQ(strip.thumbnails.Requests(), sent);
    EXPECT_TRUE(strip.thumbnails.Thumb(200).isNull());
}

TEST(TtdStudioFilmstrip, ARefusalOfTheMomentHoldsCallsBackInsteadOfDroppingTheFrame)
{
    Strip strip;
    strip.thumbnails.Want({100, 200});
    ASSERT_TRUE(strip.AnswerFrame(100, 409, QJsonObject{{"message", "Run control is held by webapi"}}));
    EXPECT_TRUE(strip.PendingFrames().isEmpty()) << "nothing more until the retry";
    EXPECT_EQ(strip.thumbnails.Waiting(), "refused, asks again");
    EXPECT_TRUE(strip.thumbnails.LastError().contains("Run control")) << strip.thumbnails.LastError().toStdString();
}

TEST(TtdStudioFilmstrip, AnAnswerOfAnOlderAttachIsDropped)
{
    Strip strip;
    strip.thumbnails.Want({100});
    ASSERT_EQ(strip.PendingFrames(), QVector<qint64>({100}));
    strip.connection.SetOpen(false);  // the emulator went away: a new attach follows
    strip.connection.SetOpen(true);
    ASSERT_TRUE(strip.AnswerFrame(100, 200, Png()));
    EXPECT_TRUE(strip.thumbnails.Thumb(100).isNull());
    EXPECT_EQ(strip.thumbnails.Cached(), 0);
}

}  // namespace studio
