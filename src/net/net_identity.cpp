#include "net/net_identity.hpp"
#include "net/net_socket.hpp"

#include <cctype>
#include <cstdio>
#include <cstring>
#include <mutex>

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/ecp.h"
#include "mbedtls/entropy.h"
#include "mbedtls/md.h"
#include "mbedtls/pk.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "psa/crypto.h"

namespace xcm::net {

namespace {

struct GlobalCryptoState {
    std::mutex               mtx;
    bool                     initialized = false;
    mbedtls_entropy_context  entropy{};
    mbedtls_ctr_drbg_context ctr_drbg{};

    ~GlobalCryptoState() {
        if (initialized) {
            mbedtls_ctr_drbg_free(&ctr_drbg);
            mbedtls_entropy_free(&entropy);
        }
    }
};

GlobalCryptoState& crypto_state() {
    static GlobalCryptoState s_state;
    return s_state;
}

std::string sanitize_x509_cn(const std::string& raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c) || c == '-' || c == '_') {
            out.push_back(static_cast<char>(c));
        }
    }
    if (out.empty()) out = "xcMusicNode";
    if (out.size() > 48) out.resize(48);
    return out;
}

std::string lowercase_ascii(const std::string& s) {
    std::string out = s;
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

} // namespace

bool ensure_crypto_initialized() {
    auto& st = crypto_state();
    std::lock_guard<std::mutex> lock(st.mtx);
    if (st.initialized) return true;

    if (psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }

    mbedtls_entropy_init(&st.entropy);
    mbedtls_ctr_drbg_init(&st.ctr_drbg);

    static constexpr const char* kPers = "xcMusic_LAN_Mesh_v1";
    int rc = mbedtls_ctr_drbg_seed(&st.ctr_drbg, mbedtls_entropy_func, &st.entropy,
                                   reinterpret_cast<const unsigned char*>(kPers),
                                   std::strlen(kPers));
    if (rc != 0) {
        mbedtls_ctr_drbg_free(&st.ctr_drbg);
        mbedtls_entropy_free(&st.entropy);
        return false;
    }

    st.initialized = true;
    return true;
}

int global_csprng_fill(void* user_ctx, unsigned char* output, size_t len) {
    (void)user_ctx;
    if (len == 0) return 0;
    if (!output) return MBEDTLS_ERR_CTR_DRBG_INPUT_TOO_BIG;
    if (!ensure_crypto_initialized()) return MBEDTLS_ERR_CTR_DRBG_ENTROPY_SOURCE_FAILED;

    auto& st = crypto_state();
    std::lock_guard<std::mutex> lock(st.mtx);
    size_t remaining = len;
    unsigned char* cur = output;
    while (remaining > 0) {
        size_t chunk = (remaining > MBEDTLS_CTR_DRBG_MAX_REQUEST)
                           ? MBEDTLS_CTR_DRBG_MAX_REQUEST
                           : remaining;
        int rc = mbedtls_ctr_drbg_random(&st.ctr_drbg, cur, chunk);
        if (rc != 0) return rc;
        cur       += chunk;
        remaining -= chunk;
    }
    return 0;
}

bool generate_random_bytes(void* output, size_t len) {
    return global_csprng_fill(nullptr, static_cast<unsigned char*>(output), len) == 0;
}

std::string bytes_to_lower_hex(const unsigned char* data, size_t len) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.resize(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out[i * 2]     = kHex[(data[i] >> 4) & 0x0Fu];
        out[i * 2 + 1] = kHex[data[i] & 0x0Fu];
    }
    return out;
}

std::string generate_random_hex(size_t num_bytes) {
    if (num_bytes == 0) return {};
    std::string tmp(num_bytes, '\0');
    if (!generate_random_bytes(tmp.data(), num_bytes)) {
        return {};
    }
    return bytes_to_lower_hex(reinterpret_cast<const unsigned char*>(tmp.data()), num_bytes);
}

std::string generate_uuid_v4() {
    unsigned char b[16] = {0};
    generate_random_bytes(b, sizeof(b));
    b[6] = static_cast<unsigned char>((b[6] & 0x0Fu) | 0x40u); // version 4
    b[8] = static_cast<unsigned char>((b[8] & 0x3Fu) | 0x80u); // RFC 4122 variant

    char buf[40];
    std::snprintf(buf, sizeof(buf),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  b[0], b[1], b[2], b[3],
                  b[4], b[5],
                  b[6], b[7],
                  b[8], b[9],
                  b[10], b[11], b[12], b[13], b[14], b[15]);
    return std::string(buf);
}

std::string generate_six_digit_pin() {
    // Unbiased uniform draw in [0, 999999] (4,000,000,000 is the largest multiple of 1,000,000 <= UINT32_MAX)
    for (int tries = 0; tries < 32; ++tries) {
        unsigned char b[4] = {0};
        if (!generate_random_bytes(b, sizeof(b))) break;
        uint32_t v = (static_cast<uint32_t>(b[0]) << 24) |
                     (static_cast<uint32_t>(b[1]) << 16) |
                     (static_cast<uint32_t>(b[2]) << 8)  |
                     static_cast<uint32_t>(b[3]);
        if (v < 4000000000u) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "%06u", v % 1000000u);
            return std::string(buf);
        }
    }
    return "000000";
}

std::string compute_sha256_hex(const void* data, size_t len) {
    unsigned char digest[32] = {0};
    const unsigned char dummy = 0;
    const unsigned char* ptr = (len > 0 && data) ? static_cast<const unsigned char*>(data) : &dummy;
    if (mbedtls_sha256(ptr, len, digest, 0) != 0) {
        return {};
    }
    return bytes_to_lower_hex(digest, sizeof(digest));
}

std::string compute_cert_pem_sha256_hex(const std::string& cert_pem) {
    if (cert_pem.empty()) return {};
    ensure_crypto_initialized();

    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    int rc = mbedtls_x509_crt_parse(&crt,
                                    reinterpret_cast<const unsigned char*>(cert_pem.c_str()),
                                    cert_pem.size() + 1);
    std::string fp;
    if (rc == 0 && crt.raw.p && crt.raw.len > 0) {
        fp = compute_sha256_hex(crt.raw.p, crt.raw.len);
    }
    mbedtls_x509_crt_free(&crt);
    return fp;
}

std::string hmac_sha256_hex(const std::string& key, const std::string& message) {
    ensure_crypto_initialized();
    const mbedtls_md_info_t* md_info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (!md_info) return {};

    unsigned char mac[32] = {0};
    const unsigned char k_dummy = 0;
    const unsigned char m_dummy = 0;
    const unsigned char* k_ptr = key.empty() ? &k_dummy : reinterpret_cast<const unsigned char*>(key.data());
    const unsigned char* m_ptr = message.empty() ? &m_dummy : reinterpret_cast<const unsigned char*>(message.data());

    if (mbedtls_md_hmac(md_info, k_ptr, key.size(), m_ptr, message.size(), mac) != 0) {
        return {};
    }
    return bytes_to_lower_hex(mac, sizeof(mac));
}

bool generate_node_identity(const std::string& display_name_hint,
                            NodeIdentityMaterial& out_identity,
                            std::string* out_err) {
    if (!ensure_crypto_initialized()) {
        if (out_err) *out_err = "Failed to initialize mbedTLS / PSA Crypto";
        return false;
    }

    NodeIdentityMaterial mat;
    mat.node_uuid    = generate_uuid_v4();
    mat.display_name = display_name_hint.empty() ? get_local_hostname() : display_name_hint;

    mbedtls_pk_context key;
    mbedtls_x509write_cert crt;
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt);

    auto fail = [&](const char* msg) -> bool {
        if (out_err) *out_err = msg;
        mbedtls_x509write_crt_free(&crt);
        mbedtls_pk_free(&key);
        return false;
    };

    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) != 0) {
        return fail("Failed to setup ECDSA key context");
    }
    if (mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key),
                            global_csprng_fill, nullptr) != 0) {
        return fail("Failed to generate ECDSA P-256 keypair");
    }

    unsigned char key_pem_buf[2048] = {0};
    if (mbedtls_pk_write_key_pem(&key, key_pem_buf, sizeof(key_pem_buf)) != 0) {
        return fail("Failed to serialize ECDSA private key PEM");
    }
    mat.privkey_pem = reinterpret_cast<const char*>(key_pem_buf);

    std::string dn = "CN=xcMusic-" + sanitize_x509_cn(mat.node_uuid) + ",O=xcMusic LAN Mesh";
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);
    if (mbedtls_x509write_crt_set_subject_name(&crt, dn.c_str()) != 0 ||
        mbedtls_x509write_crt_set_issuer_name(&crt, dn.c_str()) != 0) {
        return fail("Failed to set X.509 subject/issuer DN");
    }

    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);

    unsigned char serial[16] = {0};
    generate_random_bytes(serial, sizeof(serial));
    serial[0] = static_cast<unsigned char>((serial[0] & 0x7Fu) | 0x01u); // Positive non-zero ASN.1 INTEGER
    if (mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof(serial)) != 0) {
        return fail("Failed to set X.509 serial number");
    }

    // Wide validity window tolerant of offline/legacy clock drift on LAN machines
    if (mbedtls_x509write_crt_set_validity(&crt, "20240101000000", "20491231235959") != 0) {
        return fail("Failed to set X.509 certificate validity");
    }
    if (mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) != 0) {
        return fail("Failed to set X.509 basic constraints");
    }
    if (mbedtls_x509write_crt_set_key_usage(&crt,
            MBEDTLS_X509_KU_DIGITAL_SIGNATURE | MBEDTLS_X509_KU_KEY_AGREEMENT) != 0) {
        return fail("Failed to set X.509 key usage");
    }

    unsigned char cert_pem_buf[4096] = {0};
    if (mbedtls_x509write_crt_pem(&crt, cert_pem_buf, sizeof(cert_pem_buf),
                                  global_csprng_fill, nullptr) != 0) {
        return fail("Failed to serialize X.509 certificate PEM");
    }
    mat.cert_pem         = reinterpret_cast<const char*>(cert_pem_buf);
    mat.cert_fingerprint = compute_cert_pem_sha256_hex(mat.cert_pem);

    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);

    if (mat.cert_fingerprint.size() != 64) {
        if (out_err) *out_err = "Failed to compute X.509 SHA-256 fingerprint";
        return false;
    }

    out_identity = std::move(mat);
    return true;
}

bool validate_node_identity(const NodeIdentityMaterial& identity,
                            std::string& out_fingerprint,
                            std::string* out_err) {
    out_fingerprint.clear();
    if (identity.node_uuid.empty() || identity.cert_pem.empty() || identity.privkey_pem.empty()) {
        if (out_err) *out_err = "Incomplete node identity";
        return false;
    }
    if (!ensure_crypto_initialized()) {
        if (out_err) *out_err = "Crypto subsystem init failed";
        return false;
    }

    mbedtls_x509_crt crt;
    mbedtls_pk_context pk;
    mbedtls_x509_crt_init(&crt);
    mbedtls_pk_init(&pk);

    int rc1 = mbedtls_x509_crt_parse(&crt,
                                     reinterpret_cast<const unsigned char*>(identity.cert_pem.c_str()),
                                     identity.cert_pem.size() + 1);
    int rc2 = mbedtls_pk_parse_key(&pk,
                                   reinterpret_cast<const unsigned char*>(identity.privkey_pem.c_str()),
                                   identity.privkey_pem.size() + 1,
                                   nullptr, 0,
                                   global_csprng_fill, nullptr);
    int rc3 = (rc1 == 0 && rc2 == 0)
                  ? mbedtls_pk_check_pair(&crt.pk, &pk, global_csprng_fill, nullptr)
                  : -1;

    if (rc1 == 0 && rc2 == 0 && rc3 == 0 && crt.raw.p && crt.raw.len > 0) {
        out_fingerprint = compute_sha256_hex(crt.raw.p, crt.raw.len);
    } else if (out_err) {
        *out_err = "Certificate/private-key validation failed";
    }

    mbedtls_pk_free(&pk);
    mbedtls_x509_crt_free(&crt);
    return out_fingerprint.size() == 64;
}

std::string normalize_six_digit_pin(const std::string& raw_pin) {
    std::string digits;
    digits.reserve(6);
    for (unsigned char c : raw_pin) {
        if (std::isdigit(c)) {
            digits.push_back(static_cast<char>(c));
        }
    }
    return (digits.size() == 6) ? digits : std::string();
}

std::string compute_pairing_client_proof(const std::string& pin_6digits,
                                         const std::string& client_cert_fp,
                                         const std::string& server_cert_fp,
                                         const std::string& challenge_nonce) {
    std::string norm_pin = normalize_six_digit_pin(pin_6digits);
    if (norm_pin.empty()) return {};
    std::string key = "xcm-pair-v1-client|" + norm_pin + "|" +
                      lowercase_ascii(client_cert_fp) + "|" +
                      lowercase_ascii(server_cert_fp);
    return hmac_sha256_hex(key, challenge_nonce);
}

std::string compute_pairing_server_proof(const std::string& pin_6digits,
                                         const std::string& server_cert_fp,
                                         const std::string& client_cert_fp,
                                         const std::string& challenge_nonce,
                                         const std::string& auth_token_hex) {
    std::string norm_pin = normalize_six_digit_pin(pin_6digits);
    if (norm_pin.empty()) return {};
    std::string key = "xcm-pair-v1-server|" + norm_pin + "|" +
                      lowercase_ascii(server_cert_fp) + "|" +
                      lowercase_ascii(client_cert_fp);
    return hmac_sha256_hex(key, challenge_nonce + "|" + lowercase_ascii(auth_token_hex));
}

bool constant_time_equal(const std::string& a, const std::string& b) noexcept {
    if (a.empty() || a.size() != b.size()) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a[i] ^ b[i]);
    }
    return diff == 0;
}

} // namespace xcm::net
