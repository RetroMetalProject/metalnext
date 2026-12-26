// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) 2026 David Crespo Tascón
//
// rmtls_config.h: Mbed TLS 3.6's configuration for components/rmhttps, given to every Mbed TLS file by
// mk/mbedtls.mk as MBEDTLS_CONFIG_FILE: a TLS 1.2 client and nothing else, after ZXMetalCircle's zxmc_config.h, which
// downloads from GitHub on Circle with the same set. TLS 1.3 would bring Mbed TLS's PSA layer with it: later, if a
// server asks for it.
//
// Not here, on purpose: MBEDTLS_HAVE_TIME and MBEDTLS_HAVE_TIME_DATE (a certificate's dates are not checked, so no
// clock is needed; the catalog's signature is the second layer), MBEDTLS_NET_C and MBEDTLS_FS_IO (POSIX: rmhttps
// brings its own socket and files), MBEDTLS_AESCE_C (the Pi 3 and 4 have no Armv8 crypto instructions, and its
// detection asks Linux).
#ifndef RMTLS_CONFIG_H
#define RMTLS_CONFIG_H

// The platform: newlib (circle-stdlib) gives calloc, free and snprintf; the SoC's generator gives the entropy
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT		// mbedtls_hardware_poll () in rmhttps.cpp
#define MBEDTLS_HAVE_ASM			// the bignum's AArch64 assembly
#define MBEDTLS_DEPRECATED_REMOVED

// TLS 1.2, client side
#define MBEDTLS_SSL_TLS_C
#define MBEDTLS_SSL_CLI_C
#define MBEDTLS_SSL_PROTO_TLS1_2
#define MBEDTLS_SSL_SERVER_NAME_INDICATION
#define MBEDTLS_SSL_EXTENDED_MASTER_SECRET
#define MBEDTLS_SSL_IN_CONTENT_LEN	16384	// a server may send records this long
#define MBEDTLS_SSL_OUT_CONTENT_LEN	4096	// we send requests only
#define MBEDTLS_KEY_EXCHANGE_ECDHE_ECDSA_ENABLED
#define MBEDTLS_KEY_EXCHANGE_ECDHE_RSA_ENABLED

// Public keys and curves: RSA and ECDSA certificates; P-256, P-384 and X25519 for the key exchange
#define MBEDTLS_BIGNUM_C
#define MBEDTLS_RSA_C
#define MBEDTLS_PKCS1_V15
#define MBEDTLS_PKCS1_V21			// RSA-PSS signatures
#define MBEDTLS_ECP_C
#define MBEDTLS_ECDH_C
#define MBEDTLS_ECDSA_C
#define MBEDTLS_ECP_DP_SECP256R1_ENABLED
#define MBEDTLS_ECP_DP_SECP384R1_ENABLED
#define MBEDTLS_ECP_DP_CURVE25519_ENABLED
#define MBEDTLS_ECP_NIST_OPTIM

// Hashes and ciphers: AES-GCM and ChaCha20-Poly1305
#define MBEDTLS_MD_C
#define MBEDTLS_SHA224_C
#define MBEDTLS_SHA256_C
#define MBEDTLS_SHA384_C
#define MBEDTLS_SHA512_C
#define MBEDTLS_CIPHER_C
#define MBEDTLS_AES_C
#define MBEDTLS_GCM_C
#define MBEDTLS_CHACHA20_C
#define MBEDTLS_POLY1305_C
#define MBEDTLS_CHACHAPOLY_C

// Randomness
#define MBEDTLS_ENTROPY_C
#define MBEDTLS_CTR_DRBG_C

// Certificates
#define MBEDTLS_PK_C
#define MBEDTLS_PK_PARSE_C
#define MBEDTLS_X509_USE_C
#define MBEDTLS_X509_CRT_PARSE_C
#define MBEDTLS_PEM_PARSE_C
#define MBEDTLS_BASE64_C
#define MBEDTLS_ASN1_PARSE_C
#define MBEDTLS_ASN1_WRITE_C
#define MBEDTLS_OID_C

// Diagnostics: the handshake's steps into the log (CRMHTTPS::SetDebug), and error codes as text
#define MBEDTLS_DEBUG_C
#define MBEDTLS_ERROR_C

#endif
