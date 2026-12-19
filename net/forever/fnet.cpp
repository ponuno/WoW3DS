// fnet.cpp — see fnet.hpp
#include "fnet.hpp"

#include <atomic>
#include <cstdio>
#ifndef __3DS__
#include <chrono>
#endif

#ifdef __3DS__
#include "crypto.hpp"
#include "socket.hpp"
#endif

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#ifndef __3DS__
#include "mbedtls/net_sockets.h"
#endif
#include "mbedtls/sha256.h"
#include "mbedtls/sha512.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

namespace wf {

namespace {
std::atomic<bool> g_cancelled(false);
std::string mbedErr(int rc) {
    char b[160];
    mbedtls_strerror(rc, b, sizeof b);
    char out[200];
    snprintf(out, sizeof out, "%s (-0x%04x)", b, (unsigned)-rc);
    return out;
}
#ifdef __3DS__
int hardwareEntropy(void*, unsigned char* out, size_t len, size_t* olen) {
    if (!w3n::randomBytes(out, len)) { *olen = 0; return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED; }
    *olen = len;
    return 0;
}
#endif
struct Rng {
    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context drbg;
    bool ok = false;
    Rng() {
        mbedtls_entropy_init(&ent);
        mbedtls_ctr_drbg_init(&drbg);
#ifdef __3DS__
        mbedtls_entropy_add_source(&ent, hardwareEntropy, nullptr, 16, MBEDTLS_ENTROPY_SOURCE_STRONG);
#endif
        const char* pers = "w3dfprobe";
        ok = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char*)pers, strlen(pers)) == 0;
    }
    ~Rng() { mbedtls_ctr_drbg_free(&drbg); mbedtls_entropy_free(&ent); }
};
Rng& rng() { static Rng r; return r; }
uint64_t nowMs() {
#ifdef __3DS__
    return w3n::nowMs();
#else
    return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
#endif
}
}  // namespace

void resetNetworkCancel() { g_cancelled.store(false, std::memory_order_release); }
void cancelNetwork() { g_cancelled.store(true, std::memory_order_release); }
bool networkCancelled() { return g_cancelled.load(std::memory_order_acquire); }

struct Conn::Impl {
#ifdef __3DS__
    w3n::TcpSocket sock;
    static int bioSend(void* ctx, const unsigned char* buf, size_t len) {
        Impl* self = static_cast<Impl*>(ctx);
        const int total = (int)len;
        static bool firstRecord = true;
        if (firstRecord) {
            firstRecord = false;
            if (FILE* f = fopen("sdmc:/3ds/w3dproto/forever_clienthello.bin", "wb")) {
                fwrite(buf, 1, len, f);
                fclose(f);
            }
        }
        const uint8_t* p = buf;
        const uint64_t until = w3n::nowMs() + 5000;
        while (len > 0) {
            const int n = self->sock.sendSome(p, len);
            if (FILE* f = fopen("sdmc:/3ds/w3dproto/forever_bio.txt", "a")) {
                fprintf(f, "send want=%zu got=%d reason=%s\n", len, n, self->sock.closeReason().c_str());
                fclose(f);
            }
            if (n > 0) { p += n; len -= (size_t)n; continue; }
            if (n == 0 && w3n::nowMs() < until) { w3n::sleepMs(1); continue; }
            self->sock.close();
            return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
        }
        return total;
    }
    static int bioRecv(void* ctx, unsigned char* buf, size_t len) {
        Impl* self = static_cast<Impl*>(ctx);
        const uint64_t until = w3n::nowMs() + 15000;
        for (;;) {
            const int n = self->sock.recvSome(buf, len);
            if (n != 0) {
                if (FILE* f = fopen("sdmc:/3ds/w3dproto/forever_bio.txt", "a")) {
                    fprintf(f, "recv want=%zu got=%d reason=%s\n", len, n, self->sock.closeReason().c_str());
                    fclose(f);
                }
            }
            if (n > 0) return n;
            if (n < 0 || networkCancelled()) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
            if (w3n::nowMs() >= until) return MBEDTLS_ERR_SSL_TIMEOUT;
            w3n::sleepMs(1);
        }
    }
#else
    mbedtls_net_context net;
#endif
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt ca;
    bool tls = false, open = false, verified = false;
    Impl() {
#ifndef __3DS__
        mbedtls_net_init(&net);
#endif
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_x509_crt_init(&ca);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_x509_crt_free(&ca);
#ifndef __3DS__
        mbedtls_net_free(&net);
#endif
    }
    // >0 bytes, 0 timeout, <0 error / closed
    int read(uint8_t* p, size_t n, int timeoutMs) {
        if (tls) {
            mbedtls_ssl_conf_read_timeout(&conf, (uint32_t)(timeoutMs > 0 ? timeoutMs : 1));
            int rc = mbedtls_ssl_read(&ssl, p, n);
            if (rc == MBEDTLS_ERR_SSL_TIMEOUT || rc == MBEDTLS_ERR_SSL_WANT_READ) return 0;
            if (rc == 0 || rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return -1;
            return rc;
        }
#ifdef __3DS__
        const int rc = sock.recvSome(p, n);
        return rc == 0 ? 0 : (rc < 0 ? -1 : rc);
#else
        int rc = mbedtls_net_recv_timeout(&net, p, n, (uint32_t)(timeoutMs > 0 ? timeoutMs : 1));
        if (rc == MBEDTLS_ERR_SSL_TIMEOUT || rc == MBEDTLS_ERR_SSL_WANT_READ) return 0;
        if (rc == 0) return -1;
        return rc;
#endif
    }
};

Conn::Conn() : d_(new Impl) {}
Conn::~Conn() { close(); }

bool Conn::open(const std::string& host, int port, bool tls, std::string& err, const std::string& caFile, int timeoutMs) {
    if (networkCancelled()) { err = "cancelled"; return false; }
    close();
    d_.reset(new Impl);
    const std::string portStr = std::to_string(port);
#ifdef __3DS__
    if (!d_->sock.connect(host, (uint16_t)port, err, timeoutMs)) return false;
    int rc = 0;
#else
    (void)timeoutMs;   // (mbedtls_net_connect blocks for the system's connect timeout)
    int rc = mbedtls_net_connect(&d_->net, host.c_str(), portStr.c_str(), MBEDTLS_NET_PROTO_TCP);
    if (rc != 0) { err = "connect " + host + ":" + portStr + ": " + mbedErr(rc); return false; }
#endif
    if (networkCancelled()) { close(); err = "cancelled"; return false; }
    d_->open = true;
    d_->tls = tls;
    if (!tls) return true;
    if (!rng().ok) { err = "no random source"; return false; }
    if ((rc = mbedtls_ssl_config_defaults(&d_->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) != 0) {
        err = "TLS config: " + mbedErr(rc);
        return false;
    }
#if defined(__3DS__) || defined(W3D_FORCE_TEST_SUITES)
    static const int suites[] = {
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_256_GCM_SHA384,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_AES_128_GCM_SHA256,
        MBEDTLS_TLS_ECDHE_ECDSA_WITH_CHACHA20_POLY1305_SHA256,
        0,
    };
    mbedtls_ssl_conf_ciphersuites(&d_->conf, suites);
    mbedtls_ssl_conf_min_version(&d_->conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
    mbedtls_ssl_conf_max_version(&d_->conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
#endif
    if (!caFile.empty()) {
        if ((rc = mbedtls_x509_crt_parse_file(&d_->ca, caFile.c_str())) != 0) { err = "CA file " + caFile + ": " + mbedErr(rc); return false; }
        mbedtls_ssl_conf_ca_chain(&d_->conf, &d_->ca, nullptr);
        mbedtls_ssl_conf_authmode(&d_->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
        d_->verified = true;
    } else {
        mbedtls_ssl_conf_authmode(&d_->conf, MBEDTLS_SSL_VERIFY_NONE);
    }
    mbedtls_ssl_conf_rng(&d_->conf, mbedtls_ctr_drbg_random, &rng().drbg);
    if ((rc = mbedtls_ssl_setup(&d_->ssl, &d_->conf)) != 0) { err = "TLS setup: " + mbedErr(rc); return false; }
    mbedtls_ssl_set_hostname(&d_->ssl, host.c_str());
#ifdef __3DS__
    mbedtls_ssl_set_bio(&d_->ssl, d_.get(), Conn::Impl::bioSend, Conn::Impl::bioRecv, nullptr);
#else
    mbedtls_ssl_set_bio(&d_->ssl, &d_->net, mbedtls_net_send, mbedtls_net_recv, mbedtls_net_recv_timeout);
#endif
    mbedtls_ssl_conf_read_timeout(&d_->conf, 15000);
    while ((rc = mbedtls_ssl_handshake(&d_->ssl)) != 0) {
        if (networkCancelled()) { close(); err = "cancelled"; return false; }
        if (rc == MBEDTLS_ERR_SSL_WANT_READ || rc == MBEDTLS_ERR_SSL_WANT_WRITE) {
#ifdef __3DS__
            w3n::sleepMs(1);
#endif
            continue;
        }
        err = "TLS handshake with " + host + ":" + portStr + ": " + mbedErr(rc);
        if (rc == MBEDTLS_ERR_SSL_FATAL_ALERT_MESSAGE) {
            char alert[80];
            snprintf(alert, sizeof alert, " (server TLS alert %u)", (unsigned)d_->ssl.in_msg[1]);
            err += alert;
        }
        if (d_->verified) err += " (the certificate is checked against " + caFile + "; without --ca it is not checked)";
        return false;
    }
    return true;
}

void Conn::close() {
    if (d_ && d_->open) {
        if (d_->tls) mbedtls_ssl_close_notify(&d_->ssl);
#ifdef __3DS__
        d_->sock.close();
#else
        mbedtls_net_free(&d_->net);
#endif
        d_->open = false;
    }
}

bool Conn::isOpen() const { return d_ && d_->open; }

std::string Conn::tlsInfo() const {
    if (!d_ || !d_->tls) return "plain TCP";
    std::string s = mbedtls_ssl_get_version(&d_->ssl);
    s += " ";
    s += mbedtls_ssl_get_ciphersuite(&d_->ssl);
    s += d_->verified ? ", certificate checked" : ", certificate NOT checked (no --ca)";
    return s;
}

bool Conn::writeAll(const void* p, size_t n, std::string& err) {
    const uint8_t* c = (const uint8_t*)p;
    while (n > 0) {
        if (networkCancelled()) { err = "cancelled"; return false; }
        int rc;
        if (d_->tls) rc = mbedtls_ssl_write(&d_->ssl, c, n);
        else {
#ifdef __3DS__
            if (!d_->sock.sendAll(c, n)) { err = "send: " + d_->sock.closeReason(); return false; }
            return true;
#else
            rc = mbedtls_net_send(&d_->net, c, n);
#endif
        }
        if (rc == MBEDTLS_ERR_SSL_WANT_WRITE || rc == MBEDTLS_ERR_SSL_WANT_READ) {
#ifdef __3DS__
            w3n::sleepMs(1);
#endif
            continue;
        }
        if (rc <= 0) { err = "send: " + mbedErr(rc); return false; }
        c += rc;
        n -= (size_t)rc;
    }
    return true;
}

bool Conn::readExact(void* p, size_t n, int timeoutMs, std::string& err) {
    uint8_t* c = (uint8_t*)p;
    const uint64_t until = nowMs() + (uint64_t)timeoutMs;
    while (n > 0) {
        if (networkCancelled()) { err = "cancelled"; return false; }
        const uint64_t now = nowMs();
        if (now >= until) { err = "timeout"; return false; }
        int rc = d_->read(c, n, (int)(until - now));
        if (rc == 0) {
#ifdef __3DS__
            w3n::sleepMs(1);
#endif
            continue;
        }
        if (rc < 0) { err = rc == -1 ? "closed by the server" : "receive: " + mbedErr(rc); return false; }
        c += rc;
        n -= (size_t)rc;
    }
    return true;
}

bool Conn::readToClose(Bytes& out, int timeoutMs, size_t maxBytes, std::string& err) {
    const uint64_t until = nowMs() + (uint64_t)timeoutMs;
    uint8_t buf[4096];
    while (out.size() < maxBytes) {
        if (networkCancelled()) { err = "cancelled"; return false; }
        const uint64_t now = nowMs();
        if (now >= until) { err = "timeout"; return !out.empty(); }
        int rc = d_->read(buf, sizeof buf, (int)(until - now));
        if (rc == 0) {
#ifdef __3DS__
            w3n::sleepMs(1);
#endif
            continue;
        }
        if (rc < 0) return true;   // closed: done
        out.insert(out.end(), buf, buf + rc);
    }
    return true;
}

bool Conn::readLine(std::string& line, int timeoutMs, size_t maxLen, std::string& err) {
    line.clear();
    while (line.size() < maxLen) {
        char c;
        if (!readExact(&c, 1, timeoutMs, err)) return false;
        line += c;
        if (c == '\n') return true;
    }
    err = "line too long";
    return false;
}

bool httpPost(const std::string& host, int port, bool tls, const std::string& path, const std::string& body,
              int& status, std::string& response, std::string& err, const std::string& caFile) {
    Conn c;
    if (!c.open(host, port, tls, err, caFile)) return false;
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host + ":" + std::to_string(port) +
                      "\r\nUser-Agent: Battle.net/1.0\r\nAccept: application/json\r\nContent-Type: application/json;charset=utf-8\r\nContent-Length: " +
                      std::to_string(body.size()) + "\r\nConnection: close\r\n\r\n" + body;
    if (!c.writeAll(req.data(), req.size(), err)) return false;
    Bytes raw;
    if (!c.readToClose(raw, 15000, 1 << 20, err)) return false;
    std::string s((const char*)raw.data(), raw.size());
    const size_t sp = s.find(' ');
    status = sp != std::string::npos ? atoi(s.c_str() + sp + 1) : 0;
    const size_t hdrEnd = s.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) { err = "no HTTP header in the answer"; return false; }
    std::string headers = s.substr(0, hdrEnd);
    std::string data = s.substr(hdrEnd + 4);
    for (char& ch : headers) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
    if (headers.find("transfer-encoding: chunked") != std::string::npos) {   // chunks -> one body
        std::string out;
        size_t i = 0;
        while (i < data.size()) {
            const size_t eol = data.find("\r\n", i);
            if (eol == std::string::npos) break;
            const size_t n = strtoul(data.substr(i, eol - i).c_str(), nullptr, 16);
            if (n == 0) break;
            out += data.substr(eol + 2, n);
            i = eol + 2 + n + 2;
        }
        data = out;
    }
    response = data;
    return true;
}

namespace crypto {
void sha256(const void* p, size_t n, uint8_t out[32]) { mbedtls_sha256_ret((const unsigned char*)p, n, out, 0); }
void sha512(const void* p, size_t n, uint8_t out[64]) { mbedtls_sha512_ret((const unsigned char*)p, n, out, 0); }
void hmacSha512(const uint8_t* key, size_t keyLen, const Bytes& data, uint8_t out[64]) {
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA512), key, keyLen, data.data(), data.size(), out);
}
void random(uint8_t* p, size_t n) { mbedtls_ctr_drbg_random(&rng().drbg, p, n); }
bool gcmEncrypt(const uint8_t key[32], const uint8_t iv[12], uint8_t* data, size_t n, uint8_t tag[12]) {
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
              mbedtls_gcm_crypt_and_tag(&g, MBEDTLS_GCM_ENCRYPT, n, iv, 12, nullptr, 0, data, data, 12, tag) == 0;
    mbedtls_gcm_free(&g);
    return ok;
}
bool gcmDecrypt(const uint8_t key[32], const uint8_t iv[12], uint8_t* data, size_t n, const uint8_t tag[12]) {
    mbedtls_gcm_context g;
    mbedtls_gcm_init(&g);
    bool ok = mbedtls_gcm_setkey(&g, MBEDTLS_CIPHER_ID_AES, key, 256) == 0 &&
              mbedtls_gcm_auth_decrypt(&g, n, iv, 12, nullptr, 0, tag, 12, data, data) == 0;
    mbedtls_gcm_free(&g);
    return ok;
}
}  // namespace crypto

}  // namespace wf
