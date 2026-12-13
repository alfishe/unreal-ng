#include "checks.h"

#include <cctype>
#include <limits>

namespace checks
{

std::string SplitComparison(const std::string& text, Compare& compare)
{
    static const struct
    {
        const char* prefix;
        Compare compare;
    } kPrefixes[] = {{">=", Compare::Ge}, {"<=", Compare::Le}, {"!=", Compare::Ne},
                     {"==", Compare::Eq}, {">", Compare::Gt},  {"<", Compare::Lt}};
    for (const auto& p : kPrefixes)
    {
        const std::string prefix = p.prefix;
        if (text.compare(0, prefix.size(), prefix) == 0)
        {
            compare = p.compare;
            return text.substr(prefix.size());
        }
    }
    compare = Compare::Eq;
    return text;
}

bool ParseNumber(const std::string& text, int64_t& value)
{
    std::string digits = text;
    bool negative = false;
    int base = 10;
    if (!digits.empty() && digits[0] == '-')
    {
        negative = true;
        digits.erase(0, 1);
    }
    if (!digits.empty() && (digits[0] == '$' || digits[0] == '#'))
    {
        digits.erase(0, 1);
        base = 16;
    }
    else if (digits.size() > 2 && digits[0] == '0' && (digits[1] == 'x' || digits[1] == 'X'))
    {
        digits.erase(0, 2);
        base = 16;
    }
    else if (digits.size() > 1 && (digits.back() == 'h' || digits.back() == 'H'))
    {
        digits.pop_back();
        base = 16;
    }
    if (digits.empty() || digits.size() > 19)
        return false;
    uint64_t magnitude = 0;
    for (const char c : digits)
    {
        const unsigned char u = static_cast<unsigned char>(c);
        if (base == 16 ? !std::isxdigit(u) : !std::isdigit(u))
            return false;
        const uint64_t digit = std::isdigit(u) ? u - '0' : (std::tolower(u) - 'a' + 10);
        if (magnitude > (std::numeric_limits<uint64_t>::max() - digit) / base)
            return false;
        magnitude = magnitude * base + digit;
    }
    const uint64_t limit = negative ? uint64_t(std::numeric_limits<int64_t>::max()) + 1
                                    : uint64_t(std::numeric_limits<int64_t>::max());
    if (magnitude > limit)
        return false;
    value = negative ? (magnitude == limit ? std::numeric_limits<int64_t>::min() : -static_cast<int64_t>(magnitude))
                     : static_cast<int64_t>(magnitude);
    return true;
}

bool ParseCompareName(const std::string& name, Compare& compare)
{
    for (Compare c : {Compare::Eq, Compare::Ne, Compare::Lt, Compare::Le, Compare::Gt, Compare::Ge})
        if (name == CompareName(c))
        {
            compare = c;
            return true;
        }
    return false;
}

const char* CompareName(Compare compare)
{
    switch (compare)
    {
        case Compare::Eq: return "eq";
        case Compare::Ne: return "ne";
        case Compare::Lt: return "lt";
        case Compare::Le: return "le";
        case Compare::Gt: return "gt";
        case Compare::Ge: return "ge";
    }
    return "eq";
}

const char* CompareSymbol(Compare compare)
{
    switch (compare)
    {
        case Compare::Eq: return "==";
        case Compare::Ne: return "!=";
        case Compare::Lt: return "<";
        case Compare::Le: return "<=";
        case Compare::Gt: return ">";
        case Compare::Ge: return ">=";
    }
    return "==";
}

bool ParseValueType(const std::string& name, ValueType& type)
{
    for (ValueType t : {ValueType::U8, ValueType::U16LE, ValueType::U32LE, ValueType::I8, ValueType::I16LE,
                        ValueType::I32LE, ValueType::U16BE})
        if (name == ValueTypeName(t))
        {
            type = t;
            return true;
        }
    return false;
}

const char* ValueTypeName(ValueType type)
{
    switch (type)
    {
        case ValueType::U8: return "u8";
        case ValueType::U16LE: return "u16le";
        case ValueType::U32LE: return "u32le";
        case ValueType::I8: return "i8";
        case ValueType::I16LE: return "i16le";
        case ValueType::I32LE: return "i32le";
        case ValueType::U16BE: return "u16be";
    }
    return "u8";
}

size_t ValueSize(ValueType type)
{
    switch (type)
    {
        case ValueType::U8:
        case ValueType::I8: return 1;
        case ValueType::U16LE:
        case ValueType::I16LE:
        case ValueType::U16BE: return 2;
        case ValueType::U32LE:
        case ValueType::I32LE: return 4;
    }
    return 1;
}

int64_t DecodeValue(const uint8_t* b, ValueType type)
{
    switch (type)
    {
        case ValueType::U8: return b[0];
        case ValueType::I8: return static_cast<int8_t>(b[0]);
        case ValueType::U16LE: return static_cast<uint16_t>(b[0] | b[1] << 8);
        case ValueType::I16LE: return static_cast<int16_t>(static_cast<uint16_t>(b[0] | b[1] << 8));
        case ValueType::U16BE: return static_cast<uint16_t>(b[1] | b[0] << 8);
        case ValueType::U32LE:
            return static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 | static_cast<uint32_t>(b[2]) << 16 |
                   static_cast<uint32_t>(b[3]) << 24;
        case ValueType::I32LE:
            return static_cast<int32_t>(static_cast<uint32_t>(b[0]) | static_cast<uint32_t>(b[1]) << 8 |
                                        static_cast<uint32_t>(b[2]) << 16 | static_cast<uint32_t>(b[3]) << 24);
    }
    return 0;
}

bool CheckedAdd(int64_t a, int64_t b, int64_t& out)
{
    if ((b > 0 && a > std::numeric_limits<int64_t>::max() - b) ||
        (b < 0 && a < std::numeric_limits<int64_t>::min() - b))
        return false;
    out = a + b;
    return true;
}

bool CheckedSub(int64_t a, int64_t b, int64_t& out)
{
    if ((b < 0 && a > std::numeric_limits<int64_t>::max() + b) ||
        (b > 0 && a < std::numeric_limits<int64_t>::min() + b))
        return false;
    out = a - b;
    return true;
}

bool ApplyMaskAdd(int64_t value, const std::optional<int64_t>& mask, const std::optional<int64_t>& add, int64_t& out)
{
    if (mask)
        value &= *mask;
    if (add)
        return CheckedAdd(value, *add, out);
    out = value;
    return true;
}

}  // namespace checks
