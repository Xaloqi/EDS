# SID 0x29 example glue (EDS#52)

`example_auth.c` turns SID 0x29 Authentication on in an example built with
`-DEXTRA_CONF_FILE=auth.conf`: it registers the board's entropy driver as the
RNG (0x29 refuses every challenge without one, NRC 0x59), starts the crypto
provider and configures the roles.

`test_root_cert.pem` is the **TEST-ONLY** root of TestLab's
`core/examples/authentication/pki/` (made by TestLab `tools/make_test_pki.py`).
Its private key is published: any build that trusts this root accepts a
certificate anyone can sign. Use it on CI and development boards only, like the
0x27 placeholder keys. A product's root comes from the integrator's own PEM.

| role (certificate) | equivalent 0x27 level |
|---|---|
| `calibration` | 0x01 |
| `viewer` | 0x03 |

Role OID: `2.25.312377264427627816602938339680700398068`.
