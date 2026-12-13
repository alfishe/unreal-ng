#pragma once

/// @file checks.h
/// @brief The check evaluator shared by the L3 experiment runner (l3experiment.h) and test plans
/// (docs/inprogress/2026-12-10-inspeccy-borrowings/02-test-plans.md): comparisons written as text or by name, their
/// verdict on an actual value, and typed values read from bytes with a mask and an offset, overflow-checked. No
/// emulator state: the callers read the machine and pass the values.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace checks
{

enum class Compare : uint8_t
{
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
};

/// Split a leading comparison off @p text: ">=", "<=", "!=", "==", ">", "<" (none: Eq); returns the rest
std::string SplitComparison(const std::string& text, Compare& compare);
/// "eq" "ne" "lt" "le" "gt" "ge" (a plan's `compare` field); false for anything else
bool ParseCompareName(const std::string& name, Compare& compare);
/// "eq" ... "ge"
const char* CompareName(Compare compare);
/// "==" "!=" "<" "<=" ">" ">="
const char* CompareSymbol(Compare compare);

/// A number as every surface writes it: decimal (an optional '-'), "$8000", "#8000", "0x8000", "8000h"; false for
/// anything else or a value outside int64
bool ParseNumber(const std::string& text, int64_t& value);

/// Whether @p actual compares to @p expected as @p compare says
template <typename T>
constexpr bool Holds(T actual, Compare compare, T expected)
{
    switch (compare)
    {
        case Compare::Eq: return actual == expected;
        case Compare::Ne: return actual != expected;
        case Compare::Lt: return actual < expected;
        case Compare::Le: return actual <= expected;
        case Compare::Gt: return actual > expected;
        case Compare::Ge: return actual >= expected;
    }
    return false;
}

/// The types a memory operand reads as
enum class ValueType : uint8_t
{
    U8,
    U16LE,
    U32LE,
    I8,
    I16LE,
    I32LE,
    U16BE,
};

/// "u8" "u16le" "u32le" "i8" "i16le" "i32le" "u16be"; false for anything else
bool ParseValueType(const std::string& name, ValueType& type);
const char* ValueTypeName(ValueType type);
/// The bytes the type reads
size_t ValueSize(ValueType type);
/// The value of ValueSize(type) bytes at @p bytes
int64_t DecodeValue(const uint8_t* bytes, ValueType type);

/// value & mask, then + add; false when the sum leaves int64 (never wraps)
bool ApplyMaskAdd(int64_t value, const std::optional<int64_t>& mask, const std::optional<int64_t>& add, int64_t& out);
/// a + b, a - b without wrapping: false when the result leaves int64
bool CheckedAdd(int64_t a, int64_t b, int64_t& out);
bool CheckedSub(int64_t a, int64_t b, int64_t& out);

}  // namespace checks
