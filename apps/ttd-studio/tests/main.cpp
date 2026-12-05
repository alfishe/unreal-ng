// unreal-ttd-studio-tests: one QApplication on the offscreen platform for every suite

#include <QApplication>
#include <QDir>
#include <QSettings>
#include <gtest/gtest.h>

#include "_helpers/testpathhelper.h"

int main(int argc, char** argv)
{
    // The temp directory is this process's scratch folder (QTemporaryDir, the code under test): never the system temp
    // directory (core/tests/main.cpp)
    TestPathHelper::RedirectTempToScratch();
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM"))
        qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    // The views remember their state (QSettings): the tests' own file in the scratch folder, empty at the start
    QApplication::setOrganizationName(QStringLiteral("unreal-ng-tests"));
    QApplication::setApplicationName(QStringLiteral("unreal-ttd-studio-tests"));
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, QDir::tempPath());
    QSettings().clear();
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
