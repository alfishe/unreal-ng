/// @file hostinputsession_test.cpp
/// @brief HostInputSession (the client side shared by unreal-qt and the iOS embed layer) on a real machine: the
/// machine default gives the first pad the Kempston connector, a loaded program's keys reach the profile context
/// through the signature hook, the user's choice of no connector wins and goes back to the automatic one, and the
/// owner the automation planes see answers through the session.

#include <gtest/gtest.h>

#include <memory>
#include <string>

#include "_helpers/emulatortesthelper.h"
#include "emulator/emulator.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/controllers/hostinputsession.h"
#include "fake/fakebackend.h"
#include "hostinputservice.h"
#include "router/inputrouter.h"

using namespace controllers;

// Boot-bound (~20 ms): one Pentagon, no frames run
TEST(HostInputSession_Test, AssignsKempstonTakesProgramKeysAndHonoursTheUserChoice)
{
    Emulator* emulator = EmulatorTestHelper::CreateStandardEmulator("PENTAGON", LoggerLevel::LogError);
    ASSERT_NE(emulator, nullptr);
    const std::shared_ptr<Emulator> held(emulator, [](Emulator*) {});  // the helper owns it

    HostInputService service;
    auto fake = std::make_unique<FakeBackend>();
    FakeBackend* pads = fake.get();
    std::string error;
    ASSERT_TRUE(service.AddBackend(std::move(fake), error)) << error;
    ASSERT_TRUE(pads->Connect({"fake:1", "Pad", "xbox", {}, {}}));

    ProfileStore profiles;
    int signs = 0;
    ProgramSigner signer;
    signer.file = [&signs](const std::string& path, ProfileContext& context, std::string&) {
        ++signs;
        context.fileSha256 = {"sha-of-" + path};
        context.signatures = {"tap:content"};
        return true;
    };
    int resolved = 0;
    HostInputSessionEvents events;
    events.resolved = [&resolved] { ++resolved; };
    HostInputSession session(service, profiles, signer, events);

    session.Attach(held);
    ASSERT_EQ(session.Attached(), emulator);
    session.Reapply();
    EXPECT_EQ(resolved, 1);
    EXPECT_EQ(service.Router().PlayerConnector("fake:1"), "kempston") << "the machine default";
    EXPECT_EQ(session.Context().machine, "pentagon");

    session.OnFileLoaded("another-instance", "/games/other.tap");
    EXPECT_EQ(signs, 0) << "another instance's load is not this program";
    session.OnFileLoaded(emulator->GetId(), "/games/game.tap");
    EXPECT_EQ(signs, 1);
    EXPECT_EQ(session.FileName(), "game.tap");
    ASSERT_EQ(session.Context().fileSha256.size(), 1u);
    EXPECT_EQ(session.Context().fileSha256.front(), "sha-of-/games/game.tap");
    EXPECT_EQ(session.Context().signatures, std::vector<std::string>{"tap:content"});

    HostInputSessionOwner owner(session, "/user/controllers");
    std::string message;
    EXPECT_EQ(owner.ChoosePlayerConnector("fake:1", "none", message), "") << message;
    EXPECT_EQ(owner.PlayerChoice("fake:1"), "none");
    EXPECT_EQ(service.Router().PlayerConnector("fake:1"), "");
    EXPECT_EQ(owner.ChoosePlayerConnector("fake:1", "no-such", message), "bad-request");
    EXPECT_EQ(owner.ChoosePlayerConnector("fake:1", "", message), "") << message;
    EXPECT_EQ(service.Router().PlayerConnector("fake:1"), "kempston") << "back to the automatic choice";
    EXPECT_EQ(owner.MachineInputs().Find("machine")->AsString(), "pentagon");
    EXPECT_EQ(owner.Input(), &service);

    session.Detach();
    EXPECT_EQ(session.Attached(), nullptr);
    EXPECT_EQ(owner.ChoosePlayerConnector("fake:1", "kempston", message), "unavailable");
    EmulatorTestHelper::CleanupEmulator(emulator);
}
