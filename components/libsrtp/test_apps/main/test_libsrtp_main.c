/*
 * SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
 *
 * SPDX-License-Identifier: Apache-2.0
 *
 * Link and API smoke tests, and libsrtp's own srtp_driver and cipher_driver
 * (built from the submodule) on the target.
 */
#include <string.h>
#include "unity.h"
#include "srtp2/srtp.h"
#include "getopt_s.h"

int srtp_driver_main(int argc, char *argv[]);
int cipher_driver_main(int argc, char *argv[]);

/* Runs one driver as `name opt`; a failing driver calls exit() */
static int run_driver(int (*driver_main)(int, char **), char *name, char *opt)
{
    char *argv[] = { name, opt, NULL };

    optind_s = 0;
    return driver_main(2, argv);
}

TEST_CASE("srtp_init then srtp_shutdown succeed", "[srtp2]")
{
    TEST_ASSERT_EQUAL(srtp_err_status_ok, srtp_init());
    TEST_ASSERT_EQUAL(srtp_err_status_ok, srtp_shutdown());
}

TEST_CASE("srtp_get_version_string returns non-empty", "[srtp2]")
{
    const char *v = srtp_get_version_string();
    TEST_ASSERT_NOT_NULL(v);
    TEST_ASSERT_GREATER_THAN(0, strlen(v));
}

TEST_CASE("cipher_driver -v: cipher self-tests and buffering", "[srtp2]")
{
    TEST_ASSERT_EQUAL(0, run_driver(cipher_driver_main, "cipher_driver", "-v"));
}

TEST_CASE("srtp_driver -v: SRTP/SRTCP known answers and round trips", "[srtp2]")
{
    TEST_ASSERT_EQUAL(0, run_driver(srtp_driver_main, "srtp_driver", "-v"));
}

void app_main(void)
{
    UNITY_BEGIN();
    unity_run_all_tests();
    UNITY_END();
}
