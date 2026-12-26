# RemoteId

ASTM F3411 / ASD-STAN EN 4709-002 drone Remote ID decoding (Wi-Fi beacon, Wi-Fi NAN, BLE
service data 0xFFFA) and the per-aircraft record store.

From [ESP32 Marauder](https://github.com/justcallmekoko/ESP32Marauder) (commit 5534e23),
MIT licensed (see `LICENSE`): `RemoteIdDecoder.*` and `RemoteIdModel.*` unchanged,
`RemoteIdMerge.*` extracted from `WiFiScanRemoteId.h`. Its unit tests live in
`test/test_remote_id_decoder` and `test/test_remote_id_model` (`pio test -e native`).
