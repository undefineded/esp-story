#pragma once
#include <cstdint>

namespace Ai {

// DigiCert Global Root G2, valid 2013-08-01 .. 2038-01-15.
// SHA-256 fingerprint: cb3ccbb76031e5e0138f8dd39a23f9de47ffc35e43c1144cea27d46a5ab1cb5f
// Verified against the live chain used by api.deepseek.com on 2026-12-29
// (leaf -> TrustAsia DV TLS RSA CA 2025 -> this root). Source:
// https://cacerts.digicert.com/DigiCertGlobalRootG2.crt (DER, 914 bytes).
extern const char kDeepSeekRootCaPem[];

}  // namespace Ai
