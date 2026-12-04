#pragma once

// The repository's disk images (testdata/loaders/...) and a scratch folder for files the tests write

#include <filesystem>
#include <string>

namespace unrealdisk::testing
{
/// The repository's testdata/ (testpaths.cpp)
const char* TestDataDir();

inline std::string TestDataPath(const std::string& relative)
{
    return std::string(TestDataDir()) + "/" + relative;
}

/// A fresh folder for one test under the repository's scratch/ (next to testdata/), in a folder of this process that
/// goes away when it ends: never the system temp directory
std::filesystem::path ScratchFolder(const std::string& name);
}  // namespace unrealdisk::testing
