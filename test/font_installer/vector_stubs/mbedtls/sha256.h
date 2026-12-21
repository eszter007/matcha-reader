#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

// Not SHA-256: a 64-bit FNV-1a over the whole stream, so the tests can tell files apart and the
// result does not depend on how the reads are split.
struct mbedtls_sha256_context {
  uint64_t hash = 0;
};
inline void mbedtls_sha256_init(mbedtls_sha256_context* ctx) { ctx->hash = 0; }
inline int mbedtls_sha256_starts(mbedtls_sha256_context* ctx, int) {
  ctx->hash = 1469598103934665603ull;
  return 0;
}
inline int mbedtls_sha256_update(mbedtls_sha256_context* ctx, const unsigned char* input, size_t length) {
  for (size_t i = 0; i < length; ++i) ctx->hash = (ctx->hash ^ input[i]) * 1099511628211ull;
  return 0;
}
inline int mbedtls_sha256_finish(mbedtls_sha256_context* ctx, unsigned char output[32]) {
  memset(output, 0, 32);
  memcpy(output, &ctx->hash, sizeof(ctx->hash));
  return 0;
}
inline void mbedtls_sha256_free(mbedtls_sha256_context*) {}
