# How to Create an Issue

Use GitHub Issues to report bugs, request features, or point out documentation problems in
OpenWiFiLink.

## Table of Contents

- [Before You Open an Issue](#before-you-open-an-issue)
- [What to Include](#what-to-include)
- [Good Issue Reports](#good-issue-reports)
- [Where to Submit](#where-to-submit)

## Before You Open an Issue

- Search existing issues first, open and closed.
- Check the latest [README.md](../README.md), and above all the notes for your port in
  [docs/ports.md](ports.md): some behaviour is a known platform limit (for example, a UNO R4
  WiFi can't tell a wrong password from a missing access point, and a Pico W radio that
  doesn't power up needs a reset).
- Check [SCENARIOS.md](../SCENARIOS.md): if the manager does something a scenario row says
  it shouldn't, name the row's ID.
- Reproduce the problem with the matching example, or the smallest sketch or program you
  can make:
  - Arduino: [examples/arduino/basic](../examples/arduino/basic)
  - Pico SDK: [examples/pico/basic](../examples/pico/basic)
  - ESP-IDF: [examples/esp-idf/basic](../examples/esp-idf/basic)
- For a change to the core or the port rules, run the host tests (see **Tests** in the
  README) and say whether they pass.

## What to Include

- A short, clear title, e.g. "ESP-IDF: AUTH_FAILED reported when the AP reboots".
- What you expected to happen.
- What actually happened.
- Exact steps to reproduce: how you caused the failure (wrong password, AP switched off,
  out of range, DHCP server stopped, ...).
- **The library version**: from `version` or `library.properties`, or the git commit.
- **Your port and toolchain**:
  - Arduino: the board and the core with its version (Arduino ESP32 core, arduino-pico,
    or the UNO R4 core and its WiFiS3 bridge firmware).
  - Pico SDK: the board (`pico_w` or `pico2_w`), the pico-sdk version and the cyw43
    driver version.
  - ESP-IDF: the target (`esp32`, `esp32s3`, ...) and the ESP-IDF version.
  - MicroPython: the board and the firmware version (`os.uname()`).
- **The network**: security (open, WPA2, WPA3), band, and anything unusual about the
  access point.
- **Any configuration that isn't the default** (`owlink_config_t`).
- **The event log** around the problem, e.g.
  `WIFI FAILED reason=AUTH_FAILED code=202 retry_ms=1430`, and **the status lines**
  (`owlink_status_lines()`, or `status_lines()` in MicroPython).
- Compiler output for a build failure, in full.

Don't paste your Wi-Fi password or your `wifi_credentials.h`. The status lines never
print the password, but they do print the SSID: replace it if you'd rather not share it.

## Good Issue Reports

- Keep the report focused on one problem.
- Include code snippets only when they help reproduce the issue.
- Say whether the problem happens on one port only, or on every port you tried.
- For a feature request or a new port, describe the use case and the platform first.

## Where to Submit

Open a new issue on the OpenWiFiLink GitHub repository:

<https://github.com/thesourcebuild/OpenWiFiLink/issues>
