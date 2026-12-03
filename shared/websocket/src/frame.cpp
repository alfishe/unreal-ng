#include "unreal/websocket/frame.h"

#include <algorithm>
#include <array>
#include <cctype>

namespace unreal::ws
{
namespace
{

constexpr std::string_view kGuid = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";

// SHA-1 (FIPS 180-4), for the handshake only.
std::array<std::uint8_t, 20> Sha1(std::string_view data)
{
    std::uint32_t h[5] = {0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476, 0xC3D2E1F0};
    std::string msg(data);
    const std::uint64_t bits = static_cast<std::uint64_t>(data.size()) * 8;
    msg += static_cast<char>(0x80);
    while (msg.size() % 64 != 56)
        msg += '\0';
    for (int i = 7; i >= 0; --i)
        msg += static_cast<char>((bits >> (i * 8)) & 0xFF);
    auto rol = [](std::uint32_t v, int n) { return (v << n) | (v >> (32 - n)); };
    for (std::size_t chunk = 0; chunk < msg.size(); chunk += 64)
    {
        std::uint32_t w[80];
        for (int i = 0; i < 16; ++i)
        {
            const auto* p =
                reinterpret_cast<const unsigned char*>(msg.data() + chunk + static_cast<std::size_t>(i) * 4);
            w[i] = (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) | p[3];
        }
        for (int i = 16; i < 80; ++i)
            w[i] = rol(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4];
        for (int i = 0; i < 80; ++i)
        {
            std::uint32_t f = 0, k = 0;
            if (i < 20)
            {
                f = (b & c) | (~b & d);
                k = 0x5A827999;
            }
            else if (i < 40)
            {
                f = b ^ c ^ d;
                k = 0x6ED9EBA1;
            }
            else if (i < 60)
            {
                f = (b & c) | (b & d) | (c & d);
                k = 0x8F1BBCDC;
            }
            else
            {
                f = b ^ c ^ d;
                k = 0xCA62C1D6;
            }
            const std::uint32_t t = rol(a, 5) + f + e + k + w[i];
            e = d;
            d = c;
            c = rol(b, 30);
            b = a;
            a = t;
        }
        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
    }
    std::array<std::uint8_t, 20> out{};
    for (int i = 0; i < 5; ++i)
        for (int j = 0; j < 4; ++j)
            out[static_cast<std::size_t>(i * 4 + j)] = static_cast<std::uint8_t>(h[i] >> (24 - j * 8));
    return out;
}




bool IsControl(Opcode op)
{
    return (static_cast<std::uint8_t>(op) & 0x8) != 0;
}

}  // namespace

std::string HeaderValue(std::string_view head, std::string_view name)
{
    std::size_t pos = head.find("\r\n");
    while (pos != std::string_view::npos && pos + 2 < head.size())
    {
        const std::size_t next = head.find("\r\n", pos + 2);
        const std::string_view line =
            head.substr(pos + 2, next == std::string_view::npos ? std::string_view::npos : next - pos - 2);
        if (const std::size_t colon = line.find(':');
            colon != std::string_view::npos && EqualsNoCase(line.substr(0, colon), name))
        {
            std::string_view v = line.substr(colon + 1);
            while (!v.empty() && v.front() == ' ')
                v.remove_prefix(1);
            return std::string(v);
        }
        pos = next;
    }
    return {};
}

bool ContainsTokenNoCase(std::string_view list, std::string_view token)
{
    std::size_t i = 0;
    while (i <= list.size())
    {
        std::size_t j = list.find(',', i);
        if (j == std::string_view::npos)
            j = list.size();
        std::string_view item = list.substr(i, j - i);
        while (!item.empty() && item.front() == ' ')
            item.remove_prefix(1);
        while (!item.empty() && item.back() == ' ')
            item.remove_suffix(1);
        if (EqualsNoCase(item, token))
            return true;
        i = j + 1;
    }
    return false;
}

bool EqualsNoCase(std::string_view a, std::string_view b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
           });
}

std::string Base64(std::string_view bytes)
{
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve((bytes.size() + 2) / 3 * 4);
    for (std::size_t i = 0; i < bytes.size(); i += 3)
    {
        const std::size_t n = std::min<std::size_t>(3, bytes.size() - i);
        std::uint32_t v = 0;
        for (std::size_t j = 0; j < 3; ++j)
            v = (v << 8) | (j < n ? static_cast<unsigned char>(bytes[i + j]) : 0u);
        out += kTable[(v >> 18) & 63];
        out += kTable[(v >> 12) & 63];
        out += n > 1 ? kTable[(v >> 6) & 63] : '=';
        out += n > 2 ? kTable[v & 63] : '=';
    }
    return out;
}

std::string AcceptKey(std::string_view key)
{
    std::string joined(key);
    joined += kGuid;
    const auto digest = Sha1(joined);
    return Base64(std::string_view(reinterpret_cast<const char*>(digest.data()), digest.size()));
}

std::string EncodeFrame(Opcode op, std::string_view payload, bool fin, const std::uint8_t* mask)
{
    std::string f;
    f.reserve(payload.size() + 14);
    f += static_cast<char>((fin ? 0x80 : 0x00) | static_cast<std::uint8_t>(op));
    const std::uint8_t maskBit = mask ? 0x80 : 0x00;
    const std::uint64_t n = payload.size();
    if (n < 126)
    {
        f += static_cast<char>(maskBit | n);
    }
    else if (n <= 0xFFFF)
    {
        f += static_cast<char>(maskBit | 126);
        f += static_cast<char>((n >> 8) & 0xFF);
        f += static_cast<char>(n & 0xFF);
    }
    else
    {
        f += static_cast<char>(maskBit | 127);
        for (int i = 7; i >= 0; --i)
            f += static_cast<char>((n >> (i * 8)) & 0xFF);
    }
    if (!mask)
    {
        f += payload;
        return f;
    }
    f.append(reinterpret_cast<const char*>(mask), 4);
    const std::size_t at = f.size();
    f += payload;
    for (std::size_t i = 0; i < payload.size(); ++i)
        f[at + i] = static_cast<char>(static_cast<std::uint8_t>(f[at + i]) ^ mask[i & 3]);
    return f;
}

DecodeResult DecodeFrame(std::string& buffer, Frame& out, std::size_t maxPayload, int* closeCode)
{
    auto fail = [&](int code) {
        if (closeCode)
            *closeCode = code;
        return DecodeResult::Error;
    };
    if (buffer.size() < 2)
        return DecodeResult::NeedMore;
    const auto b0 = static_cast<std::uint8_t>(buffer[0]);
    const auto b1 = static_cast<std::uint8_t>(buffer[1]);
    if (b0 & 0x70)
        return fail(kCloseProtocolError);  // no extension was negotiated
    const auto op = static_cast<Opcode>(b0 & 0x0F);
    switch (op)
    {
        case Opcode::Continuation:
        case Opcode::Text:
        case Opcode::Binary:
        case Opcode::Close:
        case Opcode::Ping:
        case Opcode::Pong:
            break;
        default:
            return fail(kCloseProtocolError);
    }
    const bool fin = (b0 & 0x80) != 0;
    const bool masked = (b1 & 0x80) != 0;
    std::uint64_t n = b1 & 0x7F;
    std::size_t at = 2;
    if (n == 126)
    {
        if (buffer.size() < 4)
            return DecodeResult::NeedMore;
        n = (std::uint64_t{static_cast<std::uint8_t>(buffer[2])} << 8) | static_cast<std::uint8_t>(buffer[3]);
        at = 4;
    }
    else if (n == 127)
    {
        if (buffer.size() < 10)
            return DecodeResult::NeedMore;
        n = 0;
        for (int i = 0; i < 8; ++i)
            n = (n << 8) | static_cast<std::uint8_t>(buffer[static_cast<std::size_t>(2 + i)]);
        if (n >> 63)
            return fail(kCloseProtocolError);
        at = 10;
    }
    if (IsControl(op) && (!fin || n > 125))
        return fail(kCloseProtocolError);
    if (n > maxPayload)
        return fail(kCloseTooBig);
    std::uint8_t mask[4] = {};
    if (masked)
    {
        if (buffer.size() < at + 4)
            return DecodeResult::NeedMore;
        for (int i = 0; i < 4; ++i)
            mask[i] = static_cast<std::uint8_t>(buffer[at + static_cast<std::size_t>(i)]);
        at += 4;
    }
    if (buffer.size() - at < n)
        return DecodeResult::NeedMore;
    out.op = op;
    out.fin = fin;
    out.masked = masked;
    out.payload.assign(buffer, at, static_cast<std::size_t>(n));
    if (masked)
        for (std::size_t i = 0; i < out.payload.size(); ++i)
            out.payload[i] = static_cast<char>(static_cast<std::uint8_t>(out.payload[i]) ^ mask[i & 3]);
    buffer.erase(0, at + static_cast<std::size_t>(n));
    return DecodeResult::Frame;
}

bool ParseUrl(std::string_view url, ParsedUrl* out, std::string* error)
{
    auto fail = [&](const char* why) {
        if (error)
            *error = std::string(why) + ": " + std::string(url);
        return false;
    };
    constexpr std::string_view kScheme = "ws://";
    if (url.substr(0, kScheme.size()) != kScheme)
        return fail(url.substr(0, 6) == "wss://" ? "wss:// is not supported" : "not a ws:// URL");
    std::string_view rest = url.substr(kScheme.size());
    const std::size_t slash = rest.find('/');
    std::string_view authority = rest.substr(0, slash);
    ParsedUrl u;
    u.path = slash == std::string_view::npos ? "/" : std::string(rest.substr(slash));
    std::string_view port;
    if (!authority.empty() && authority.front() == '[')
    {
        const std::size_t close = authority.find(']');
        if (close == std::string_view::npos)
            return fail("bad IPv6 host");
        u.host = std::string(authority.substr(1, close - 1));
        if (close + 1 < authority.size())
        {
            if (authority[close + 1] != ':')
                return fail("bad host");
            port = authority.substr(close + 2);
        }
    }
    else
    {
        const std::size_t colon = authority.rfind(':');
        u.host = std::string(authority.substr(0, colon));
        if (colon != std::string_view::npos)
            port = authority.substr(colon + 1);
    }
    if (u.host.empty())
        return fail("no host");
    if (!port.empty())
    {
        int p = 0;
        for (char c : port)
        {
            if (c < '0' || c > '9')
                return fail("bad port");
            p = p * 10 + (c - '0');
            if (p > 65535)
                return fail("bad port");
        }
        u.port = p;
    }
    *out = std::move(u);
    return true;
}

}  // namespace unreal::ws
