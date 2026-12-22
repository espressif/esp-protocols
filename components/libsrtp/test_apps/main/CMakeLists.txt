# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
#
# SPDX-License-Identifier: Apache-2.0

# libsrtp's own srtp_driver and cipher_driver, built from the submodule; each
# main() is renamed so test_libsrtp_main.c can run both.
set(srtp_root "${CMAKE_CURRENT_LIST_DIR}/../../libsrtp")
set(srtp_driver "${srtp_root}/test/srtp_driver.c")
set(cipher_driver "${srtp_root}/crypto/test/cipher_driver.c")
set(driver_srcs "${srtp_driver}" "${cipher_driver}" "${srtp_root}/test/getopt_s.c" "${srtp_root}/test/util.c")

idf_component_register(
    SRCS "test_libsrtp_main.c" ${driver_srcs}
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "${srtp_root}/crypto/include" "${srtp_root}/test" "../../port"
    REQUIRES unity libsrtp
)

# Upstream test code: its warnings are not ours to fix
set_source_files_properties(${driver_srcs} PROPERTIES
    COMPILE_OPTIONS "-w;-Wno-error=incompatible-pointer-types;-Wno-error=implicit-function-declaration")
set_source_files_properties("${srtp_driver}" PROPERTIES COMPILE_DEFINITIONS "main=srtp_driver_main;usage=srtp_driver_usage")
set_source_files_properties("${cipher_driver}" PROPERTIES COMPILE_DEFINITIONS "main=cipher_driver_main;usage=cipher_driver_usage")
