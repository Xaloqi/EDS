# SID 0x29 example glue (EDS#52)

`example_auth.c` turns SID 0x29 Authentication on in an example built with
`-DEXTRA_CONF_FILE=auth.conf`: it registers the board's entropy driver as the
RNG (0x29 refuses every challenge without one, NRC 0x59), starts the crypto
provider and configures the roles.

`test_root_cert.pem` is the **TEST-ONLY** root of TestLab's
`core/examples/authentication/pki/` (made by TestLab `tools/make_test_pki.py`).
Treat its private key as public: assume any build that trusts this root accepts
a certificate anyone can sign. Use it on CI and development boards only, like the
0x27 placeholder keys. A product's root comes from the integrator's own PEM.

`pki/` holds the tester side of the same test PKI, byte for byte TestLab's: tester certificates (calibration,
viewer, no role, one signed by another root), the tester key and a wrong key. **TEST-ONLY private keys, public on
purpose**, so that `scripts/e2e_authentication.py` can run in this repository's CI. The root's private key is not
here. Never trust this root on a product.

| role (certificate) | equivalent 0x27 level |
|---|---|
| `calibration` | 0x01 |
| `viewer` | 0x03 |

Role OID: `2.25.312377264427627816602938339680700398068`.

## End to end

`scripts/e2e_authentication.py <zephyr.exe> --transport both|can|doip` runs the cases of TestLab's authentication
campaign against a native_sim build with `auth.conf`, over a vcan and the DoIP TAP; the usage and the namespace
setup are in `scripts/smoke_dual_transport_ecu.py`. CI runs it on `dual_transport_ecu` (CAN and DoIP) and
`basic_ecu_doip`. It shows the behaviour on the simulator, not on a board.
