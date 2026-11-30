# TEST-ONLY keys — never trust these on a real ECU

These P-256 keys exist so the SID 0x29 tests (EDS#52) have a root, a tester
and a second root to sign with. Their private halves are published here, so
anyone can sign a certificate that a build trusting `root_pub.pem` accepts.
They play the same role as the 0x27 placeholder keys: fine for CI and a
development board, never for a product. A product's root key comes from the
integrator's own PEM through `cmake/eds_auth_root_key.cmake`.

| file | what |
|---|---|
| `root_key.pem`, `root_pub.pem` | the test root; signs `valid/*` except `tester_other_root` |
| `other_root_key.pem` | a second root; signs `valid/tester_other_root.der` |
| `tester_key.pem` | the tester's key, in every test certificate (A3's proof of ownership will sign with it) |
| `p384_key.pem` | a P-384 key, for the "wrong curve" cases |

Regenerate everything with `python3 tests/auth_cert/gen_cert_fixtures.py`
(keys are kept if present; certificates and signatures are rebuilt).
