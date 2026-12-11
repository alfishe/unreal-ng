// The shared check evaluator (debugger/checks/checks.h): comparisons by text and by name, their verdicts, typed values
// with mask and add, overflow refused. The L3 experiment tests (analysisl3_test.cpp) cover it through the runner.

#include "stdafx.h"
#include "pch.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>

#include "debugger/checks/checks.h"

using checks::Compare;
using checks::ValueType;

TEST(Checks_Test, SplitComparisonTakesTheLongestPrefix)
{
    Compare c = Compare::Ne;
    EXPECT_EQ(checks::SplitComparison(">=5", c), "5");
    EXPECT_EQ(c, Compare::Ge);
    EXPECT_EQ(checks::SplitComparison("<=$10", c), "$10");
    EXPECT_EQ(c, Compare::Le);
    EXPECT_EQ(checks::SplitComparison("!=0", c), "0");
    EXPECT_EQ(c, Compare::Ne);
    EXPECT_EQ(checks::SplitComparison("==7", c), "7");
    EXPECT_EQ(c, Compare::Eq);
    EXPECT_EQ(checks::SplitComparison(">0", c), "0");
    EXPECT_EQ(c, Compare::Gt);
    EXPECT_EQ(checks::SplitComparison("<3", c), "3");
    EXPECT_EQ(c, Compare::Lt);
    EXPECT_EQ(checks::SplitComparison("42", c), "42");
    EXPECT_EQ(c, Compare::Eq) << "no prefix: equal";
}

TEST(Checks_Test, NamesRoundTrip)
{
    for (Compare c : {Compare::Eq, Compare::Ne, Compare::Lt, Compare::Le, Compare::Gt, Compare::Ge})
    {
        Compare back = Compare::Eq;
        ASSERT_TRUE(checks::ParseCompareName(checks::CompareName(c), back));
        EXPECT_EQ(back, c);
        Compare split = Compare::Eq;
        EXPECT_EQ(checks::SplitComparison(std::string(checks::CompareSymbol(c)) + "1", split), "1");
        EXPECT_EQ(split, c);
    }
    Compare c = Compare::Eq;
    EXPECT_FALSE(checks::ParseCompareName("equal", c));
}

TEST(Checks_Test, HoldsSignedAndUnsigned)
{
    EXPECT_TRUE(checks::Holds<uint64_t>(3, Compare::Gt, 0));
    EXPECT_FALSE(checks::Holds<uint64_t>(0, Compare::Gt, 0));
    EXPECT_TRUE(checks::Holds<uint64_t>(5, Compare::Ge, 5));
    EXPECT_TRUE(checks::Holds<uint64_t>(4, Compare::Le, 5));
    EXPECT_TRUE(checks::Holds<uint64_t>(4, Compare::Ne, 5));
    EXPECT_TRUE(checks::Holds<int64_t>(-1, Compare::Lt, 0));
    EXPECT_FALSE(checks::Holds<int64_t>(-1, Compare::Eq, 0xFF));
}

TEST(Checks_Test, TypedValuesDecode)
{
    const uint8_t bytes[] = {0xFE, 0xFF, 0x34, 0x12};
    struct
    {
        ValueType type;
        size_t size;
        int64_t value;
    } cases[] = {{ValueType::U8, 1, 0xFE},           {ValueType::I8, 1, -2},
                 {ValueType::U16LE, 2, 0xFFFE},      {ValueType::I16LE, 2, -2},
                 {ValueType::U16BE, 2, 0xFEFF},      {ValueType::U32LE, 4, 0x1234FFFE},
                 {ValueType::I32LE, 4, 0x1234FFFE}};
    for (const auto& c : cases)
    {
        EXPECT_EQ(checks::ValueSize(c.type), c.size) << checks::ValueTypeName(c.type);
        EXPECT_EQ(checks::DecodeValue(bytes, c.type), c.value) << checks::ValueTypeName(c.type);
        ValueType back = ValueType::U8;
        ASSERT_TRUE(checks::ParseValueType(checks::ValueTypeName(c.type), back));
        EXPECT_EQ(back, c.type);
    }
    const uint8_t negative[] = {0x00, 0x00, 0x00, 0x80};
    EXPECT_EQ(checks::DecodeValue(negative, ValueType::I32LE), std::numeric_limits<int32_t>::min());
    ValueType t = ValueType::U8;
    EXPECT_FALSE(checks::ParseValueType("u24", t));
}

TEST(Checks_Test, MaskAndAddAreCheckedNotWrapped)
{
    int64_t out = 0;
    ASSERT_TRUE(checks::ApplyMaskAdd(0x1234, 0xFF, 1, out));
    EXPECT_EQ(out, 0x35);
    ASSERT_TRUE(checks::ApplyMaskAdd(10, std::nullopt, -20, out));
    EXPECT_EQ(out, -10);
    EXPECT_FALSE(checks::ApplyMaskAdd(std::numeric_limits<int64_t>::max(), std::nullopt, 1, out));
    EXPECT_FALSE(checks::CheckedSub(std::numeric_limits<int64_t>::min(), 1, out));
    ASSERT_TRUE(checks::CheckedSub(5, 7, out));
    EXPECT_EQ(out, -2);
}

TEST(Checks_Test, NumbersInEveryNotation)
{
    int64_t v = 0;
    for (const char* text : {"$8000", "#8000", "0x8000", "8000h", "32768"})
    {
        ASSERT_TRUE(checks::ParseNumber(text, v)) << text;
        EXPECT_EQ(v, 0x8000) << text;
    }
    ASSERT_TRUE(checks::ParseNumber("-5", v));
    EXPECT_EQ(v, -5);
    ASSERT_TRUE(checks::ParseNumber("-9223372036854775808", v));
    EXPECT_EQ(v, std::numeric_limits<int64_t>::min());
    EXPECT_FALSE(checks::ParseNumber("9223372036854775808", v)) << "outside int64";
    EXPECT_FALSE(checks::ParseNumber("", v));
    EXPECT_FALSE(checks::ParseNumber("$", v));
    EXPECT_FALSE(checks::ParseNumber("12x", v));
    EXPECT_FALSE(checks::ParseNumber("#GG", v));
}
