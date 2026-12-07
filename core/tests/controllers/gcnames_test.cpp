/// @file gcnames_test.cpp
/// @brief The ids of `gc:` devices (architecture.md §5), the same on macOS (IOHID's companion) and iOS (the
/// GameController backend): the vendor name's slug and the first free number.

#include <gtest/gtest.h>

#include <set>
#include <string>

#include "gcnames.h"

using namespace controllers;

TEST(GcNames_Test, SlugIsLowerCaseWithOneDashPerRun)
{
    EXPECT_EQ(GcSlug("DualSense Wireless Controller"), "dualsense-wireless-controller");
    EXPECT_EQ(GcSlug("Xbox Wireless Controller"), "xbox-wireless-controller");
    EXPECT_EQ(GcSlug("  Pro  Controller (L/R) "), "pro-controller-l-r");
    EXPECT_EQ(GcSlug(""), "pad");
    EXPECT_EQ(GcSlug("---"), "pad");
}

TEST(GcNames_Test, DeviceIdTakesTheFirstFreeNumber)
{
    std::set<std::string> taken;
    const auto isTaken = [&taken](const std::string& id) { return taken.count(id) != 0; };
    const std::string first = GcDeviceId("DualSense Wireless Controller", isTaken);
    EXPECT_EQ(first, "gc:dualsense-wireless-controller#1");
    taken.insert(first);
    EXPECT_EQ(GcDeviceId("DualSense Wireless Controller", isTaken), "gc:dualsense-wireless-controller#2");
    EXPECT_EQ(GcDeviceId("Xbox Wireless Controller", isTaken), "gc:xbox-wireless-controller#1");
    taken.insert("gc:dualsense-wireless-controller#2");
    taken.erase(first);  // the first pad went: its number is free again
    EXPECT_EQ(GcDeviceId("DualSense Wireless Controller", isTaken), first);
}
