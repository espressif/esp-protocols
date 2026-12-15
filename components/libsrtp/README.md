# libsrtp

[![Component Registry](https://components.espressif.com/components/espressif/libsrtp/badge.svg)](https://components.espressif.com/components/espressif/libsrtp)

[libsrtp](https://github.com/cisco/libsrtp) (Cisco) port for ESP-IDF using the mbedtls crypto backend with AES-GCM.

Used for SRTP/SRTCP packet protection in WebRTC and other RTP-based protocols on ESP32-series chips.

> **Not the same as `espressif/esp_libsrtp`.** The existing `espressif/esp_libsrtp` component is a pre-built closed-source libSRTP binary distributed via `esp-adf-libs` (Custom license). `libsrtp` is an open-source wrapper around upstream [`cisco/libsrtp` 2.x](https://github.com/cisco/libsrtp) — built from source as part of your project, BSD-3-Clause upstream + Apache-2.0 port code. Pick `libsrtp` when you need the source-built, open-source path (e.g. for WebRTC integrations); pick `esp_libsrtp` when you're already on the ADF binary stack.

## Features

- libsrtp [`v2.8.0`](https://github.com/cisco/libsrtp/releases/tag/v2.8.0) (commit `24b3bf8`)
- mbedtls crypto backend (AES-CM, AES-GCM, HMAC-SHA1) — IDF's mbedTLS routes AES through the on-chip AES peripheral when `CONFIG_MBEDTLS_HARDWARE_AES=y` (default)
- AEAD profiles: `AEAD_AES_128_GCM`, `AEAD_AES_256_GCM`
- SRTP profiles: `AES_CM_128_HMAC_SHA1_80`, `AES_CM_128_HMAC_SHA1_32`

## Add to a project

```bash
idf.py add-dependency "espressif/libsrtp^2.8.0"
```

Or in your project's `main/idf_component.yml`:

```yaml
dependencies:
  espressif/libsrtp: "^2.8.0"
```

Requires ESP-IDF ≥ 5.4.

## Tests

- `test_apps/` — on-target Unity tests: init/shutdown, the version string, and libsrtp's own
  `srtp_driver -v` and `cipher_driver -v`, built from the submodule. Run with `pytest_libsrtp.py`. CI runs them on an ESP32 for IDF v5.5 and
  v6.0, with AES-CM on the peripheral and through PSA (`sdkconfig.ci.psa`); it does
  not cover the cloned HMAC states, which ESP32 does not use.
- `host_test/` — IDF Linux-target binary that performs an AES-GCM-128
  protect/unprotect roundtrip. Run with `pytest_libsrtp_linux.py`.

## Source

This wrapper bundles [cisco/libsrtp](https://github.com/cisco/libsrtp) as a git submodule pinned at the upstream release tag. Besides the build glue (`CMakeLists.txt`, `port/config.h`), `port/` replaces four upstream files:
- `port/crypto_kernel.c`: AES-ICM-192 except with mbedTLS 3 on an AES peripheral without 192-bit keys (`SOC_AES_SUPPORT_AES_192`).
- `port/aes_icm_mbedtls.c`, `port/aes_icm_ext.h`: whole AES-CM blocks in one in-place PSA update; AES-CM on the peripheral with `SRTP2_AES_ICM_ESP_AES`.
- `port/hmac_mbedtls.c`: HMAC pad states hashed once per key (`SRTP2_HMAC_CLONED_STATES`).

Re-port all four when bumping the submodule. The crypto files keep upstream's formatting, so a diff against upstream shows only the local changes.

## License

`Apache-2.0 AND BSD-3-Clause` — the ESP-IDF port glue under this repo (`CMakeLists.txt`, `port/`, `Kconfig`, build scripts) is Apache-2.0 (see `LICENSE`); the bundled `libsrtp/` submodule remains under upstream's BSD-3-Clause (see `libsrtp/LICENSE`).
