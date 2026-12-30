// ECDSA P-256 / SHA-256 check of a release signature (DER), as made by tools/release.py.
// Depends only on mbedTLS, so firmware/test/host/test_signature.cpp runs this same code on a PC.
#pragma once
#include <mbedtls/ecdsa.h>
#include <mbedtls/sha256.h>
#include <stddef.h>
#include <stdint.h>

// `key` is the uncompressed public point: 0x04 || X || Y.
inline bool verifyRelease(const uint8_t key[65], const uint8_t* msg, size_t msgLen, const uint8_t* sig, size_t sigLen) {
  uint8_t hash[32];
  if (mbedtls_sha256(msg, msgLen, hash, 0) != 0) return false;
  mbedtls_ecp_group group;
  mbedtls_ecp_point point;
  mbedtls_mpi r, s;
  mbedtls_ecp_group_init(&group);
  mbedtls_ecp_point_init(&point);
  mbedtls_mpi_init(&r);
  mbedtls_mpi_init(&s);

  // SEQUENCE { INTEGER r, INTEGER s }: short lengths only, which always fit for P-256.
  bool ok = false;
  const uint8_t *p = sig, *end = sig + sigLen;
  auto integer = [&](mbedtls_mpi* out) {
    if (end - p < 3 || p[0] != 0x02 || p[1] == 0 || p[1] > 33 || end - p < 2 + p[1]) return false;
    int err = mbedtls_mpi_read_binary(out, p + 2, p[1]);
    p += 2 + p[1];
    return err == 0;
  };
  if (sigLen >= 8 && p[0] == 0x30 && p[1] < 0x80 && (size_t)p[1] + 2 == sigLen) {
    p += 2;
    ok = integer(&r) && integer(&s) && p == end &&
         mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_SECP256R1) == 0 &&
         mbedtls_ecp_point_read_binary(&group, &point, key, 65) == 0 &&
         mbedtls_ecp_check_pubkey(&group, &point) == 0 &&
         mbedtls_ecdsa_verify(&group, hash, sizeof hash, &point, &r, &s) == 0;
  }
  mbedtls_mpi_free(&s);
  mbedtls_mpi_free(&r);
  mbedtls_ecp_point_free(&point);
  mbedtls_ecp_group_free(&group);
  return ok;
}
