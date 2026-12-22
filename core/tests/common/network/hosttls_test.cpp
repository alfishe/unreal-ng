// Host-side TLS (hosttls.h) through the host bridge, loopback only: a TLS echo server of the test's own with a
// fresh self-signed certificate (EC P-256: fast) for "localhost", trusted through HostTls::TrustExtraPem. The guest
// side sees plaintext; a wrong name or an untrusted certificate fails the connect with TlsFailed.

#include <gtest/gtest.h>

#include "common/network/hostnetbridge.h"
#include "common/network/hosttls.h"

#if defined(UNREAL_TEST_TLS)

#include <algorithm>
#include <atomic>
#include <deque>
#include <string>
#include <thread>

#include <mbedtls/ssl.h>
#include <mbedtls/ssl_ticket.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>

#include "_helpers/testwaithelper.h"
#include "common/network/netsockets.h"

namespace
{
constexpr uint32_t kLoopback = NetIp(127, 0, 0, 1);

/// The process-wide client context loads the system roots once (the macOS keychain anchors: 0.2-0.6 s, more under
/// a parallel suite); made here, outside the bridge's timed waits. It also starts the crypto layer the test's own
/// key and server use
void WarmContext()
{
    HostTls warm("localhost");
}

struct Credentials
{
    mbedtls_pk_context key;
    mbedtls_x509_crt cert;
    std::string pem;
    Credentials()
    {
        mbedtls_pk_init(&key);
        mbedtls_x509_crt_init(&cert);
    }
    ~Credentials()
    {
        mbedtls_x509_crt_free(&cert);
        mbedtls_pk_free(&key);
    }
    Credentials(const Credentials&) = delete;
    Credentials& operator=(const Credentials&) = delete;
};

/// A self-signed certificate for `name` (SAN DNS:name), an EC P-256 key
void MakeCredentials(const std::string& name, Credentials& c)
{
    WarmContext();
    ASSERT_EQ(psa_crypto_init(), PSA_SUCCESS);
    // Every certificate of the process gets its own serial and its own subject (an OU with the serial): the client's
    // store is process-wide and keeps every certificate handed to TrustExtraPem, and it finds an issuer by subject - a
    // second "CN=localhost" made the connect verify against the first test's key (it failed when the test ran twice or
    // after another certificate was trusted)
    static std::atomic<uint32_t> serial{0};
    const uint32_t thisSerial = ++serial;

    // The key: made by PSA, copied into the PK context (which then signs with its own copy)
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attributes, PSA_KEY_TYPE_ECC_KEY_PAIR(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attributes, 256);
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_EXPORT);
    mbedtls_svc_key_id_t keyId = MBEDTLS_SVC_KEY_ID_INIT;
    ASSERT_EQ(psa_generate_key(&attributes, &keyId), PSA_SUCCESS);
    const int copied = mbedtls_pk_copy_from_psa(keyId, &c.key);
    psa_destroy_key(keyId);
    ASSERT_EQ(copied, 0);

    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    const unsigned char serialBytes[] = {0, static_cast<unsigned char>(thisSerial >> 16),
                                         static_cast<unsigned char>(thisSerial >> 8), static_cast<unsigned char>(thisSerial)};
    EXPECT_EQ(mbedtls_x509write_crt_set_serial_raw(&crt, const_cast<unsigned char*>(serialBytes), sizeof(serialBytes)), 0);
    // A fixed validity (2000 .. 2099), not the host's clock: the window is wide enough for any date the verifier uses
    EXPECT_EQ(mbedtls_x509write_crt_set_validity(&crt, "20000101000000", "20991231235959"), 0);
    const std::string subject = "CN=" + name + ",OU=" + std::to_string(thisSerial);
    EXPECT_EQ(mbedtls_x509write_crt_set_subject_name(&crt, subject.c_str()), 0);
    EXPECT_EQ(mbedtls_x509write_crt_set_issuer_name(&crt, subject.c_str()), 0);
    mbedtls_x509write_crt_set_subject_key(&crt, &c.key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &c.key);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    EXPECT_EQ(mbedtls_x509write_crt_set_basic_constraints(&crt, 1, -1), 0);
    mbedtls_x509_san_list san{};
    san.node.type = MBEDTLS_X509_SAN_DNS_NAME;
    san.node.san.unstructured_name.p = reinterpret_cast<unsigned char*>(const_cast<char*>(name.data()));
    san.node.san.unstructured_name.len = name.size();
    EXPECT_EQ(mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san), 0);
    unsigned char pem[4096];
    const int written = mbedtls_x509write_crt_pem(&crt, pem, sizeof(pem));
    mbedtls_x509write_crt_free(&crt);
    ASSERT_EQ(written, 0);
    c.pem = reinterpret_cast<const char*>(pem);
    ASSERT_EQ(mbedtls_x509_crt_parse(&c.cert, pem, c.pem.size() + 1), 0);
}

/// One-connection TLS echo server on an ephemeral loopback port (a memory transport over netsock, like the bridge).
/// Like real servers it issues TLS 1.3 session tickets: they reach the client with the first echo, which the client
/// must still read (Mbed TLS asks for "more" after a ticket while records are queued)
class TlsEchoServer
{
public:
    explicit TlsEchoServer(Credentials& c)
    {
        mbedtls_ssl_config_init(&_config);
        EXPECT_EQ(mbedtls_ssl_config_defaults(&_config, MBEDTLS_SSL_IS_SERVER, MBEDTLS_SSL_TRANSPORT_STREAM,
                                              MBEDTLS_SSL_PRESET_DEFAULT),
                  0);
        EXPECT_EQ(mbedtls_ssl_conf_own_cert(&_config, &c.cert, &c.key), 0);
        mbedtls_ssl_ticket_init(&_tickets);
        EXPECT_EQ(mbedtls_ssl_ticket_setup(&_tickets, PSA_ALG_GCM, PSA_KEY_TYPE_AES, 128, 3600), 0);
        mbedtls_ssl_conf_session_tickets_cb(&_config, mbedtls_ssl_ticket_write, mbedtls_ssl_ticket_parse, &_tickets);
        mbedtls_ssl_conf_new_session_tickets(&_config, 2);   // two, like the big sites
        _listener = netsock::OpenTcp();
        netsock::Bind(_listener, kLoopback, 0, true);
        netsock::Listen(_listener, 1);
        port = netsock::LocalPort(_listener);
        _thread = std::thread([this] { Run(); });
    }
    ~TlsEchoServer()
    {
        _stop = true;
        _thread.join();
        netsock::Close(_listener);
        mbedtls_ssl_config_free(&_config);
        mbedtls_ssl_ticket_free(&_tickets);
    }
    uint16_t port = 0;

private:
    struct Pipe
    {
        std::deque<uint8_t> in;
        std::vector<uint8_t> out;
        static int Send(void* self, const unsigned char* data, size_t length)
        {
            auto* pipe = static_cast<Pipe*>(self);
            pipe->out.insert(pipe->out.end(), data, data + length);
            return static_cast<int>(length);
        }
        static int Recv(void* self, unsigned char* data, size_t length)
        {
            auto* pipe = static_cast<Pipe*>(self);
            if (pipe->in.empty())
                return MBEDTLS_ERR_SSL_WANT_READ;
            const size_t n = std::min(length, pipe->in.size());
            std::copy(pipe->in.begin(), pipe->in.begin() + static_cast<std::ptrdiff_t>(n), data);
            pipe->in.erase(pipe->in.begin(), pipe->in.begin() + static_cast<std::ptrdiff_t>(n));
            return static_cast<int>(n);
        }
    };

    void Run()
    {
        netsock::Handle conn = netsock::kInvalid;
        mbedtls_ssl_context ssl;
        mbedtls_ssl_init(&ssl);
        Pipe pipe;
        uint8_t buf[4096];
        const auto flush = [&]() {
            size_t at = 0;
            while (at < pipe.out.size())
            {
                size_t sent = 0;
                if (netsock::Send(conn, pipe.out.data() + at, pipe.out.size() - at, sent) == netsock::Result::Ok)
                    at += sent;
                std::vector<netsock::PollItem> w(1);
                w[0].handle = conn;
                w[0].wantRead = false;
                w[0].wantWrite = true;
                netsock::Poll(w, 5);
            }
            pipe.out.clear();
        };
        while (!_stop)
        {
            std::vector<netsock::PollItem> items(1);
            items[0].handle = conn == netsock::kInvalid ? _listener : conn;
            if (netsock::Poll(items, 5) <= 0)
                continue;
            if (conn == netsock::kInvalid)
            {
                NetEndpoint peer;
                conn = netsock::Accept(_listener, peer);
                mbedtls_ssl_setup(&ssl, &_config);
                mbedtls_ssl_set_bio(&ssl, &pipe, &Pipe::Send, &Pipe::Recv, nullptr);
                continue;
            }
            size_t n = 0;
            const netsock::Result r = netsock::Recv(conn, buf, sizeof(buf), n);
            if (r != netsock::Result::Ok || !n)
            {
                if (r != netsock::Result::WouldBlock)
                    break;
                continue;
            }
            pipe.in.insert(pipe.in.end(), buf, buf + n);
            if (!mbedtls_ssl_is_handshake_over(&ssl))
                mbedtls_ssl_handshake(&ssl);
            int got;
            while (mbedtls_ssl_is_handshake_over(&ssl) && (got = mbedtls_ssl_read(&ssl, buf, sizeof(buf))) > 0)
                mbedtls_ssl_write(&ssl, buf, static_cast<size_t>(got));   // echo
            flush();
        }
        mbedtls_ssl_free(&ssl);
        if (conn != netsock::kInvalid)
            netsock::Close(conn);
    }

    mbedtls_ssl_config _config;
    mbedtls_ssl_ticket_context _tickets;
    netsock::Handle _listener = netsock::kInvalid;
    std::thread _thread;
    std::atomic<bool> _stop{false};
};

bool NextEvent(HostNetBridge& bridge, HostNetEvent& ev)
{
    return TestWait::For([&] { return bridge.PollEvent(ev); });
}
}  // namespace

TEST(HostTls_Test, PlaintextThroughATlsConnectionToALoopbackServer)
{
    WarmContext();
    ASSERT_TRUE(HostTls::Available());
    Credentials c;
    MakeCredentials("localhost", c);
    HostTls::TrustExtraPem(c.pem);
    TlsEchoServer server(c);
    HostNetBridge bridge;
    bridge.TcpConnectTls(1, NetEndpoint{kLoopback, server.port}, "localhost");
    HostNetEvent ev;
    ASSERT_TRUE(NextEvent(bridge, ev));
    ASSERT_EQ(ev.type, NetEventType::Connected) << NetStatusText(ev.status);
    const std::string hello = "GET / HTTP/1.0\r\n\r\n";
    bridge.TcpSend(1, reinterpret_cast<const uint8_t*>(hello.data()), static_cast<uint32_t>(hello.size()));
    std::string echoed;
    while (echoed.size() < hello.size() && NextEvent(bridge, ev))
    {
        ASSERT_EQ(ev.type, NetEventType::Data);
        echoed.append(ev.data.begin(), ev.data.end());
    }
    EXPECT_EQ(echoed, hello) << "the guest sees plaintext both ways";
    bridge.Close(1);
}

TEST(HostTls_Test, AWrongNameFailsTheConnect)
{
    WarmContext();
    Credentials c;
    MakeCredentials("localhost", c);
    HostTls::TrustExtraPem(c.pem);
    TlsEchoServer server(c);
    HostNetBridge bridge;
    bridge.TcpConnectTls(2, NetEndpoint{kLoopback, server.port}, "example.org");
    HostNetEvent ev;
    ASSERT_TRUE(NextEvent(bridge, ev));
    EXPECT_EQ(ev.type, NetEventType::ConnectFailed);
    EXPECT_EQ(ev.status, NetEventStatus::TlsFailed) << "the certificate is for localhost";
}

TEST(HostTls_Test, AnUntrustedCertificateFailsTheConnect)
{
    WarmContext();
    Credentials c;
    MakeCredentials("localhost", c);   // not trusted: its PEM is never handed over
    TlsEchoServer server(c);
    HostNetBridge bridge;
    bridge.TcpConnectTls(3, NetEndpoint{kLoopback, server.port}, "localhost");
    HostNetEvent ev;
    ASSERT_TRUE(NextEvent(bridge, ev));
    EXPECT_EQ(ev.type, NetEventType::ConnectFailed);
    EXPECT_EQ(ev.status, NetEventStatus::TlsFailed);
}

#else

#include "_helpers/testwaithelper.h"

TEST(HostTls_Test, WithoutTlsTheConnectFails)
{
    EXPECT_FALSE(HostTls::Available());
    HostNetBridge bridge;
    bridge.TcpConnectTls(1, NetEndpoint{NetIp(127, 0, 0, 1), 9}, "localhost");
    HostNetEvent ev;
    ASSERT_TRUE(TestWait::For([&] { return bridge.PollEvent(ev); }));
    EXPECT_EQ(ev.type, NetEventType::ConnectFailed);
    EXPECT_EQ(ev.status, NetEventStatus::TlsFailed);
}

#endif
