// WebSocket framing (RFC 6455) without any I/O: the handshake key, frames in and out, ws:// URLs. Shared by the
// clients of unreal-ng's /api/v1/ws (docs/emulator/design/control-interfaces/websocket-interface.md): the Stream Deck
// daemon's poll-loop client (companions/streamdeck, sdb::ws::Client) and TTD Studio's Qt client.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace unreal::ws
{

enum class Opcode : std::uint8_t
{
    Continuation = 0x0,
    Text = 0x1,
    Binary = 0x2,
    Close = 0x8,
    Ping = 0x9,
    Pong = 0xA,
};

// Close codes the client sends or reports (RFC 6455 §7.4.1).
inline constexpr int kCloseNormal = 1000;
inline constexpr int kCloseGoingAway = 1001;
inline constexpr int kCloseProtocolError = 1002;
inline constexpr int kCloseNoStatus = 1005;
inline constexpr int kCloseAbnormal = 1006;  // no close frame: connect failed, refused handshake, drop, timeout
inline constexpr int kCloseTooBig = 1009;

// Sec-WebSocket-Accept for a Sec-WebSocket-Key: base64(SHA-1(key + GUID)).
std::string AcceptKey(std::string_view key);
std::string Base64(std::string_view bytes);

// One frame. mask != nullptr masks the payload with those 4 bytes (a client must; a server must not).
std::string EncodeFrame(Opcode op, std::string_view payload, bool fin = true, const std::uint8_t* mask = nullptr);

struct Frame
{
    Opcode op = Opcode::Text;
    bool fin = true;
    bool masked = false;
    std::string payload;  // unmasked
};

enum class DecodeResult
{
    NeedMore,
    Frame,
    Error,
};

// Takes one frame off the front of buffer. Error: reserved bits, an unknown opcode, a fragmented or long control
// frame, or a payload over maxPayload (*closeCode says which close to send).
DecodeResult DecodeFrame(std::string& buffer, Frame& out, std::size_t maxPayload, int* closeCode);

struct ParsedUrl
{
    std::string host;
    int port = 80;
    std::string path = "/";
};
// false (and *error) for anything but ws://host[:port][/path]; IPv6 as [::1].
bool ParseUrl(std::string_view url, ParsedUrl* out, std::string* error);

// Handshake helpers: a header's value in an HTTP head (case-insensitive name), a comma list holding a token.
bool EqualsNoCase(std::string_view a, std::string_view b);
bool ContainsTokenNoCase(std::string_view list, std::string_view token);
std::string HeaderValue(std::string_view head, std::string_view name);

}  // namespace unreal::ws
