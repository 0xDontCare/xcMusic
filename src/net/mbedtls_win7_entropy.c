#if defined(_WIN32)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wincrypt.h>

#include "mbedtls/build_info.h"
#include "mbedtls/entropy.h"

int mbedtls_hardware_poll(void* data, unsigned char* output, size_t len, size_t* olen) {
    (void)data;
    if (! olen) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }
    *olen = 0;
    if (len == 0) {
        return 0;
    }
    if (!output) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }

    HCRYPTPROV prov = 0;
    if (!CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_FULL,
                              CRYPT_VERIFYCONTEXT | CRYPT_SILENT)) {
        return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
    }

    size_t remaining = len;
    unsigned char* cursor = output;
    while (remaining > 0) {
        DWORD chunk = (remaining > 0x7FFFFFFFu) ? 0x7FFFFFFFu : (DWORD)remaining;
        if (!CryptGenRandom(prov, chunk, cursor)) {
            CryptReleaseContext(prov, 0);
            return MBEDTLS_ERR_ENTROPY_SOURCE_FAILED;
        }
        cursor    += chunk;
        remaining -= chunk;
        *olen     += chunk;
    }

    CryptReleaseContext(prov, 0);
    return 0;
}

#else
/* Non-empty translation unit on POSIX */
typedef int xcm_mbedtls_win7_entropy_unused_t;
#endif
