# SPDX-FileCopyrightText: 2026 Espressif Systems (Shanghai) CO LTD
# SPDX-License-Identifier: Apache-2.0
from pytest_embedded import Dut


# The target comes from --target (CI runs it on an ESP32)
def test_libsrtp(dut: Dut) -> None:
    dut.expect_unity_test_output(timeout=60)
