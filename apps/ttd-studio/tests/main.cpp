// unreal-ttd-studio-tests: one QApplication on the offscreen platform for every suite

#include <QApplication>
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
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
