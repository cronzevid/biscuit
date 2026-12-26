# MarauderBits

Small hardware-independent pieces of [ESP32 Marauder](https://github.com/justcallmekoko/ESP32Marauder)
(commit 5534e23), unchanged, MIT licensed (see `LICENSE`):

- `IBeacon.h` — iBeacon advert parser (BLE Analyzer)
- `BlerpVerdict.*`, `BlerpUiLayout.h` — verdict logic of the BLERP re-pairing check (NDSS 2026,
  Sacchetti & Antonioli), used by the BLE Re-pair Check app

Their unit tests: `test/test_ibeacon`, `test/test_blerp_verdict` (`pio test -e native`).
