#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace xcm::net {

struct NodeIdentityMaterial {
    std::string node_uuid;        // RFC 4122 v4 UUID
    std::string display_name;     // Human-readable node name (defaults to OS hostname)
    std::string cert_pem;         // Self-signed ECDSA P-256 X.509 v3 certificate (PEM)
    std::string privkey_pem;      // ECDSA P-256 private key (PEM)
    std::string cert_fingerprint; // Lowercase 64-char hex SHA-256 of DER certificate
};

// Ensures PSA Crypto + thread-safe global CSPRNG are initialized.
bool ensure_crypto_initialized();

// Thread-safe CSPRNG callback compatible with mbedTLS f_rng(void*, unsigned char*, size_t).
int global_csprng_fill(void* user_ctx, unsigned char* output, size_t len);

bool        generate_random_bytes(void* output, size_t len);
std::string generate_random_hex(size_t num_bytes);
std::string generate_uuid_v4();
std::string generate_six_digit_pin();

// Generates a fresh ECDSA P-256 node identity (UUID + self-signed X.509 v3 cert + SHA-256 DER fingerprint).
bool generate_node_identity(const std::string& display_name_hint,
                            NodeIdentityMaterial& out_identity,
                            std::string* out_err = nullptr);

// Validates an existing PEM cert + private key pair and recomputes its SHA-256 DER fingerprint.
bool validate_node_identity(const NodeIdentityMaterial& identity,
                            std::string& out_fingerprint,
                            std::string* out_err = nullptr);

std::string bytes_to_lower_hex(const unsigned char* data, size_t len);
std::string compute_sha256_hex(const void* data, size_t len);
std::string compute_cert_pem_sha256_hex(const std::string& cert_pem);
std::string hmac_sha256_hex(const std::string& key, const std::string& message);

// Mutual TOFU 6-digit PIN pairing proof helpers (binds PIN to BOTH TLS cert fingerprints)
std::string normalize_six_digit_pin(const std::string& raw_pin);
std::string compute_pairing_client_proof(const std::string& pin_6digits,
                                         const std::string& client_cert_fp,
                                         const std::string& server_cert_fp,
                                         const std::string& challenge_nonce);
std::string compute_pairing_server_proof(const std::string& pin_6digits,
                                         const std::string& server_cert_fp,
                                         const std::string& client_cert_fp,
                                         const std::string& challenge_nonce,
                                         const std::string& auth_token_hex);

bool constant_time_equal(const std::string& a, const std::string& b) noexcept;

} // namespace xcm::net
