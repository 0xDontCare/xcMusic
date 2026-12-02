#ifndef XCMUSIC_MBEDTLS_XCM_CONFIG_H
#define XCMUSIC_MBEDTLS_XCM_CONFIG_H

/* Enable multi-threaded mbedTLS + PSA Crypto safety across worker threads */
#define MBEDTLS_THREADING_C
#define MBEDTLS_THREADING_PTHREAD

#if defined(_WIN32)
/*
 * On Windows, default mbedTLS 3.6 entropy_poll.c imports BCryptGenRandom
 * (bcrypt.dll). Use CryptAcquireContextW + CryptGenRandom (advapi32.dll)
 * via mbedtls_hardware_poll() for universal Windows 7 RTM/SP1+ compatibility
 * with zero extra DLL imports.
 */
#define MBEDTLS_NO_PLATFORM_ENTROPY
#define MBEDTLS_ENTROPY_HARDWARE_ALT
#endif

#endif /* XCMUSIC_MBEDTLS_XCM_CONFIG_H */
