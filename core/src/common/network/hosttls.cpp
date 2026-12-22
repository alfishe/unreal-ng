#include "common/network/hosttls.h"

#if defined(UNREAL_HOST_TLS)

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>

// The platform's trust store
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <wincrypt.h>
#elif defined(__APPLE__)
#include <Security/Security.h>
#endif

#include <mbedtls/error.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <psa/crypto.h>
#if defined(MBEDTLS_THREADING_ALT)
#include "threading_alt.h"
#endif

namespace
{
/// The process-wide client side: the trusted roots and the configuration every session shares. Made once, on the
/// first session; Mbed TLS reads both from the sessions' threads, so they change only under g_ctxMutex and only by
/// TrustExtraPem, which the tests call before they connect
struct Context
{
    mbedtls_x509_crt roots;
    mbedtls_ssl_config config;
    bool ready = false;
};
std::mutex g_ctxMutex;
Context* g_ctx = nullptr;
std::vector<std::string> g_extraPem;

void AddPem(mbedtls_x509_crt* roots, const std::string& pem)
{
    // The PEM parser wants the terminating NUL counted in the length
    std::string text = pem;
    (void)mbedtls_x509_crt_parse(roots, reinterpret_cast<const unsigned char*>(text.c_str()), text.size() + 1);
}

void AddFileIfPresent(mbedtls_x509_crt* roots, const char* file)
{
    if (FILE* f = std::fopen(file, "rb"))
    {
        std::fclose(f);
        (void)mbedtls_x509_crt_parse_file(roots, file);   // >0: some entries did not parse, the rest are in
    }
}

/// The host's root certificates, wherever the platform keeps them, and SSL_CERT_FILE / SSL_CERT_DIR when set (the
/// variables OpenSSL-based tools honor, kept for an administrator who points them at a company bundle)
void AddPlatformRoots(mbedtls_x509_crt* roots)
{
    if (const char* file = std::getenv("SSL_CERT_FILE"); file && *file)
        AddFileIfPresent(roots, file);
    if (const char* dir = std::getenv("SSL_CERT_DIR"); dir && *dir)
        (void)mbedtls_x509_crt_parse_path(roots, dir);
#if defined(_WIN32)
    for (const wchar_t* name : { L"ROOT", L"CA" })
    {
        HCERTSTORE system = CertOpenSystemStoreW(0, name);
        if (!system)
            continue;
        PCCERT_CONTEXT cert = nullptr;
        while ((cert = CertEnumCertificatesInStore(system, cert)) != nullptr)
            (void)mbedtls_x509_crt_parse_der(roots, cert->pbCertEncoded, cert->cbCertEncoded);
        CertCloseStore(system, 0);
    }
#elif defined(__APPLE__)
    auto addAll = [roots](CFArrayRef certs) {
        for (CFIndex i = 0; i < CFArrayGetCount(certs); i++)
        {
            auto cert = static_cast<SecCertificateRef>(const_cast<void*>(CFArrayGetValueAtIndex(certs, i)));
            if (CFDataRef der = SecCertificateCopyData(cert))
            {
                (void)mbedtls_x509_crt_parse_der(roots, CFDataGetBytePtr(der), static_cast<size_t>(CFDataGetLength(der)));
                CFRelease(der);
            }
        }
        CFRelease(certs);
    };
    CFArrayRef certs = nullptr;
    if (SecTrustCopyAnchorCertificates(&certs) == errSecSuccess && certs)
        addAll(certs);
    // Roots an administrator or the user added (a company CA)
    for (SecTrustSettingsDomain domain : { kSecTrustSettingsDomainAdmin, kSecTrustSettingsDomainUser })
    {
        certs = nullptr;
        if (SecTrustSettingsCopyCertificates(domain, &certs) == errSecSuccess && certs)
            addAll(certs);
    }
#else
    // The distributions' bundles (an AppImage runs on all of them)
    for (const char* file : { "/etc/ssl/certs/ca-certificates.crt", "/etc/pki/tls/certs/ca-bundle.crt",
                              "/etc/ssl/ca-bundle.pem", "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
                              "/etc/ssl/cert.pem" })
        AddFileIfPresent(roots, file);
#endif
}

#if defined(_WIN32)
/// Windows keeps only part of its trusted roots on disk and fetches the others from Windows Update when its own chain
/// engine asks for them (the Automatic Root Certificates Update): a site whose root no program has used on this
/// machine yet is unknown to the ROOT store read above, whether the server sends that root or not. Mbed TLS calls
/// this for each certificate of the chain it built, from the top down to the server's own (depth 0, last). An
/// untrusted top is set aside, and at depth 0 the chain the server sent goes to CryptoAPI with the TLS server policy
/// and the name; Windows fetches the root if it trusts one and decides. Every other flag (expired, wrong name, bad
/// signature) stays Mbed TLS's
struct WindowsTrust
{
    std::wstring serverName;
    bool asked = false;   ///< an untrusted top was set aside for Windows to judge

    /// CryptoAPI's verdict on the server's chain (`leaf` and the certificates the server sent after it)
    bool WindowsTrusts(const mbedtls_x509_crt* leaf) const
    {
        HCERTSTORE sent = CertOpenStore(CERT_STORE_PROV_MEMORY, 0, 0, 0, nullptr);
        if (!sent)
            return false;
        PCCERT_CONTEXT leafCert = nullptr;
        bool trusted = false;
        if (CertAddEncodedCertificateToStore(sent, X509_ASN_ENCODING, leaf->raw.p, static_cast<DWORD>(leaf->raw.len),
                                             CERT_STORE_ADD_ALWAYS, &leafCert))
        {
            for (const mbedtls_x509_crt* c = leaf->next; c; c = c->next)
                (void)CertAddEncodedCertificateToStore(sent, X509_ASN_ENCODING, c->raw.p,
                                                       static_cast<DWORD>(c->raw.len), CERT_STORE_ADD_ALWAYS, nullptr);
            char serverAuth[] = szOID_PKIX_KP_SERVER_AUTH;
            LPSTR usages[] = { serverAuth };
            CERT_CHAIN_PARA para{};
            para.cbSize = sizeof(para);
            para.RequestedUsage.dwType = USAGE_MATCH_TYPE_AND;
            para.RequestedUsage.Usage.cUsageIdentifier = 1;
            para.RequestedUsage.Usage.rgpszUsageIdentifier = usages;
            PCCERT_CHAIN_CONTEXT chain = nullptr;
            if (CertGetCertificateChain(nullptr, leafCert, nullptr, sent, &para, 0, nullptr, &chain))
            {
                HTTPSPolicyCallbackData https{};
                https.cbStruct = sizeof(https);
                https.dwAuthType = AUTHTYPE_SERVER;
                https.pwszServerName = const_cast<wchar_t*>(serverName.c_str());
                CERT_CHAIN_POLICY_PARA policy{};
                policy.cbSize = sizeof(policy);
                policy.pvExtraPolicyPara = &https;
                CERT_CHAIN_POLICY_STATUS status{};
                status.cbSize = sizeof(status);
                trusted = CertVerifyCertificateChainPolicy(CERT_CHAIN_POLICY_SSL, chain, &policy, &status) &&
                          status.dwError == 0;
                CertFreeCertificateChain(chain);
            }
            CertFreeCertificateContext(leafCert);
        }
        CertCloseStore(sent, 0);
        return trusted;
    }

    static int Verify(void* self, mbedtls_x509_crt* crt, int depth, uint32_t* flags)
    {
        auto* trust = static_cast<WindowsTrust*>(self);
        if (*flags & MBEDTLS_X509_BADCERT_NOT_TRUSTED)
        {
            *flags &= ~uint32_t(MBEDTLS_X509_BADCERT_NOT_TRUSTED);
            trust->asked = true;
        }
        if (depth == 0 && trust->asked)
        {
            trust->asked = false;
            if (!trust->WindowsTrusts(crt))
                *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
        }
        return 0;
    }
};
#endif

/// Mbed TLS's reason for an error code
std::string ErrorText(int code)
{
    char text[160];
    mbedtls_strerror(code, text, sizeof(text));
    return text;
}

/// The shared client configuration, made on first use (nullptr: the crypto layer did not start)
Context* GetContext()
{
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    if (g_ctx)
        return g_ctx->ready ? g_ctx : nullptr;
    g_ctx = new Context();   // process lifetime: sessions on any thread may still use it at exit
#if defined(MBEDTLS_THREADING_ALT)
    unreal_mbedtls_threading_setup();
#endif
    if (psa_crypto_init() != PSA_SUCCESS)
        return nullptr;
    mbedtls_x509_crt_init(&g_ctx->roots);
    mbedtls_ssl_config_init(&g_ctx->config);
    if (mbedtls_ssl_config_defaults(&g_ctx->config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                    MBEDTLS_SSL_PRESET_DEFAULT) != 0)
        return nullptr;
    mbedtls_ssl_conf_min_tls_version(&g_ctx->config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_authmode(&g_ctx->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    AddPlatformRoots(&g_ctx->roots);
    for (const std::string& pem : g_extraPem)
        AddPem(&g_ctx->roots, pem);
    mbedtls_ssl_conf_ca_chain(&g_ctx->config, &g_ctx->roots, nullptr);
    g_ctx->ready = true;
    return g_ctx;
}
}  // namespace

struct HostTls::Impl
{
    mbedtls_ssl_context ssl;
    bool setUp = false;
#if defined(_WIN32)
    WindowsTrust trust;
#endif
    std::deque<uint8_t> in;     ///< ciphertext from the server (the session reads it)
    std::vector<uint8_t> out;   ///< ciphertext for the server (the session writes it)

    Impl() { mbedtls_ssl_init(&ssl); }
    ~Impl() { mbedtls_ssl_free(&ssl); }

    static bool WantsMore(int r) { return r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE; }

    /// The session's transport: memory both ways, "want more" when the input is empty
    static int Send(void* self, const unsigned char* data, size_t length)
    {
        auto* impl = static_cast<Impl*>(self);
        impl->out.insert(impl->out.end(), data, data + length);
        return static_cast<int>(length);
    }
    static int Recv(void* self, unsigned char* data, size_t length)
    {
        auto* impl = static_cast<Impl*>(self);
        if (impl->in.empty())
            return MBEDTLS_ERR_SSL_WANT_READ;
        const size_t n = std::min(length, impl->in.size());
        std::copy(impl->in.begin(), impl->in.begin() + static_cast<std::ptrdiff_t>(n), data);
        impl->in.erase(impl->in.begin(), impl->in.begin() + static_cast<std::ptrdiff_t>(n));
        return static_cast<int>(n);
    }
};

bool HostTls::Available()
{
    return true;
}

void HostTls::TrustExtraPem(const std::string& pem)
{
    std::lock_guard<std::mutex> lock(g_ctxMutex);
    g_extraPem.push_back(pem);
    if (g_ctx && g_ctx->ready)
        AddPem(&g_ctx->roots, pem);   // already made: into its chain too
}

HostTls::HostTls(const std::string& serverName) : _impl(std::make_unique<Impl>())
{
    Context* ctx = GetContext();
    if (!ctx)
    {
        _error = "no TLS context";
        return;
    }
    if (mbedtls_ssl_setup(&_impl->ssl, &ctx->config) != 0)
    {
        _error = "no TLS session";
        return;
    }
    _impl->setUp = true;
    // SNI and the name the certificate must carry (an address is checked as an IP SAN)
    if (const int r = mbedtls_ssl_set_hostname(&_impl->ssl, serverName.c_str()); r != 0)
    {
        _error = ErrorText(r);
        return;
    }
    mbedtls_ssl_set_bio(&_impl->ssl, _impl.get(), &Impl::Send, &Impl::Recv, nullptr);
#if defined(_WIN32)
    _impl->trust.serverName.assign(serverName.begin(), serverName.end());   // a DNS name or an address: ASCII
    mbedtls_ssl_set_verify(&_impl->ssl, &WindowsTrust::Verify, &_impl->trust);
#endif
    _state = State::Handshaking;
}

HostTls::~HostTls() = default;

void HostTls::Feed(const uint8_t* data, size_t length)
{
    if (_impl->setUp && length)
        _impl->in.insert(_impl->in.end(), data, data + length);
}

HostTls::State HostTls::Step()
{
    if (_state != State::Handshaking || !_impl->setUp)
        return _state;
    // The handshake runs its steps until one needs bytes that are not queued yet
    const int r = mbedtls_ssl_handshake(&_impl->ssl);
    if (r == 0)
    {
        _state = State::Ready;
        if (!_pendingPlain.empty())
        {
            std::vector<uint8_t> queued;
            queued.swap(_pendingPlain);
            WritePlain(queued.data(), queued.size());
        }
        return _state;
    }
    if (Impl::WantsMore(r))
        return _state;
    _error = ErrorText(r);
    if (const uint32_t flags = mbedtls_ssl_get_verify_result(&_impl->ssl); flags != 0 && flags != uint32_t(-1))
    {
        char info[256];
        if (mbedtls_x509_crt_verify_info(info, sizeof(info), "", flags) > 0)
        {
            std::string text = info;
            while (!text.empty() && (text.back() == '\n' || text.back() == ' '))
                text.pop_back();
            _error = "certificate: " + text;
        }
    }
    _state = State::Failed;
    return _state;
}

void HostTls::ReadPlain(std::vector<uint8_t>& out)
{
    if (_state != State::Ready)
        return;
    uint8_t buffer[16 * 1024];
    int idle = 0;   // calls in a row that took nothing from the queue and returned nothing
    for (;;)
    {
        const size_t before = _impl->in.size();
        const int n = mbedtls_ssl_read(&_impl->ssl, buffer, sizeof(buffer));
        idle = _impl->in.size() < before ? 0 : idle + 1;
        if (n > 0)
        {
            out.insert(out.end(), buffer, buffer + n);
            idle = 0;
            continue;
        }
        // A TLS 1.3 server's session ticket arrives after the handshake: nothing to read yet, the stream goes on
        if (n == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET)
        {
            idle = 0;
            continue;
        }
        // "Want more" is also Mbed TLS's step inside a post-handshake message: a session ticket is read and held, the
        // next call parses it, and more tickets of the same record and the records after them wait. A socket would
        // turn readable again and get that call; a memory transport does not. So call on while the session takes
        // bytes or holds some (check_pending); a partial record, all of it taken, ends it. The idle cap only guards
        // against a session that holds bytes and never moves
        if (Impl::WantsMore(n) && idle < 4 && (idle == 0 || mbedtls_ssl_check_pending(&_impl->ssl)))
            continue;
        if (n == 0 || n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY)
            _peerClosed = true;
        else if (!Impl::WantsMore(n))
        {
            _error = ErrorText(n);
            _peerClosed = true;   // a broken stream ends like a close
        }
        return;
    }
}

void HostTls::WritePlain(const uint8_t* data, size_t length)
{
    if (!length)
        return;
    if (_state == State::Handshaking)
    {
        _pendingPlain.insert(_pendingPlain.end(), data, data + length);
        return;
    }
    if (_state != State::Ready)
        return;
    size_t done = 0;
    while (done < length)
    {
        // A record carries at most 16 KB: a longer write returns what went into the first one
        const int n = mbedtls_ssl_write(&_impl->ssl, data + done, length - done);
        if (n <= 0)
            return;   // the memory transport takes everything; a failure ends the stream
        done += static_cast<size_t>(n);
    }
}

void HostTls::Shutdown()
{
    if (_state == State::Ready)
        (void)mbedtls_ssl_close_notify(&_impl->ssl);
}

void HostTls::TakeCipher(std::vector<uint8_t>& out)
{
    if (_impl->out.empty())
        return;
    out.insert(out.end(), _impl->out.begin(), _impl->out.end());
    _impl->out.clear();
}

#else  // no TLS in this build

struct HostTls::Impl
{
};

bool HostTls::Available()
{
    return false;
}

void HostTls::TrustExtraPem(const std::string&)
{
}

HostTls::HostTls(const std::string&) : _impl(std::make_unique<Impl>())
{
    _error = "this build has no TLS (UNREAL_HOST_TLS off)";
}

HostTls::~HostTls() = default;

void HostTls::Feed(const uint8_t*, size_t)
{
}

HostTls::State HostTls::Step()
{
    return _state;
}

void HostTls::ReadPlain(std::vector<uint8_t>&)
{
}

void HostTls::WritePlain(const uint8_t*, size_t)
{
}

void HostTls::Shutdown()
{
}

void HostTls::TakeCipher(std::vector<uint8_t>&)
{
}

#endif
