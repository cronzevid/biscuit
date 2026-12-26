# EspSdr

Receive-only SDR on the ESP32-C3 Wi-Fi receiver, used by the Spectrum app.

Files from [ESPARGOS esp-sdr](https://github.com/ESPARGOS/esp-sdr) (commit 3ab3b65), and
`esp_sdr_c3.c`, adapted from its `main/targets/esp32c3/receiver.c`. Licensed GPL-3.0-or-later
(see `LICENSE`). Firmware built with this library is a combined work: distribute its binaries
under GPL-3.0-or-later, with the source.

Needs the link wraps set in `platformio.ini` (`firmware_tuned_c3`): `chip_v7_set_chan_ana`,
`set_rx_gain_cal_dc`, `set_rx_gain_table`. The PHY ABI it touches matches esp-phy-lib
C3 `phy_version 1235` (ESP-IDF 5.5.5), the same C3 PHY esp-sdr pins.
