#include "stdafx.h"
#include "gtest/gtest.h"

#include <string>
#include <vector>

#include "debugger/ttd/ttdportclassifier.h"
#include "emulator/emulatorcontext.h"
#include "emulator/io/mouse/mouse.h"
#include "emulator/ports/models/portdecoder_pentagon128.h"

/// @file ttdportclassifier_test.cpp
/// @brief Which device a port access belongs to, for the TTD timeline, explain-frame and cause chain: what the address
/// alone cannot tell, the access does. On a Pentagon with TR-DOS, a SounDrive and a Kempston mouse, the TR-DOS FDC's
/// ports (#xx1F ... #xxFF) are also the SounDrive's mode-1 DACs and the mouse's buttons by address; the FDC is on the
/// bus only while TR-DOS is paged in (code in the ROM area), the mouse is only read, the DACs only written.

namespace
{
struct Pentagon
{
    EmulatorContext context{LoggerLevel::LogError};
    Mouse mouse{&context};
    std::vector<ttd::TTDTimelineDevice> devices;

    Pentagon()
    {
        context.pMouse = &mouse;
        context.config.mem_model = MM_PENTAGON;
        context.config.trdos_present = true;
        context.config.sound.sd = true;
        context.config.sound.sdMode = 0;
    }

    std::string Name(ttd::PortClassifier& classifier, uint16_t port, bool out, ttd::PortClassifier::From from)
    {
        const int16_t d = classifier.DeviceOf(port, out, from);
        return d >= 0 ? devices[static_cast<size_t>(d)].name : std::string("-");
    }
};

bool Starts(const std::string& name, const char* prefix)
{
    return name.rfind(prefix, 0) == 0;
}
}  // namespace

TEST(TTDPortClassifier, TrdosPortsAreTheFdcFromTheRomAndTheOtherDevicesElsewhere)
{
    Pentagon p;
    PortDecoder_Pentagon128 decoder(&p.context);
    ttd::PortClassifier classifier(&decoder, p.devices);
    using From = ttd::PortClassifier::From;

    // TR-DOS writes the command register with the high byte anything (OUT (C),A): from the ROM the FDC
    const std::string command = p.Name(classifier, 0x3A1F, true, From::Rom);
    EXPECT_TRUE(Starts(command, "Beta128 FDC status/command")) << command;
    EXPECT_TRUE(Starts(p.Name(classifier, 0x007F, false, From::Rom), "Beta128 FDC data"));
    EXPECT_TRUE(Starts(p.Name(classifier, 0x12FF, true, From::Rom), "Beta128 system register"));

    // The same write from a program in RAM: the FDC is off the bus, the SounDrive's mode-1 DAC takes #1F, never the
    // mouse (it is only read)
    const std::string dac = p.Name(classifier, 0x3A1F, true, From::Ram);
    EXPECT_TRUE(Starts(dac, "SoundDrive quad DAC mode 1")) << dac;
    for (const From from : {From::Rom, From::Ram, From::Unknown})
        EXPECT_FALSE(Starts(p.Name(classifier, 0xFADF, true, from), "Kempston mouse")) << "a write is not the mouse";

    // A read of the mouse's buttons from a program is the mouse; the DAC is never read
    const std::string buttons = p.Name(classifier, 0xFADF, false, From::Ram);
    EXPECT_TRUE(Starts(buttons, "Kempston mouse buttons")) << buttons;
    EXPECT_FALSE(Starts(p.Name(classifier, 0x001F, false, From::Ram), "SoundDrive"));
}
