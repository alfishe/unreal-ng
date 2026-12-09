#include "fakeconnection.h"
#include "model/session.h"

#include <QBuffer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QSignalSpy>
#include <gtest/gtest.h>

#include <algorithm>

namespace studio
{
namespace
{
const QString kId = QStringLiteral("0f3a-instance");

QJsonObject PositionValue(qint64 frame, qint64 first = 0, qint64 end = 1000)
{
    return QJsonObject{{"frame", frame}, {"tinframe", 0}, {"first", first}, {"end", end}, {"state", "detached"},
                       {"history", true}, {"paused", true}, {"fps", 50.0}};
}

/// A session attached to kId with a history 0..1000 at frame 500, every start-up call answered
struct Attached
{
    test::FakeConnection connection;
    Session session{connection};

    Attached()
    {
        connection.SetOpen(true);
        connection.Answer("/api/v1/emulator$", 200,
                          QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
        connection.Answer("ttd/position", 404, QJsonObject{});
        connection.Answer("ttd/branches", 200, QJsonObject{{"branches", QJsonArray{}}});
        connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{}}});
        connection.Push("ttd.position", kId, PositionValue(500));
        connection.Answer("ttd/screen-at", 404, QJsonObject{});
        connection.Answer("capture/screen", 404, QJsonObject{});
    }
};
}  // namespace

TEST(TtdStudioSession, AttachesToTheFirstInstanceAndFollowsItsPositionTopic)
{
    test::FakeConnection connection;
    Session session(connection);
    EXPECT_FALSE(session.Attached());
    connection.SetOpen(true);
    EXPECT_TRUE(connection.subscribed.contains("ttd.position"));
    EXPECT_TRUE(connection.subscribed.contains("ttd.branches"));
    EXPECT_TRUE(connection.subscribed.contains("run.state"));
    ASSERT_TRUE(connection.Answer("/api/v1/emulator$", 200,
                                  QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"},
                                                                                   {"is_running", true}}}}}));
    EXPECT_TRUE(session.Attached());
    EXPECT_EQ(session.InstanceLabel(), "zx1");
    EXPECT_TRUE(session.MachineRunning());

    connection.Push("ttd.position", QStringLiteral("other"), PositionValue(7));
    EXPECT_FALSE(session.GetPosition().valid) << "another instance's topic is not ours";
    connection.Push("ttd.position", kId, PositionValue(321, 10, 900));
    ASSERT_TRUE(session.GetPosition().valid);
    EXPECT_EQ(session.GetPosition().frame, 321);
    EXPECT_EQ(session.GetPosition().first, 10);
    EXPECT_EQ(session.GetPosition().end, 900);

    connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    EXPECT_FALSE(session.MachineRunning());
}

TEST(TtdStudioSession, AttachesToThePreferredInstanceBySymbolicId)
{
    test::FakeConnection connection;
    Session session(connection);
    session.SetPreferredInstance("zx2");
    connection.SetOpen(true);
    connection.Answer("/api/v1/emulator$", 200,
                      QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", "a"}, {"symbolic_id", "zx1"}},
                                                           QJsonObject{{"id", "b"}, {"symbolic_id", "zx2"}}}}});
    EXPECT_EQ(session.Instance(), "b");
    EXPECT_EQ(connection.Count("/api/v1/emulator/b/ttd/position"), 1);
}

TEST(TtdStudioSession, ScrubbingSendsOneSeekAtATimeAndOnlyTheNewestTarget)
{
    Attached a;
    a.session.Seek(100);
    a.session.Seek(110);
    a.session.Seek(120);
    a.session.Seek(130);
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject().value("frame").toInteger(), 100);
    EXPECT_EQ(a.session.TargetFrame(), 130);

    a.connection.Answer("ttd/seek", 200, QJsonObject{{"arrived_at", QJsonObject{{"frame", 100}, {"tinframe", 0}}}});
    EXPECT_EQ(a.session.GetPosition().frame, 100) << "the reply moves the cursor before the topic does";
    const QVector<int> next = a.connection.Pending("ttd/seek");
    ASSERT_EQ(next.size(), 1);
    EXPECT_EQ(a.connection.calls[next.first()].body.toObject().value("frame").toInteger(), 130);
    a.connection.Answer("ttd/seek", 200, QJsonObject{{"arrived_at", QJsonObject{{"frame", 130}, {"tinframe", 0}}}});
    EXPECT_TRUE(a.connection.Pending("ttd/seek").isEmpty());
    EXPECT_EQ(a.connection.Count("ttd/seek"), 2);
    EXPECT_EQ(a.session.TargetFrame(), 130);
}

TEST(TtdStudioSession, SeekStaysInsideTheHistory)
{
    Attached a;
    a.session.Seek(-50);
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject().value("frame").toInteger(), 0);
    a.connection.Answer("ttd/seek", 200, QJsonObject{{"arrived_at", QJsonObject{{"frame", 0}}}});
    a.session.Seek(5000);
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject().value("frame").toInteger(), 1000);
}

TEST(TtdStudioSession, BranchesAreReadAgainOnlyWhenTheirRevisionChanges)
{
    Attached a;
    const int before = a.connection.Count("ttd/branches?");
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 4}});
    EXPECT_EQ(a.connection.Count("ttd/branches?"), before + 1);
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 4}});
    EXPECT_EQ(a.connection.Count("ttd/branches?"), before + 1) << "same revision: nothing to read";

    QJsonObject trunk{{"id", 0}, {"name", "trunk"}, {"parent", QJsonValue()}, {"fork", QJsonValue()},
                      {"end", QJsonObject{{"frame", 1000}}}, {"length", 1000}};
    QJsonObject fork{{"id", 1}, {"name", "try"}, {"parent", 0}, {"fork", QJsonObject{{"frame", 400}}},
                     {"end", QJsonObject{{"frame", 700}}}, {"length", 300}, {"active", true}};
    ASSERT_TRUE(a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{trunk, fork}}}));
    ASSERT_EQ(a.session.Branches().size(), 2);
    ASSERT_EQ(a.session.Lanes().size(), 2);
    EXPECT_EQ(a.session.Lanes()[1].start, 400);

    // Two changes while a read is in flight: one more read after it, not two
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 5}});
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 6}});
    EXPECT_EQ(a.connection.Pending("ttd/branches?").size(), 1);
    a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{trunk}}});
    EXPECT_EQ(a.connection.Pending("ttd/branches?").size(), 1);
    a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{trunk}}});
    EXPECT_TRUE(a.connection.Pending("ttd/branches?").isEmpty());
    EXPECT_EQ(a.session.Branches().size(), 1);
}

TEST(TtdStudioSession, ADroppedConnectionDetachesAndRepliesOfTheOldAttachAreIgnored)
{
    Attached a;
    a.session.Seek(200);
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    a.connection.SetOpen(false);
    EXPECT_FALSE(a.session.Attached());
    EXPECT_FALSE(a.session.GetPosition().valid);
    // The old seek's answer comes late: it must not move anything
    a.connection.Answer("ttd/seek", 200, QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}}}});
    EXPECT_FALSE(a.session.GetPosition().valid);

    // The emulator is back: attached again
    a.connection.SetOpen(true);
    a.connection.Answer("/api/v1/emulator$", 200, QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}}}}});
    EXPECT_TRUE(a.session.Attached());
}

TEST(TtdStudioSession, SwitchingABranchSeeksToTheClickedFrameOnIt)
{
    Attached a;
    a.session.SwitchBranch(3, 640);
    ASSERT_TRUE(a.connection.Answer("ttd/branches/3/switch", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 700}}}}));
    const QVector<int> seek = a.connection.Pending("ttd/seek");
    ASSERT_EQ(seek.size(), 1);
    EXPECT_EQ(a.connection.calls[seek.first()].body.toObject().value("frame").toInteger(), 640);
}

TEST(TtdStudioSession, RecordResumesADetachedSessionAndStartsWithoutOne)
{
    Attached a;
    a.session.Record();
    EXPECT_EQ(a.connection.Count("ttd/resume"), 1);
    QJsonObject idle = PositionValue(0, 0, 0);
    idle["state"] = "idle";
    idle["history"] = false;
    a.connection.Push("ttd.position", kId, idle);
    a.session.Record();
    EXPECT_EQ(a.connection.Count("ttd/start"), 1);
    QJsonObject recording = idle;
    recording["state"] = "recording";
    a.connection.Push("ttd.position", kId, recording);
    a.session.Record();
    EXPECT_EQ(a.connection.Count("ttd/start") + a.connection.Count("ttd/resume"), 2) << "recording: nothing to do";
}

TEST(TtdStudioSession, PlayAtTheLiveEndResumesTheMachine)
{
    Attached a;
    QJsonObject live = PositionValue(1000, 0, 1000);
    live["state"] = "recording";
    a.connection.Push("ttd.position", kId, live);
    a.session.SetSpeed(1);
    EXPECT_EQ(a.connection.Count("/" + kId + "/resume"), 1);
    EXPECT_EQ(a.session.Speed(), 0) << "the machine runs, no history playback";
}

}  // namespace studio

namespace studio
{

TEST(TtdStudioSession, TheActiveBranchGrowsWithTheRecordingWithoutARevision)
{
    test::FakeConnection connection;
    Session session(connection);
    connection.SetOpen(true);
    connection.Answer("/api/v1/emulator$", 200, QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", "i"}}}}});
    QJsonObject trunk{{"id", 0}, {"parent", QJsonValue()}, {"fork", QJsonValue()}, {"end", QJsonObject{{"frame", 500}}},
                      {"length", 500}};
    QJsonObject fork{{"id", 1}, {"parent", 0}, {"fork", QJsonObject{{"frame", 200}}}, {"end", QJsonObject{{"frame", 210}}},
                     {"length", 10}, {"active", true}};
    connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{trunk, fork}}});
    QJsonObject position{{"frame", 260}, {"first", 0}, {"end", 260}, {"state", "recording"}, {"history", true}};
    connection.Push("ttd.position", "i", position);
    ASSERT_EQ(session.Branches().size(), 2);
    EXPECT_EQ(session.Branches()[1].endFrame, 260);
    EXPECT_EQ(session.Branches()[1].length, 60);
    EXPECT_EQ(session.Branches()[0].endFrame, 500) << "only the active branch records";
    EXPECT_EQ(session.Lanes()[1].end, 260);

    const int reads = connection.Count("ttd/branches?");
    position["state"] = "detached";
    connection.Push("ttd.position", "i", position);
    EXPECT_EQ(connection.Count("ttd/branches?"), reads + 1) << "the recording paused: the ends read again";
}

TEST(TtdStudioSession, BeforeTheFirstForkTheTrunkIsStillALane)
{
    // The emulator lists no branches while the history is one line
    Attached a;
    ASSERT_EQ(a.session.Branches().size(), 1);
    EXPECT_TRUE(a.session.Branches()[0].active);
    EXPECT_EQ(a.session.Branches()[0].endFrame, 1000);
    ASSERT_EQ(a.session.Lanes().size(), 1);
    EXPECT_EQ(a.session.Lanes()[0].end, 1000);
}

TEST(TtdStudioSession, ABurstOfChangesReachesTheUiAsOneTransaction)
{
    Attached a;
    QSignalSpy spy(&a.session, &Session::changed);
    for (int frame = 501; frame <= 540; ++frame)
        a.connection.Push("ttd.position", kId, PositionValue(frame));
    EXPECT_EQ(spy.count(), 0) << "nothing leaves before the UI tick";
    EXPECT_EQ(a.session.GetPosition().frame, 540) << "the model itself is current at once";
    ASSERT_TRUE(spy.wait(1000));
    // Pushes all landed before the tick: one transaction, the newest state
    ASSERT_EQ(spy.count(), 1);
    EXPECT_TRUE(spy.at(0).at(0).toUInt() & Session::kPositionChange);
}

/// M at the playhead: a mark there goes on, the next press takes it off; the list is read again on the topic
TEST(TtdStudioSession, TheMarkHotkeyTogglesTheMarkAtThePlayhead)
{
    Attached a;
    a.session.ToggleMarkHere();
    const QVector<int> add = a.connection.Pending("ttd/bookmarks");
    ASSERT_EQ(add.size(), 1);
    EXPECT_EQ(a.connection.calls[add.first()].method, QStringLiteral("POST"));
    const QJsonObject body = a.connection.calls[add.first()].body.toObject();
    EXPECT_EQ(body.value("label").toString(), QStringLiteral("Mark 1"));
    EXPECT_EQ(body.value("frame").toInteger(), 500);
    ASSERT_TRUE(a.connection.Answer("ttd/bookmarks", 201, QJsonObject{}));

    // The emulator says the list changed: read again, the mark is there
    a.connection.Push("ttd.bookmarks", kId, QJsonObject{{"count", 1}, {"revision", 1}});
    const QJsonObject mark{{"label", "Mark 1"}, {"frame", 500}, {"tinframe", 0}, {"branch", 0}, {"color", 5},
                           {"tags", QJsonArray{"boss"}}};
    while (a.connection.Answer("ttd/bookmarks", 200, QJsonObject{{"bookmarks", QJsonArray{mark}}}))
    {
    }
    ASSERT_EQ(a.session.Marks().size(), 1);
    EXPECT_EQ(a.session.Marks()[0].color, 5);
    EXPECT_EQ(a.session.Marks()[0].tags, QStringList{QStringLiteral("boss")});
    EXPECT_EQ(a.session.MarkAt(500, 0), 0);

    a.session.ToggleMarkHere();
    const QVector<int> remove = a.connection.Pending("ttd/bookmarks/Mark%201");
    ASSERT_EQ(remove.size(), 1);
    EXPECT_EQ(a.connection.calls[remove.first()].method, QStringLiteral("DELETE"));
}

TEST(TtdStudioSession, AMarkNameIsTheLowestFreeNumber)
{
    QVector<Mark> marks(2);
    marks[0].label = QStringLiteral("Mark 1");
    marks[1].label = QStringLiteral("Mark 3");
    EXPECT_EQ(NextMarkLabel(marks), QStringLiteral("Mark 2"));
}

/// The machine at frame F (a seek to F - 1's end) shows F - 1's picture: the studio asks for that frame
TEST(TtdStudioSession, ThePictureIsTheLastFinishedFrame)
{
    test::FakeConnection connection;
    Session session{connection};
    connection.SetOpen(true);
    connection.Answer("/api/v1/emulator$", 200,
                      QJsonObject{{"emulators", QJsonArray{QJsonObject{{"id", kId}, {"symbolic_id", "zx1"}}}}});
    connection.Answer("ttd/position", 404, QJsonObject{});
    connection.Push("ttd.position", kId, PositionValue(500));
    const QVector<int> asked = connection.Pending("ttd/screen-at");
    ASSERT_EQ(asked.size(), 1);
    EXPECT_EQ(connection.calls[asked.first()].body.toObject().value("frame").toInteger(), 499);
}

/// Recording (the position moves, the run state not heard yet): the live picture; a screen-at would pause the
/// recording (plan A2)
TEST(TtdStudioSession, ARecordingShowsTheLivePictureNeverAScreenAt)
{
    Attached a;
    const int before = a.connection.Count("ttd/screen-at");
    QJsonObject recording = PositionValue(600, 0, 600);
    recording["state"] = "recording";
    recording["paused"] = false;
    a.connection.Push("ttd.position", kId, recording);
    recording["frame"] = 610;
    recording["end"] = 610;
    a.connection.Push("ttd.position", kId, recording);
    ASSERT_FALSE(a.session.MachineRunning()) << "the run state topic not heard";
    EXPECT_EQ(a.connection.Count("ttd/screen-at"), before);
    EXPECT_GE(a.connection.Count("capture/screen"), 1);
}

/// 1x in the history: the machine itself plays (a plain resume, heard), not a train of seeks; a seek while it
/// plays stops it first
TEST(TtdStudioSession, OneTimesPlaysTheMachineInRealTime)
{
    Attached a;
    a.session.SetSpeed(1);
    ASSERT_EQ(a.connection.Pending("/resume").size(), 1);
    EXPECT_EQ(a.connection.Count("ttd/resume"), 0);  // TTD's resume would fork a branch
    EXPECT_EQ(a.session.Speed(), 0);
    a.connection.Answer("/resume", 200, QJsonObject{});
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    ASSERT_TRUE(a.session.MachineRunning());

    a.session.Seek(200);
    ASSERT_EQ(a.connection.Pending("/pause").size(), 1);
    EXPECT_TRUE(a.connection.Pending("ttd/seek").isEmpty()) << "the seek waits for the pause's answer";
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    const QVector<int> seek = a.connection.Pending("ttd/seek");
    ASSERT_EQ(seek.size(), 1);
    EXPECT_EQ(a.connection.calls[seek.first()].body.toObject().value("tinframe").toInteger(-1), 0);
}

/// A click on the timeline while 1x plays: the machine stops for the seek and plays on from the new frame
TEST(TtdStudioSession, MovingThePlayheadWhilePlayingOneTimesPlaysOn)
{
    Attached a;
    a.session.SetSpeed(1);
    a.connection.Answer("/resume", 200, QJsonObject{});
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    a.session.MoveTo(200);
    ASSERT_EQ(a.connection.Pending("/pause").size(), 1);
    EXPECT_TRUE(a.connection.Pending("ttd/seek").isEmpty()) << "the seek waits for the pause's answer";
    a.session.MoveTo(250);  // the drag goes on while the pause is on its way: only the newest frame is sought
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    ASSERT_EQ(a.connection.Pending("ttd/seek").size(), 1);
    EXPECT_EQ(a.connection.calls[a.connection.Pending("ttd/seek").first()].body.toObject().value("frame").toInteger(),
              250);
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty()) << "not before the seek lands";
    // A drag goes on meanwhile: the newest frame wins, the play resumes once, after the last seek
    a.session.MoveTo(300);
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 250}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty());
    const QVector<int> next = a.connection.Pending("ttd/seek");
    ASSERT_EQ(next.size(), 1);
    EXPECT_EQ(a.connection.calls[next.first()].body.toObject().value("frame").toInteger(), 300);
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 300}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_EQ(a.connection.Pending("/resume").size(), 1);
}

/// A click on the timeline while paused: the playhead moves, nothing plays
/// The run state topic lags the calls: a click right after play (no "running" heard yet) plays on, and so does one
/// while the "paused" of the previous click's pause is still being reported after its resume
TEST(TtdStudioSession, APlayKeepsGoingWhateverTheRunStateTopicSaysLate)
{
    Attached a;
    a.session.SetSpeed(1);
    ASSERT_TRUE(a.connection.Answer("/resume", 200, QJsonObject{}));
    ASSERT_TRUE(a.session.Playing());
    // Clicked before run.state said "running": the machine was resumed, it stops for the seek and plays on
    a.session.MoveTo(200);
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    ASSERT_TRUE(a.connection.Answer("/resume", 200, QJsonObject{}));
    // The topic now reports the pause before that seek, then the run: the play is still on
    a.connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    EXPECT_TRUE(a.session.Playing());
    a.session.MoveTo(400);
    EXPECT_EQ(a.connection.Pending("/pause").size(), 1) << "the machine is going: it stops first";
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 400}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_EQ(a.connection.Pending("/resume").size(), 1);
    EXPECT_TRUE(a.session.Playing());
}

/// The machine stopping by itself after it was heard running (the line's end) ends the play
TEST(TtdStudioSession, APlayEndsWhenTheMachineStopsByItself)
{
    Attached a;
    a.session.SetSpeed(1);
    ASSERT_TRUE(a.connection.Answer("/resume", 200, QJsonObject{}));
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    a.connection.Push("run.state", kId, QJsonObject{{"state", "paused"}});
    EXPECT_FALSE(a.session.Playing());
    a.session.MoveTo(300);
    EXPECT_TRUE(a.connection.Pending("/pause").isEmpty());
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 300}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty());
}

/// A click on another branch while 1x plays: the machine stops, switches, seeks the clicked frame, plays on
TEST(TtdStudioSession, SwitchingABranchWhilePlayingPlaysOnFromTheClickedFrame)
{
    Attached a;
    a.session.SetSpeed(1);
    ASSERT_TRUE(a.connection.Answer("/resume", 200, QJsonObject{}));
    a.connection.Push("run.state", kId, QJsonObject{{"state", "running"}});
    a.session.SwitchBranch(3, 640);
    EXPECT_EQ(a.connection.Count("ttd/branches/3/switch"), 0) << "the switch waits for the pause's answer";
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    ASSERT_TRUE(a.connection.Answer("ttd/branches/3/switch", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 700}}}}));
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty()) << "not before the seek lands";
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 640}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_EQ(a.connection.Pending("/resume").size(), 1);
    EXPECT_TRUE(a.session.Playing());
}

/// Pause while the click's seek is on its way: the play does not resume after it
TEST(TtdStudioSession, PausingWhileAClickSeeksStaysPaused)
{
    Attached a;
    a.session.SetSpeed(1);
    ASSERT_TRUE(a.connection.Answer("/resume", 200, QJsonObject{}));
    a.session.MoveTo(200);
    ASSERT_TRUE(a.connection.Answer("/pause", 200, QJsonObject{}));
    a.session.TogglePlay();
    EXPECT_FALSE(a.session.Playing());
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty());
}

TEST(TtdStudioSession, MovingThePlayheadWhilePausedStaysPaused)
{
    Attached a;
    a.session.MoveTo(200);
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_EQ(a.connection.Count("/" + kId + "/resume"), 0);
    EXPECT_EQ(a.session.Speed(), 0);
}

/// At another speed (4x, -2x) the play goes on from the new frame at the same speed
TEST(TtdStudioSession, MovingThePlayheadWhilePlayingFastKeepsTheSpeed)
{
    Attached a;
    a.session.SetSpeed(4);
    a.session.MoveTo(100);
    EXPECT_EQ(a.session.Speed(), 4);
    EXPECT_EQ(a.session.TargetFrame(), 100);
    a.session.SetSpeed(-2);
    a.session.MoveTo(800);
    EXPECT_EQ(a.session.Speed(), -2);
    EXPECT_EQ(a.session.TargetFrame(), 800);
}

/// Not on the history's line yet (a loaded file, idle): 1x first seeks to the playhead, then the machine plays
TEST(TtdStudioSession, OneTimesOffTheLineSeeksFirst)
{
    Attached a;
    QJsonObject idle = PositionValue(500);
    idle["state"] = "idle";
    a.connection.Push("ttd.position", kId, idle);
    a.session.SetSpeed(1);
    EXPECT_TRUE(a.connection.Pending("/resume").isEmpty());
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 500}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    EXPECT_EQ(a.connection.Pending("/resume").size(), 1);
}

/// The preview shows what the window shows: a whole-frame picture cropped to the overscan viewport
TEST(TtdStudioSession, ThePictureIsCroppedToTheViewport)
{
    Attached a;
    a.connection.Push("video.viewport", kId,
                      QJsonObject{{"framebuffer", "384x304"},
                                  {"crop", QJsonObject{{"x", 0}, {"y", 0}, {"width", 352}, {"height", 304}}}});
    QImage frame(384, 304, QImage::Format_RGB32);
    frame.fill(Qt::black);
    QByteArray png;
    QBuffer buffer(&png);
    buffer.open(QIODevice::WriteOnly);
    frame.save(&buffer, "PNG");
    a.session.Seek(200);
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}, {"tinframe", 0}}},
                                                {"state", "detached"}}));
    ASSERT_TRUE(a.connection.Answer("ttd/screen-at", 200, QJsonObject{{"data", QString::fromLatin1(png.toBase64())}}));
    EXPECT_EQ(a.session.Picture().size(), QSize(352, 304));

    // The viewport changes: the same picture cropped again
    a.connection.Push("video.viewport", kId,
                      QJsonObject{{"framebuffer", "384x304"},
                                  {"crop", QJsonObject{{"x", 48}, {"y", 64}, {"width", 256}, {"height", 192}}}});
    EXPECT_EQ(a.session.Picture().size(), QSize(256, 192));
}

/// The shuttle keeps its rate while stopped (1x at first): play goes at it
TEST(TtdStudioSession, PlayGoesAtTheShuttlesRate)
{
    Attached a;
    EXPECT_EQ(a.session.Rate(), 1);
    a.session.SetSpeed(4);
    a.session.SetSpeed(0);
    EXPECT_EQ(a.session.Rate(), 4);
    a.session.TogglePlay();
    EXPECT_EQ(a.session.Speed(), 4);
}

/// Play always plays forward: stopped after a backward shuttle, or while one runs, it goes forward at 1x
TEST(TtdStudioSession, PlayAlwaysPlaysForward)
{
    Attached a;
    a.session.MoveTo(200);
    ASSERT_TRUE(a.connection.Answer("ttd/seek", 200,
                                    QJsonObject{{"arrived_at", QJsonObject{{"frame", 200}, {"tinframe", 0}}},
                                                {"state", "detached"}, {"halt_reason", "target"}}));
    a.session.SetSpeed(-4);
    ASSERT_EQ(a.session.Speed(), -4);
    a.session.TogglePlay();
    EXPECT_TRUE(a.session.Playing()) << "backward -> forward 1x, not a pause";
    EXPECT_GT(a.session.Rate(), 0);
    a.session.TogglePlay();
    EXPECT_FALSE(a.session.Playing());
    a.session.SetSpeed(-2);
    a.session.SetSpeed(0);
    a.session.TogglePlay();
    EXPECT_TRUE(a.session.Playing()) << "stopped after a backward shuttle -> forward";
}

}  // namespace studio

namespace studio
{
namespace
{
/// trunk (0) ── side (3, fork 200)
///          └── try (1, fork 400, on the lineage) ── deeper (2, fork 600, active)
void FourBranches(Attached& a)
{
    auto row = [](int id, const char* name, QJsonValue parent, qint64 fork, qint64 end, bool active, bool lineage) {
        return QJsonObject{{"id", id}, {"name", name}, {"parent", parent},
                           {"fork", fork < 0 ? QJsonValue() : QJsonValue(QJsonObject{{"frame", fork}})},
                           {"end", QJsonObject{{"frame", end}}}, {"length", end - std::max<qint64>(0, fork)},
                           {"active", active}, {"on_lineage", lineage}};
    };
    static int revision = 100;  // a new one each time: the same revision reads nothing
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", ++revision}});
    ASSERT_TRUE(a.connection.Answer(
        "ttd/branches?", 200,
        QJsonObject{{"branches", QJsonArray{row(0, "", QJsonValue(), -1, 1000, false, true),
                                            row(1, "try", 0, 400, 700, false, true),
                                            row(2, "deeper", 1, 600, 900, true, true),
                                            row(3, "side", 0, 200, 300, false, false)}}}));
    ASSERT_EQ(a.session.Branches().size(), 4);
}
}  // namespace

TEST(TtdStudioSession, ABranchsSubtreeHoldsEveryBranchForkedFromItDirectlyOrNot)
{
    Attached a;
    FourBranches(a);
    auto ids = [&](int branch) {
        QVector<int> out;
        for (int i : a.session.Subtree(branch))
            out.append(a.session.Branches()[i].id);
        std::sort(out.begin() + 1, out.end());
        return out;
    };
    EXPECT_EQ(ids(1), (QVector<int>{1, 2}));
    EXPECT_EQ(ids(3), (QVector<int>{3}));
    EXPECT_EQ(ids(0), (QVector<int>{0, 1, 2, 3}));
    EXPECT_TRUE(a.session.Subtree(42).isEmpty());
}

TEST(TtdStudioSession, DeletingABranchOffTheLineageAsksTheEmulatorAtOnce)
{
    Attached a;
    FourBranches(a);
    a.session.DeleteBranch(3);
    const QVector<int> calls = a.connection.Pending("ttd/branches/3?force=true");
    ASSERT_EQ(calls.size(), 1);
    EXPECT_EQ(a.connection.calls[calls.first()].method, "DELETE");
    EXPECT_EQ(a.connection.Count("/switch"), 0);
    const int reads = a.connection.Count("ttd/branches?");
    a.connection.Answer("ttd/branches/3?force=true", 200, QJsonObject{{"deleted", true}});
    EXPECT_EQ(a.connection.Count("ttd/branches?"), reads + 1) << "the tree is read again";
}

TEST(TtdStudioSession, DeletingABranchOnTheLineageGoesToItsParentAtTheForkFirst)
{
    Attached a;
    FourBranches(a);
    a.session.DeleteBranch(1);
    ASSERT_EQ(a.connection.Pending("ttd/branches/0/switch").size(), 1);
    EXPECT_EQ(a.connection.Count("ttd/branches/1?force=true"), 0) << "the emulator keeps the machine's own line";
    ASSERT_TRUE(a.connection.Answer("ttd/branches/0/switch", 200, QJsonObject{{"arrived_at", QJsonObject{{"frame", 1000}}}}));
    const QVector<int> seek = a.connection.Pending("ttd/seek");
    ASSERT_EQ(seek.size(), 1);
    EXPECT_EQ(a.connection.calls[seek.first()].body.toObject().value("frame").toInteger(), 400);
    ASSERT_EQ(a.connection.Pending("ttd/branches/1?force=true").size(), 1);
    // A branch that recorded nothing since its fork is gone once the machine leaves it: 404 is not an error
    a.connection.Answer("ttd/branches/1?force=true", 404, QJsonObject{{"error", "no such branch"}});
    EXPECT_TRUE(a.session.LastError().isEmpty());
}

TEST(TtdStudioSession, DeletingTheTrunkStopsTheRecordingAndClearsTheHistory)
{
    Attached a;
    FourBranches(a);
    QJsonObject recording = PositionValue(1000);
    recording["state"] = "recording";
    a.connection.Push("ttd.position", kId, recording);
    ASSERT_TRUE(a.session.Recording());
    // The state change read the tree again: answered, so the count below sees only the delete's own read
    while (a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{}}}))
    {
    }
    FourBranches(a);
    a.session.DeleteBranch(0);
    ASSERT_EQ(a.connection.Pending("ttd/stop").size(), 1);
    EXPECT_EQ(a.connection.Count("ttd/invalidate"), 0) << "the emulator refuses to clear while recording";
    a.connection.Answer("ttd/stop", 200, QJsonObject{{"stopped", true}});
    ASSERT_EQ(a.connection.Pending("ttd/invalidate").size(), 1);
    EXPECT_TRUE(std::none_of(a.connection.calls.begin(), a.connection.calls.end(),
                             [](const auto& call) { return call.method == "DELETE"; }))
        << "the trunk is never DELETEd";
    const int reads = a.connection.Count("ttd/branches?");
    a.connection.Answer("ttd/invalidate", 200, QJsonObject{{"invalidated", true}});
    EXPECT_EQ(a.connection.Count("ttd/branches?"), reads + 1);
    EXPECT_TRUE(a.session.LastError().isEmpty());
}

TEST(TtdStudioSession, BranchEditsArePatchesAndTheTreeIsReadAgain)
{
    Attached a;
    FourBranches(a);
    auto lastBody = [&] {
        const QVector<int> pending = a.connection.Pending("ttd/branches/3");
        EXPECT_FALSE(pending.isEmpty());
        if (pending.isEmpty())
            return QJsonObject();
        EXPECT_EQ(a.connection.calls[pending.last()].method, "PATCH");
        return a.connection.calls[pending.last()].body.toObject();
    };
    a.session.RenameBranch(3, QStringLiteral("  boss fight "));
    EXPECT_EQ(lastBody().value("name").toString(), "boss fight");
    a.session.SetBranchColor(3, 21);
    EXPECT_EQ(lastBody().value("color").toInt(), 21);
    a.session.SetBranchColor(3, -1);
    EXPECT_EQ(lastBody().value("color").toInt(), -1) << "-1 clears it";
    a.session.SetBranchTags(3, {QStringLiteral("speedrun"), QStringLiteral("bug")});
    EXPECT_EQ(lastBody().value("tags").toArray().size(), 2);
    a.session.SetBranchTags(3, {});
    EXPECT_EQ(lastBody().value("tags").toString(), "") << "no tags: an empty string clears them";
    a.session.SetBranchNote(3, QStringLiteral("dies at the door"));
    EXPECT_EQ(lastBody().value("note").toString(), "dies at the door");
    a.session.SetBranchPinned(3, true);
    EXPECT_TRUE(lastBody().value("pinned").toBool());
    const int before = a.connection.Count("ttd/branches/3");
    a.session.RenameBranch(3, QStringLiteral("   "));
    EXPECT_EQ(a.connection.Count("ttd/branches/3"), before) << "an empty name is not sent";

    const int reads = a.connection.Count("ttd/branches?");
    a.connection.Answer("ttd/branches/3", 200, QJsonObject{{"updated", true}});
    EXPECT_EQ(a.connection.Count("ttd/branches?"), reads + 1);
}

TEST(TtdStudioSession, BeforeTheFirstForkMainsMetadataIsReadFromItsBranchInfo)
{
    Attached a;
    a.connection.Push("ttd.branches", kId, QJsonObject{{"revision", 41}});
    ASSERT_TRUE(a.connection.Answer("ttd/branches?", 200, QJsonObject{{"branches", QJsonArray{}}}));
    ASSERT_EQ(a.session.Branches().size(), 1) << "main stands in for the one line";
    ASSERT_TRUE(a.connection.Answer(
        "ttd/branches/0", 200,
        QJsonObject{{"branch", QJsonObject{{"id", 0}, {"name", "trunk"}, {"parent", QJsonValue()}, {"color", 9},
                                           {"tags", QJsonArray{"boss"}}, {"note", "door"}, {"pinned", true}}}}));
    const Branch& main = a.session.Branches().first();
    EXPECT_EQ(main.color, 9);
    EXPECT_EQ(main.tags, QStringList{"boss"});
    EXPECT_EQ(main.note, "door");
    EXPECT_TRUE(main.pinned);
    EXPECT_EQ(DisplayName(main.name), "main");
}

}  // namespace studio
