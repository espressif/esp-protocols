# SPDX-FileCopyrightText: 2024-2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

set(SRTP_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/libsrtp")

# Vendored port-side sources, each replacing its upstream file:
# - crypto_kernel.c: AES-ICM-192 except with mbedTLS 3 on an AES
#   peripheral without 192-bit keys (SOC_AES_SUPPORT_AES_192).
# - aes_icm_mbedtls.c, aes_icm_ext.h: whole AES-CM blocks in one in-place PSA update; AES-CM
#   on the peripheral with SRTP2_AES_ICM_ESP_AES.
# - hmac_mbedtls.c: HMAC pad states hashed once per key
#   (SRTP2_HMAC_CLONED_STATES).
# The crypto files keep upstream's formatting (ci/ignore_astyle.txt).
#
# Bundled into port/ rather than applied as a `git apply` patch at configure
# time, so the wrapper works cleanly when installed via the IDF Component
# Registry (the registry tarball has no .git dir for `git apply` to operate
# on). Re-port from upstream when bumping the libsrtp submodule.
set(SRTP_PORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/port")

# Crypto: the mbedTLS backend, as upstream builds it with ENABLE_MBEDTLS. Each
# built-in file defines the same symbols as its mbedTLS twin, so only one of a
# pair is built. HMAC-SHA1 uses the built-in hmac.c and sha1.c when
# SRTP2_HMAC_MBEDTLS is off.
if(CONFIG_SRTP2_HMAC_MBEDTLS)
    set(SRTP_HMAC_SRCS "${SRTP_PORT_DIR}/hmac_mbedtls.c")      # replaces ${SRTP_ROOT}/crypto/hash/hmac_mbedtls.c
else()
    set(SRTP_HMAC_SRCS "${SRTP_ROOT}/crypto/hash/hmac.c" "${SRTP_ROOT}/crypto/hash/sha1.c")
endif()

idf_component_register(
    SRCS "${SRTP_ROOT}/srtp/srtp.c"
        "${SRTP_ROOT}/crypto/cipher/aes_gcm_mbedtls.c"
        "${SRTP_PORT_DIR}/aes_icm_mbedtls.c"   # replaces ${SRTP_ROOT}/crypto/cipher/aes_icm_mbedtls.c
        "${SRTP_ROOT}/crypto/cipher/cipher.c"
        "${SRTP_ROOT}/crypto/cipher/cipher_test_cases.c"
        "${SRTP_ROOT}/crypto/cipher/null_cipher.c"
        "${SRTP_ROOT}/crypto/hash/auth.c"
        ${SRTP_HMAC_SRCS}
        "${SRTP_ROOT}/crypto/hash/auth_test_cases.c"
        "${SRTP_ROOT}/crypto/hash/null_auth.c"
        "${SRTP_PORT_DIR}/crypto_kernel.c"     # replaces ${SRTP_ROOT}/crypto/kernel/crypto_kernel.c
        "${SRTP_ROOT}/crypto/kernel/alloc.c"
        "${SRTP_ROOT}/crypto/kernel/err.c"
        "${SRTP_ROOT}/crypto/kernel/key.c"
        "${SRTP_ROOT}/crypto/math/datatypes.c"
        "${SRTP_ROOT}/crypto/replay/rdb.c"
        "${SRTP_ROOT}/crypto/replay/rdbx.c"

    PRIV_INCLUDE_DIRS
        "${CMAKE_CURRENT_SOURCE_DIR}/port"     # first: port/aes_icm_ext.h replaces the upstream header
        "${SRTP_ROOT}/crypto/include"
        "${SRTP_ROOT}/crypto/cipher"           # cipher_test_cases.h, for port/aes_icm_mbedtls.c
        "${SRTP_ROOT}/crypto/hash"             # auth_test_cases.h, for port/hmac_mbedtls.c
    INCLUDE_DIRS
        "${SRTP_ROOT}/include"                  # upstream API headers (srtp.h, ekt.h, ...)
        "${CMAKE_CURRENT_SOURCE_DIR}/include"   # srtp2/ namespace shim so consumers can still <srtp2/srtp.h>

    REQUIRES "mbedtls"
)

# Fully suppress (not just downgrade) warnings from third-party libsrtp
# sources. The repo-wide CI pipeline runs idf-build-apps with strict
# warning checking, so -Wno-error=* alone (which keeps the warning
# printed) trips the matrix on otherwise-valid builds. We can't fix the
# warnings upstream, so silence them here. Apple clang on IDF's Linux
# target does not recognise -Wno-conflicting-types, so probe first.
include(CheckCCompilerFlag)
check_c_compiler_flag("-Wno-conflicting-types" SRTP2_HAS_NO_CONFLICTING_TYPES)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-format
    -Wno-unused-function
    -Wno-unused-variable
    -Wno-unused-but-set-variable
    -Wno-sign-compare
    -Wno-type-limits
    -Wno-pointer-sign
    -Wno-implicit-function-declaration
    -Wno-strict-prototypes
    -Wno-old-style-definition
    -Wno-incompatible-pointer-types
)
if(SRTP2_HAS_NO_CONFLICTING_TYPES)
    target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-conflicting-types)
endif()

target_compile_definitions(${COMPONENT_LIB} PUBLIC
    -DHAVE_CONFIG_H
)
