# esp_driver_gpio is a PUBLIC requirement: the public header lws-freertos.h
# includes <driver/gpio.h>, so every consumer of libwebsockets.h needs it on
# its include path. Declaring it here propagates to all consumers.
# The IDF linux target builds lws for the host (plat/unix, no FreeRTOS), where
# there is no driver component and lws-freertos.h is not used.
if(IDF_TARGET STREQUAL "linux")
    idf_component_register(REQUIRES mbedtls)
else()
    idf_component_register(REQUIRES mbedtls esp_driver_gpio)
endif()

# On the linux target lws uses the host's sockets (plat/unix). With lwip
# enabled there, the linux example crashes in lws_context_destroy(). IDF
# defaults CONFIG_LWIP_ENABLE to n on linux and to y on chip targets.
if(IDF_TARGET STREQUAL "linux" AND CONFIG_LWIP_ENABLE)
    message(FATAL_ERROR "libwebsockets on the linux target needs CONFIG_LWIP_ENABLE=n. "
                        "lws uses the host's sockets there, not lwip.")
endif()

set(LWS_WITH_EXPORT_LWSTARGETS OFF CACHE BOOL "Export libwebsockets CMake targets.  Disable if they conflict with an outer cmake project.")
set(LWS_WITH_MBEDTLS ON CACHE BOOL "Use mbedTLS (>=2.0) replacement for OpenSSL.")
set(LWS_WITH_JPEG OFF CACHE BOOL "Enable stateful JPEG stream decoder")

# Copy a Kconfig choice into one or more lws build options. The cache entry overrides
# lws's own option() default; FORCE updates it on menuconfig changes without a fullclean.
function(lws_set kconfig)
    foreach(opt ${ARGN})
        if(CONFIG_${kconfig})
            set(${opt} ON CACHE INTERNAL "From CONFIG_${kconfig}" FORCE)
        else()
            set(${opt} OFF CACHE INTERNAL "From CONFIG_${kconfig}" FORCE)
        endif()
    endforeach()
endfunction()

# The same for lws's LWS_WITHOUT_* options, which take the opposite value.
function(lws_set_inverted kconfig)
    foreach(opt ${ARGN})
        if(CONFIG_${kconfig})
            set(${opt} OFF CACHE INTERNAL "From CONFIG_${kconfig}" FORCE)
        else()
            set(${opt} ON CACHE INTERNAL "From CONFIG_${kconfig}" FORCE)
        endif()
    endforeach()
endfunction()

lws_set_inverted(LWS_WITH_CLIENT     LWS_WITHOUT_CLIENT)
lws_set_inverted(LWS_WITH_SERVER     LWS_WITHOUT_SERVER)
lws_set_inverted(LWS_WITH_EXTENSIONS LWS_WITHOUT_EXTENSIONS)
lws_set(LWS_WITH_HTTP2          LWS_WITH_HTTP2)
lws_set(LWS_ROLE_MQTT           LWS_ROLE_MQTT)
lws_set(LWS_WITH_HTTP_AUTH      LWS_WITH_HTTP_BASIC_AUTH LWS_WITH_HTTP_DIGEST_AUTH)
lws_set(LWS_WITH_FILE_OPS       LWS_WITH_FILE_OPS)
# lws turns Secure Streams back on whenever its HTML parser (LHP) is built, and the
# display-list objects (DLO) build on LHP, so the three go together.
lws_set(LWS_WITH_SECURE_STREAMS LWS_WITH_SECURE_STREAMS LWS_WITH_LHP LWS_WITH_DLO)
lws_set(LWS_WITH_IMAGE_DECODERS LWS_WITH_UPNG LWS_WITH_GZINFLATE)
lws_set(LWS_WITH_SYS_ASYNC_DNS  LWS_WITH_SYS_ASYNC_DNS)
lws_set(LWS_WITH_THREADPOOL     LWS_WITH_THREADPOOL)
lws_set(LWS_WITH_NO_LOGS        LWS_WITH_NO_LOGS)

# HTTP/3 needs a QUIC-capable mbedTLS, which IDF does not ship: lws's own probe
# drops it on every target, with a warning. Set it off up front instead.
set(LWS_WITH_HTTP3 OFF CACHE INTERNAL "No QUIC-capable mbedTLS in IDF")
set(LWS_ROLE_QUIC OFF CACHE INTERNAL "No QUIC-capable mbedTLS in IDF")
# lws's TLS code (lws_x509_cert_fingerprint) calls the generic hash API whatever
# the options, so keep the generic crypto layer even without digest authentication.
set(LWS_WITH_GENCRYPTO ON CACHE INTERNAL "Needed by lws's TLS code")

# Custom HTTP header support (lws_hdr_custom_*) is applied as a compile definition
# after add_subdirectory() below: lws's option(LWS_WITH_CUSTOM_HEADERS) is gated
# "H1 only" and gets dropped on the FreeRTOS/minimal profile, so the CMake-option
# route leaves it #undef in lws_config.h. A PUBLIC compile define is reliable.

# ESP picolibc ships timegm() in libc but gates its <time.h> prototype behind
# BSD/GNU visibility (and the symbol isn't reliably linkable), so lws's
# CHECK_FUNCTION_EXISTS(timegm) fails and lws_http_date_parse_unix() falls back to
# mktime() — which applies the local TZ and misreads a server "GMT" Date header by
# the TZ offset (breaks HTTP clock-skew handling, e.g. AWS SigV4). Force-enable and
# supply a UTC timegm() via the port (prototype shim force-included into lws).
set(LWS_HAVE_TIMEGM 1 CACHE INTERNAL "ESP port provides UTC timegm()" FORCE)

idf_component_get_property(mbedtls_dir mbedtls COMPONENT_DIR)

# IDF linux target: a host build. lws uses plat/unix instead of plat/freertos
# (whose IDF portmacro/pthread headers don't build for the host) and links IDF's
# own mbedtls rather than whatever find_library() turns up on the host. Roles
# and extras that don't build against IDF's static archives are turned off;
# QUIC/HTTP3 needs a QUIC-patched mbedtls.
if(IDF_TARGET STREQUAL "linux")
    set(LWS_WITH_ESP32 OFF CACHE BOOL "" FORCE)
    set(LWS_PLAT_FREERTOS OFF CACHE BOOL "" FORCE)
    set(LWS_MBEDTLS_INCLUDE_DIRS
        "${mbedtls_dir}/mbedtls/include"
        "${mbedtls_dir}/port/include"
        "${mbedtls_dir}/port/psa_driver/include")
    if(EXISTS "${mbedtls_dir}/mbedtls/tf-psa-crypto/include")
        # mbedtls 4 (IDF v6): PSA crypto moved to tf-psa-crypto, and mbedcrypto
        # is gone. TFPSACRYPTO_LIBRARY names IDF's target so lws doesn't try to
        # find_library() an archive that only exists in the build tree.
        list(APPEND LWS_MBEDTLS_INCLUDE_DIRS
            "${mbedtls_dir}/mbedtls/tf-psa-crypto/include"
            "${mbedtls_dir}/mbedtls/tf-psa-crypto/drivers/builtin/include")
        set(LWS_MBEDTLS_LIBRARIES mbedtls mbedx509 tfpsacrypto CACHE STRING "" FORCE)
        set(TFPSACRYPTO_LIBRARY tfpsacrypto CACHE FILEPATH "" FORCE)
    else()
        set(LWS_MBEDTLS_LIBRARIES mbedtls mbedx509 mbedcrypto CACHE STRING "" FORCE)
    endif()
    set(LWS_MBEDTLS_INCLUDE_DIRS "${LWS_MBEDTLS_INCLUDE_DIRS}" CACHE STRING "" FORCE)
    set(LWS_WITHOUT_TESTAPPS ON CACHE BOOL "" FORCE)
    set(LWS_WITH_MINIMAL_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_SHARED OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_STATIC ON CACHE BOOL "" FORCE)
    set(LWS_WITH_ZIP_FOPS OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_HTTP_STREAM_COMPRESSION OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_ZLIB OFF CACHE BOOL "" FORCE)
    set(LWS_WITH_HTTP3 OFF CACHE BOOL "" FORCE)
    set(LWS_ROLE_QUIC OFF CACHE BOOL "" FORCE)
else()
    set(WRAP_FUNCTIONS mbedtls_ssl_handshake_step
                       lws_adopt_descriptor_vhost)

    foreach(wrap ${WRAP_FUNCTIONS})
        target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=${wrap}")
    endforeach()

    target_sources(${COMPONENT_LIB} INTERFACE "port/lws_port.c")
endif()

target_link_libraries(${COMPONENT_LIB} INTERFACE websockets)

# lws's mbedtls 4 detection probe is gated by `if (LWS_MBEDTLS_INCLUDE_DIRS)`
# in lib/tls/mbedtls/CMakeLists.txt:120, which on FreeRTOS is empty (the
# find_path call only runs on non-FreeRTOS). Result: on ESP-IDF, lws never
# sets `LWS_HAVE_MBEDTLS_V4` even when the mbedtls submodule is v4 — and
# lws's mbedtls-4-aware source (libwebsockets.h:414 etc.) goes down the
# v3 branch and breaks. Pre-set the cache var when we know IDF mbedtls is
# v4 so lws picks the right branch. Verified empirically against IDF v6.
file(STRINGS "${mbedtls_dir}/mbedtls/include/mbedtls/build_info.h"
     _mbedtls_major REGEX "^#define MBEDTLS_VERSION_MAJOR[ \t]+[0-9]+")
if(_mbedtls_major MATCHES "[ \t]+([0-9]+)" AND CMAKE_MATCH_1 GREATER_EQUAL 4)
    set(LWS_HAVE_MBEDTLS_V4 1 CACHE INTERNAL "mbedtls 4 detected on IDF" FORCE)
else()
    # Clear a stale value: reconfiguring the same build dir after switching to
    # an mbedtls-3.x IDF must not leave lws on the v4 path against v3 headers.
    unset(LWS_HAVE_MBEDTLS_V4 CACHE)
endif()

# Stop lws adding its own -Werror (the IDF build already sets -Werror globally).
set(DISABLE_WERROR ON CACHE BOOL "lws: don't treat warnings as errors" FORCE)

add_subdirectory(libwebsockets)

# lws can overrule a setting: its platform rules and option dependencies win over the
# cache (it never builds extensions on FreeRTOS, for example). Say so instead of
# ignoring the setting silently.
file(STRINGS "${CMAKE_CURRENT_BINARY_DIR}/libwebsockets/lws_config.h" lws_defines REGEX "^#define LWS_")

# MACRO is what lws_config.h defines when the feature is built; for an LWS_WITHOUT_*
# macro it is the other way round.
function(lws_warn_if_ignored kconfig macro)
    if("#define ${macro}" IN_LIST lws_defines)
        set(built TRUE)
    else()
        set(built FALSE)
    endif()
    if(macro MATCHES "^LWS_WITHOUT_")
        if(built)
            set(built FALSE)
        else()
            set(built TRUE)
        endif()
    endif()
    if((CONFIG_${kconfig} AND NOT built) OR (NOT CONFIG_${kconfig} AND built))
        message(WARNING "libwebsockets: CONFIG_${kconfig} was not applied: lws overrules it "
                        "on this target or because of another option.")
    endif()
endfunction()

lws_warn_if_ignored(LWS_WITH_CLIENT         LWS_WITH_CLIENT)
lws_warn_if_ignored(LWS_WITH_SERVER         LWS_WITH_SERVER)
lws_warn_if_ignored(LWS_WITH_EXTENSIONS     LWS_WITHOUT_EXTENSIONS)
lws_warn_if_ignored(LWS_WITH_HTTP2          LWS_WITH_HTTP2)
lws_warn_if_ignored(LWS_ROLE_MQTT           LWS_ROLE_MQTT)
lws_warn_if_ignored(LWS_WITH_HTTP_AUTH      LWS_WITH_HTTP_BASIC_AUTH)
lws_warn_if_ignored(LWS_WITH_FILE_OPS       LWS_WITH_FILE_OPS)
lws_warn_if_ignored(LWS_WITH_SECURE_STREAMS LWS_WITH_SECURE_STREAMS)
lws_warn_if_ignored(LWS_WITH_IMAGE_DECODERS LWS_WITH_UPNG)
lws_warn_if_ignored(LWS_WITH_SYS_ASYNC_DNS  LWS_WITH_SYS_ASYNC_DNS)
lws_warn_if_ignored(LWS_WITH_THREADPOOL     LWS_WITH_THREADPOOL)
lws_warn_if_ignored(LWS_WITH_NO_LOGS        LWS_WITH_NO_LOGS)

# The IDF build compiles everything with a global -Werror.  IDF v6's mbedtls
# headers emit a harmless MBEDTLS_PSA_BUILTIN_ALG_HMAC redefinition warning
# (esp_config.h vs tf-psa-crypto) that lws's sources pull in via libwebsockets.h
# -> mbedtls/ssl.h; -Wno-error keeps that from failing the build.  See esp-idf
# esp_config.h redefinition bug.
target_compile_options(websockets PRIVATE -Wno-unused-variable -Wno-error)

# Supply a UTC timegm() for lws (LWS_HAVE_TIMEGM set above). lws_http_date_parse_unix()
# calls timegm(); the port source defines it and the shim force-includes a prototype
# so date.c links against it instead of an implicit (int-returning) declaration.
target_sources(websockets PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/port/lws_timegm.c")
target_compile_options(websockets PRIVATE "-include${CMAKE_CURRENT_SOURCE_DIR}/port/lws_timegm_shim.h")

# Enable custom HTTP header read APIs (lws_hdr_custom_*). PUBLIC so both lws's own
# sources and consumers (e.g. KVS WebRTC signaling) see the macro. Reliable where
# the lws CMake option is dropped on the FreeRTOS/minimal profile. On the linux
# target lws keeps the option and lws_config.h defines it already; a second
# definition would be a redefinition warning in every consumer.
if(CONFIG_LWS_WITH_CUSTOM_HEADERS AND NOT IDF_TARGET STREQUAL "linux")
    target_compile_definitions(websockets PUBLIC LWS_WITH_CUSTOM_HEADERS=1 LWS_WITH_CUSTOM_HTTP_HEADERS=1)
endif()

# mbedTLS 4 (IDF v6) split public headers across tf-psa-crypto/. The inner
# `websockets` target reaches mbedtls headers via lws's hardcoded
# $ENV{IDF_PATH}/components/mbedtls/... list (lib/CMakeLists.txt:60), which
# only mentions mbedtls/include + port/include. Inject the new dirs here
# when present so the IDF v6 (mbedtls 4) chain resolves; the EXISTS guard
# keeps IDF v5.x (mbedtls 3) builds untouched.
# Drop once upstream lws covers tf-psa-crypto in its ESP_PLATFORM block.
if(EXISTS "${mbedtls_dir}/mbedtls/tf-psa-crypto/include")
    target_include_directories(websockets PRIVATE
        "${mbedtls_dir}/mbedtls/tf-psa-crypto/include"
        "${mbedtls_dir}/mbedtls/tf-psa-crypto/drivers/builtin/include"
        "${mbedtls_dir}/port/psa_driver/include")
endif()

if(IDF_TARGET STREQUAL "linux")
    # lws only reaches IDF's mbedtls through LWS_MBEDTLS_INCLUDE_DIRS for its
    # probes; its sources need the same dirs.
    target_include_directories(websockets PRIVATE ${LWS_MBEDTLS_INCLUDE_DIRS})
    # On mbedtls 4, tfpsacrypto calls IDF's allocator hooks
    # (esp_mbedtls_mem_calloc/free) in the mbedtls component library, but that
    # library is only ever linked before tfpsacrypto: it depends on tfpsacrypto,
    # not the other way round. Name its archive file after lws's own mbedtls
    # libraries so the hooks resolve in a consumer that doesn't happen to link
    # the component again later. A file, not the target: CMake would move the
    # target ahead of its dependencies. Plain signature, as lws uses on this
    # target (CMake rejects mixing it with the keyword form).
    idf_component_get_property(_lws_mbedtls_lib mbedtls COMPONENT_LIB)
    target_link_libraries(websockets "$<TARGET_FILE:${_lws_mbedtls_lib}>")
    add_dependencies(websockets ${_lws_mbedtls_lib})
    # lws writes lws_config.h into two dirs on the consumer include path, both
    # defining LWS_WITH_CUSTOM_HEADERS unguarded. Clang (macOS host) flags the
    # redefinition; GCC rejects the option name, so gate it to Clang.
    if(CMAKE_C_COMPILER_ID MATCHES "Clang")
        target_compile_options(websockets PRIVATE -Wno-error=macro-redefined)
        target_compile_options(${COMPONENT_LIB} INTERFACE -Wno-error=macro-redefined)
    endif()
    return()
endif()

# The include workarounds below reach into components that only exist on
# IDF v6 (esp_hal_mspi, esp_blockdev, esp_libc). idf_component_get_property
# hard-errors if the component isn't in the build, so gate every lookup on
# BUILD_COMPONENTS membership first - that keeps IDF v5.x untouched.
idf_build_get_property(_lws_build_comps BUILD_COMPONENTS)

# lib/misc/romfs.c pulls esp_flash.h, whose IDF v6 include chain spans
# components split out in v6 (esp_hal_mspi for hal/spi_flash_types.h,
# esp_blockdev; on IDF v6.2 also esp_mspi, home of spi_flash_err.h) that aren't on
# lws's hardcoded include list. Add their include
# dirs (not link, which would re-inherit IDF's -Werror).
# esp_security / esp_hal_security: the mbedTLS-4 PSA header chain (psa/crypto.h
# -> driver-context composites) pulls the ESP HW-crypto driver context headers,
# which include esp_ds.h / esp_key_mgr.h (esp_security); those in turn include
# hal/key_mgr_types.h (esp_hal_security). mbedtls links these PRIVATE so they
# aren't propagated to this add_subdirectory target — add both here.
foreach(_lws_extra_comp esp_hal_mspi esp_mspi esp_blockdev esp_security esp_hal_security)
    if(_lws_extra_comp IN_LIST _lws_build_comps)
        idf_component_get_property(_lws_cdir ${_lws_extra_comp} COMPONENT_DIR)
        if(_lws_cdir AND EXISTS "${_lws_cdir}/include")
            target_include_directories(websockets PRIVATE "${_lws_cdir}/include")
        endif()
    endif()
endforeach()

# lws-freertos.h includes driver/gpio.h (IDF v6 esp_driver_gpio). That component
# isn't in BUILD_COMPONENTS yet when this file runs (ordering), so the IN_LIST
# guard above would skip it — reference the IDF path directly instead.
if(EXISTS "$ENV{IDF_PATH}/components/esp_driver_gpio/include/driver/gpio.h")
    target_include_directories(websockets PRIVATE "$ENV{IDF_PATH}/components/esp_driver_gpio/include")
endif()

# lws's hardcoded ESP include list still points at the legacy 'newlib'
# component, whose non-TLS errno.h shadows IDF v6's esp_libc (picolibc) TLS
# errno - which then fails to link ("TLS definition ... mismatches non-TLS
# reference in async-dns.c.obj"). Prepend esp_libc's platform_include so its
# TLS errno.h wins.
if(esp_libc IN_LIST _lws_build_comps)
    idf_component_get_property(_esp_libc_dir esp_libc COMPONENT_DIR)
    if(_esp_libc_dir AND EXISTS "${_esp_libc_dir}/platform_include")
        target_include_directories(websockets BEFORE PRIVATE "${_esp_libc_dir}/platform_include")
    endif()
endif()
