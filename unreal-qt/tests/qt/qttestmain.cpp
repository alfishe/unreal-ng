// unreal-qt-tests entry point: one QApplication on the offscreen platform for every suite

#include <QApplication>
#include <QSettings>
#include <QTemporaryDir>
#include <gtest/gtest.h>

#include "common/encoderconfig.h"
#include "_helpers/testpathhelper.h"

#ifdef UNREAL_VULKAN
#include "sharedvulkandevice.h"
#endif

int main(int argc, char** argv)
{
    // The temp directory is this process's scratch folder (QTemporaryDir, QDir::tempPath, the code under test): never
    // the system temp directory (core/tests/main.cpp)
    TestPathHelper::RedirectTempToScratch();
    // UNREAL_QT_TEST_PLATFORM=cocoa (or xcb, windows) runs the suites on the real platform: real fonts and metrics,
    // for the checks that depend on them (InkCentre_Test). Default: offscreen
    const QByteArray platform = qgetenv("UNREAL_QT_TEST_PLATFORM");
    qputenv("QT_QPA_PLATFORM", platform.isEmpty() ? QByteArray("offscreen") : platform);
#ifdef _WIN32
    // The offscreen platform on Windows finds no fonts of its own (it looks in Qt's lib/fonts): every glyph is then a
    // 12 px box, a short check box label is 190 px wide and the width checks fail. The system's fonts give real metrics
    if (platform.isEmpty() && qEnvironmentVariableIsEmpty("QT_QPA_FONTDIR"))
        qputenv("QT_QPA_FONTDIR", qgetenv("WINDIR") + "\\Fonts");
#endif
    QApplication app(argc, argv);
    // Settings of their own, in a folder that goes away (under scratch/), never the user's: an INI file on every platform. Without an
    // organization name QSettings() writes nothing on Windows (the registry), so a choice kept per model was lost there
    QTemporaryDir settingsFolder;
    QCoreApplication::setOrganizationName(QStringLiteral("Unreal-NG-Tests"));
    QCoreApplication::setApplicationName(QStringLiteral("unreal-qt-tests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settingsFolder.path());
    // Recordings with the defaults encode in software, as in core-tests (core/tests/main.cpp)
    EncoderConfig::SetHardwareDefault(false);
    ::testing::InitGoogleTest(&argc, argv);
    const int result = RUN_ALL_TESTS();
#ifdef UNREAL_VULKAN
    testgpu::ReleaseSharedVulkanDevices();  // the run's devices, while the QApplication is still there
#endif
    return result;
}
