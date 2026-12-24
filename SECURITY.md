# Security Policy

## Supported versions

| Version | Security fixes |
|---|---|
| 1.37.x (current) | ✅ Yes |
| older | ❌ No — please upgrade |

Only the current minor release receives security fixes. A fix goes on `main` and ships
in the next EDS release, for every Zephyr version that release is built on; there are no
per-version branches and no backports to older EDS releases. Pre-release and modified
versions are not supported. Update to the latest tagged release before reporting.

### How long a Zephyr version is covered

Every EDS release is built and gated on the Zephyr LTS that `west.yml` pins: today
**Zephyr v3.7** (v3.7-branch commit `f59f0907367`, after `v3.7.2`; see below). Zephyr supports v3.7 as an LTS until 2029-07-27 by its own
[release plan](https://github.com/zephyrproject-rtos/zephyr/wiki/Release-Management).
While v3.7 is the pin, every EDS release, and so every security fix, is built and tested
on it.

When EDS adopts the next Zephyr LTS (planned upstream as v4.6, April 2027), it becomes a
second gated version first and the pin moves no earlier than one EDS release later. The
old LTS stays a gated version for at least 12 months after the pin moves, and never past
Zephyr's own end of support for that LTS: if Zephyr's support ends sooner than 12 months
after the move, coverage ends with it. The end of a Zephyr version's coverage is
announced in the CHANGELOG at least one EDS release ahead.

These notices are in the CHANGELOG and the release notes on GitHub only; they are not sent
to customers one by one. To see them, watch the repository's releases.

The boards that need Zephyr 4.4 or later (the NXP S32K344 on the MR-CANHUBK3, ARDEP) are
covered on the version their CI job builds on. A Zephyr version no EDS CI job builds on
is not covered.

The pin is a point release of the LTS, not always its latest one, or, when a fix is only
on the LTS branch, a commit of that branch. When an upstream advisory that affects EDS is
fixed in a point release of the pinned LTS, the next EDS release moves the pin to that
point release. When the fix is on the LTS branch (`v3.7-branch`) and in no point release
yet, the next EDS release pins a branch commit that contains it, and the CHANGELOG names
that commit and each backport it is pinned for. The pin returns to a point release with
the first one that has those fixes.

---

## Reporting a vulnerability

**Do not open a public GitHub issue for security vulnerabilities.**

EDS is an automotive diagnostics stack intended for deployment in ECU firmware.
A vulnerability in the UDS security access implementation, ISO-TP transport layer,
or ASIL-B-oriented safety wrappers could affect vehicle systems. Responsible disclosure
matters here more than in most software projects.

### How to report

Email **contact@xaloqi.com** with:

- Which component is affected — e.g. `core/uds_security.c`, `transport/isotp.c`,
  `tools/codegen.py`, or a specific generated template
- A description of the vulnerability and what an attacker could achieve
- Steps to reproduce, or a minimal proof-of-concept if you have one
- Your CVSS v3 severity estimate if possible
- Whether you have a proposed fix or patch

If the report is sensitive, use the
[GitHub Security Advisory](https://github.com/Xaloqi/EDS/security/advisories/new)
to keep the report private — this is the preferred channel for sensitive reports.

### Response timeline

| Action | Timeframe |
|---|---|
| Acknowledgement | Within 5 business days |
| Initial severity assessment | Within 10 business days |
| Fix or mitigation plan communicated to reporter | Within 15 business days |
| Patch released — critical or high severity | Within 30 days of confirmed report |
| Patch released — medium or low severity | Next scheduled release |
| Coordinated public disclosure | After patch ships, or 90 days from report |

Business days are Monday to Friday, excluding public holidays observed nationwide in
Germany. A timeframe is counted from the day the report reaches us, unless its row says
otherwise; the 30-day and 90-day rows are calendar days.

We follow coordinated disclosure. We will notify you before any public statement
and credit you in the release notes unless you prefer to remain anonymous.

### Severity and CVE IDs

We rate a confirmed vulnerability with CVSS v3.1 against a default configuration of the
affected example, and say in the advisory which configurations change the rating.
Every confirmed vulnerability gets a GitHub Security Advisory on this repository. For
**Medium and above** (a CVSS base score of 4.0 or higher) we request a CVE ID for it through GitHub,
which is a CVE Numbering Authority; a Low one is published as an advisory without a CVE.
If you have already requested a CVE yourself, tell us its ID so that we do not request a
second one.

### How an advisory is released

1. The fix is developed in the advisory's private fork. The fork has no CI, so the Zephyr,
   FreeRTOS and reference ECU builds are run on the fork's head before it is merged.
2. The fix is merged, `main` CI is green, and the release gate runs on the merged `main`.
3. The release is tagged. Its notes copy the CHANGELOG and so name the advisory.
4. The advisory is published right after the tag, with the affected and the fixed versions,
   and the reporter is told the same day.

Integrators hear of a vulnerability when its advisory is published: watch the repository's
security advisories and releases on GitHub. Xaloqi does not give advance notice of an
unpublished vulnerability to any integrator; the fix and the advisory come out together.

### Advisories in the projects EDS builds on

EDS builds on Zephyr, MCUboot (the `safeboot` examples) and Mbed TLS (the optional SID
0x29 crypto provider). We watch the advisories these three projects publish. Each new one
gets a written assessment: whether the affected code is in an EDS reference build, and
whether the version EDS pins is in the affected range. When it affects EDS, the assessment
becomes an EDS issue or advisory, it is handled on the timeline above, and the release that
fixes it, or moves the pin to the fixed upstream version, says so in its notes. Report a
vulnerability that is in one of these projects alone to that project (see Scope).

---

## Scope

**In scope:**

| Component | What to look for |
|---|---|
| `core/uds_security.c` | Seed/key state machine, lockout bypass, session escalation |
| `core/uds_security_algo.c` + `uds_aes_cmac.c` | AES-128-CMAC correctness, timing side-channels, key placeholder gate |
| `core/uds_services/service_0x29.c`, `core/eds_auth_cert.c`, `core/eds_auth_crypto.c` | Authentication bypass, a certificate outside the profile accepted, proof replay, state leaking between sources |
| `platform/uds_mcuboot_image_policy.c` | An image accepted for download that the policy should refuse |
| `transport/doip/` | Malformed DoIP frames, a live tester displaced, the single slot held by a silent one |
| `core/uds_safety.c` | 5-step ASIL-B-oriented chain bypass, safety self-test defeat |
| `transport/isotp.c` | Buffer overflow via malformed ISO-TP frames, state machine confusion |
| `tools/codegen.py` | Generated code that weakens security or safety invariants |
| Generated code in `generated/` | Defects traceable to a generator template |

**Out of scope:**

- Vulnerabilities in Zephyr RTOS itself → report to the [Zephyr security team](https://www.zephyrproject.org/security/)
- Vulnerabilities in third-party dependencies → report to the respective upstream project
- Issues requiring physical ECU access with no remote exploit path
- Theoretical attacks with no practical reproduce path against a default configuration

---

## Security architecture notes

**AES-128-CMAC:** SecurityAccess (UDS 0x27) uses AES-128-CMAC per RFC 4493 with an
8-byte seed embedding a TRNG nonce and a per-session sequence counter. The implementation
in `core/uds_aes_cmac.c` is table-free and cache-timing resistant. Key material is
scrubbed from stack memory after use.

The key *response* sent back to the ECU is truncated to 4 bytes (the seed stays the full
8 bytes). This is conventional for UDS SecurityAccess — ISO 14229-1 does not mandate a
key length, and 2–4 byte responses are standard in production stacks. Two attacker
models follow from this, with different actual strengths, and they should not be
conflated:

- *Guessing a valid response online* (sending seed/key attempts to the ECU over the bus)
  is bounded by the 4-byte truncation — a 32-bit search space, not 128-bit. What makes
  this impractical is not AES-128's hardness but attempt-limiting: `UDS_SECURITY_MAX_ATTEMPTS`
  (3) consecutive failed attempts trigger a lockout whose state is persisted to NVM, so
  it survives a power cycle.
- *Deriving the level key* from captured `(seed, key)` pairs without brute-forcing online
  is a separate, much harder problem — this is what the AES-128-CMAC construction
  actually protects against, since CMAC is a secure PRF under the standard AES-128
  hardness assumption.

**Deliberate deviation from ISO 14229-1:2026: a wrong-length key answers 0x35,
not 0x13** (#475). A sendKey carrying one or more key bytes, but not exactly
`UDS_SECURITY_KEY_LEN` (4), is answered NRC 0x35 invalidKey. The standard's
general length handling would give 0x13 incorrectMessageLengthOrInvalidFormat.
EDS keeps 0x35 on purpose, as it has since v1.7.0: the answer is the same as for
a wrong key of the right length. (The length itself is not a secret: it is 4, as
stated here.) The length mismatch is answered
without running the key derivation and comparison, so its timing is *not*
equalised with a real key check; the key length (4) is public in this document,
so the timing reveals nothing secret. It is treated as a failed attempt in every respect:
it consumes the seed, counts toward `UDS_SECURITY_MAX_ATTEMPTS`, and the attempt
that reaches the limit answers 0x36. Keys longer than 255 bytes are included
(#478). A sendKey with *no* key bytes still answers 0x13, since there is no
length to hide. Conformance suites that expect 0x13 for a wrong-length key
should record this as a known deviation.

**Placeholder keys:** The repository ships with placeholder AES-128 keys
(`0x00..0x0F` / `0x10..0x1F`). Two independent gates now reliably stop accidental
deployment of placeholder keys, both derived from a single shared build-mode primitive,
`EDS_BUILD_IS_PRODUCTION` (`core/uds_security_algo.h`, `[SEC-BUILD-MODE-01]`, issue #84):

- **Compile-time gate** (`[SEC-KEY-GATE-01]` / CRIT-4, `core/uds_security_algo.c`):
  a production build (`EDS_BUILD_IS_PRODUCTION == 1`) **refuses to compile** (`#error`)
  unless it selects a run-time key source: `CONFIG_EDS_KEYS_APP`, `CONFIG_EDS_KEYS_OTP`
  (#673) or `CONFIG_EDS_KEYS_HSM` (#686, derivation offloaded through
  `uds_security_algo_set_derive_cb()`). The gate does not read the key bytes. With
  `CONFIG_EDS_KEYS_PLACEHOLDER` (the default), or with no source selected, it fires.
  FreeRTOS has no Kconfig: pass the same name as a compile definition
  (`CONFIG_EDS_KEYS_HSM=1`). With one of the three the runtime guard below is the check;
  an application that does not call the generated init must call
  `uds_security_algo_keys_are_placeholder()` itself.
- **Runtime guard** in the generated init sequence (Step 7.1): refuses to start
  (`UDS_STATUS_ERR_CONDITIONS_NOT_MET`) if `uds_security_algo_keys_are_placeholder()`
  reports that a placeholder key would be used in a production build: a level without
  `set_level_key()` and no application derivation callback registered. A registered
  callback satisfies this check; what the callback does is the integrator's to verify.

**Where production keys come from.** One of four sources, chosen at build time
(`CONFIG_EDS_KEYS_*`; on FreeRTOS the same names as compile definitions or your own code):
the compile-time placeholders (development only), your function
(`CONFIG_EDS_KEYS_APP`), OTP fuses (`CONFIG_EDS_KEYS_OTP`, Zephyr 4.4 or newer; tested against
Zephyr's OTP emulator, not run against real fuses) or a derivation callback in your HSM
(`CONFIG_EDS_KEYS_HSM`). Editing the key array in `core/uds_security_algo.c` is not a source:
a production build made that way refuses to start (#687). The Zephyr details are in
[`examples/safeboot_ecu`](examples/safeboot_ecu/README.md#securityaccess-keys-where-they-come-from-56).

**Zephyr**: set `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=n` in your production `prj.conf` to
declare a production build (unchanged from before this fix — what changed is that this
now actually works: previously, Zephyr's generated `autoconf.h` OMITS the Kconfig
symbol entirely for `n` rather than emitting `0`, which meant both gates silently did
nothing in exactly this configuration — see issue #84).

**FreeRTOS** (new, issue #84): FreeRTOS has no Kconfig of its own. Every FreeRTOS
example's `CMakeLists.txt` now exposes `-DEDS_PLACEHOLDER_KEYS_ONLY=<ON|OFF>` (default
`ON`, i.e. development). Set `-DEDS_PLACEHOLDER_KEYS_ONLY=OFF` to declare a production
FreeRTOS build. Before this fix, no FreeRTOS build — development or production — ever
defined `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY` at all, so both gates were silently inert
on every FreeRTOS build, including CI. See `docs/SECURITY_NOTICE.md` for entropy
requirements. The full OEM key injection procedure is included with the Professional
tier.

**TRNG:** Seed generation quality depends on the platform's hardware entropy source.
Production deployments must supply a TRNG-backed callback via
`uds_security_algo_set_rng_cb()`. Behaviour on loss of entropy is now **fail-closed
in production, and unchanged in development/CI** — see `[SEC-TRNG-FAILCLOSED-01]` in
`core/uds_security_algo.c`. `ALGO_ENTROPY_FAIL_CLOSED` is a plain alias for
`EDS_BUILD_IS_PRODUCTION` (`[SEC-BUILD-MODE-01]`, issue #84) — the same shared
build-mode primitive the placeholder-key gates above now use, so this and the
placeholder-key protection can no longer drift apart the way they did before #84:

- **Development/CI builds** (Zephyr with `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=y`,
  FreeRTOS with `-DEDS_PLACEHOLDER_KEYS_ONLY=ON` — the default on both, or a host
  unit-test build): if no TRNG is registered, or a registered TRNG callback fails at
  runtime, the stack falls back to a 16-bit software LFSR and logs a fault count. This
  is unchanged legacy behaviour, intentional for CI and simulator builds only.
- **Production builds** (Zephyr with `CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY=n`, or
  FreeRTOS with `-DEDS_PLACEHOLDER_KEYS_ONLY=OFF`): the LFSR is never used to satisfy a
  seed request. If no TRNG is registered, or the registered TRNG callback fails,
  `SecurityAccess` seed generation is refused (`UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE`,
  surfaced to the tester as NRC 0x24) instead of silently degrading to a predictable
  seed. The fault is recorded in the `uds_safety` platform-violations counter either
  way; the two cases are distinguished by `last_violation_code`
  (`UDS_STATUS_ERR_PLATFORM` for the dev-mode soft fallback vs.
  `UDS_STATUS_ERR_SEC_SEED_UNAVAILABLE` for the production hard refusal).

**Retroactive fix (issue #84):** before this fix, no FreeRTOS build ever defined
`CONFIG_DIAG_PLACEHOLDER_KEYS_ONLY`, so `ALGO_ENTROPY_FAIL_CLOSED` always fell through
to its own fail-closed default on FreeRTOS — a real FreeRTOS deployment with no TRNG
registered has always gotten the production hard refusal, with **no supported way to
opt into the development LFSR fallback**. This was a latent, CI-invisible gap in the
already-merged TRNG fail-closed fix (PR #85): the `freertos-qemu` CI job is build-only
(compiles, links, checks the ELF exists) and never exercises a live SecurityAccess
request, so the gap never surfaced there. `-DEDS_PLACEHOLDER_KEYS_ONLY=ON` (the new
FreeRTOS CMake default) now gives FreeRTOS the same supported development opt-in
Zephyr's Kconfig always had.

**SID 0x29 crypto provider (EDS#52 A1):**
`core/eds_auth_crypto.c` dispatches ECDSA-P256 verification, SHA-256 and challenge
randomness to a provider the integrator registers (`eds_auth_crypto_ops_t`). EDS ships
two bindings over mbedTLS 3.6's PSA Crypto API with the p256-m driver: Zephyr
(`CONFIG_EDS_AUTH_CRYPTO_PSA`) and a FreeRTOS reference. What was checked, and what
was not:

- Verification is checked against all 15 NIST CAVP SigVer vectors for P-256/SHA-256
  (3 valid; 12 with a changed message, R, S or key), plus malformed signatures
  (r or s zero or equal to the group order) and keys (compressed, off the curve), on
  the host and on Zephyr native_sim.
- **The challenge fails closed in every build.** With no RNG callback registered, or a
  failing one, `eds_auth_crypto_challenge()` refuses — even in a development build,
  where 0x27 falls back to its LFSR. A predictable challenge lets a tester have it
  signed in advance or replay a recorded proof. `CONFIG_EDS_AUTH_DEV_LFSR_CHALLENGE`
  allows the LFSR for bring-up on a board with no RNG; it is a compile error in a
  production build. On Zephyr v3.7 (v3.7.0 to the pinned v3.7-branch commit) the FRDM-MCXN947 has no hardware RNG (#670), so
  0x29 challenges are refused there; the NUCLEO-H753ZI has one.
- **Memory.** mbedTLS 3.6 (3.6.7 at the pinned v3.7-branch commit; 3.6.0 at v3.7.0) takes every
  imported key from `mbedtls_calloc()` (static key slots, an option since 3.6.3, are not
  enabled). The bindings give mbedTLS its own fixed static arena (512 bytes
  by default); one verify takes one 68-byte block from it and returns it before the
  verify ends. This is asserted after every verify in the tests. EDS code does not
  allocate and the C library heap is not used.
- The FreeRTOS reference binding is built and tested on the host only; it has not run on
  a FreeRTOS target.
- Cost on `basic_ecu` with the option on (Zephyr v3.7.0, Zephyr SDK 0.16.8, newlib): 11.2 KB
  flash and 1.4 KB RAM on the NUCLEO-H753ZI, 7.4 KB flash and 728 B RAM on the FRDM-MCXN947.
  The CI jobs print the numbers for each change in the job summary.

**SID 0x29 certificate profile (EDS#52, A2):** `core/eds_auth_cert.c`
parses tester certificates in one X.509 profile and refuses everything else: v3, strict DER, at most
1024 bytes, ecdsa-with-SHA256, a P-256 key (uncompressed), the role as one UTF8String of 1 to 32 bytes
in one extension whose OID the integrator chooses. keyUsage must allow digitalSignature,
basicConstraints must not say cA, and any other critical extension is refused. The parser does not
allocate or recurse, and every length is checked against the bytes left in the enclosing element.
It is tested against a corpus of 46 malformed certificates (each refused for its own reason) and
every truncation of a valid one, and fuzzed with libFuzzer under ASan and UBSan (CI runs it for
5 minutes per change). What it does **not** do:

- **Validity dates are not checked.** They are parsed and returned, but the ECU has no trusted
  clock, so an expired tester certificate is still accepted.
- **One level only.** The tester certificate must be signed directly by the root, whose public key
  is compiled into the image (`cmake/eds_auth_root_key.cmake` generates it from a PEM). No
  intermediate CAs, no revocation. When the root is given as a CERTIFICATE PEM, the service (A3)
  compares the tester certificate's issuer with the root's subject, byte for byte; nothing else in
  the names is interpreted.
- Changing the root key means building a new image.

**SID 0x29 Authentication service (EDS#52, A3; opt-in, `CONFIG_EDS_AUTH`):** APCE unidirectional
(PKI certificate exchange, ECDSA P-256), sub-functions 0x00, 0x01, 0x03 and 0x08, checked against
ISO 14229-1:2026 clause 9.6 by the founder (values and NRCs). What it does and does not do:

- The proof of ownership is a raw ECDSA-P256 signature over SHA-256(challengeServer ||
  challengeClient) with the key in the tester certificate. Each 32-byte server challenge is used
  once: a second proof for it, or a proof for an earlier challenge, is refused.
- A role grants the 0x27 level it maps to, for the requests of the source that authenticated
  only (CAN and DoIP have separate states). It ends on deAuthenticate, after
  `CONFIG_EDS_AUTH_TIMEOUT_MS` (5 s) without a request from that source, on ECUReset and on
  that source's disconnect. **It survives a return to the default session**, which re-locks 0x27.
- Refused certificates and proofs count in the 0x27 failed-attempt counter and lockout, persisted
  as for 0x27, so 0x29 gives no extra guesses.
- Not in v1: bidirectional authentication, transmitCertificate, challenge-response without
  certificates, session keys or secured communication, revocation, certificate dates.
- The example root (`examples/common/auth/test_root_cert.pem`) is TEST-ONLY: its private key is
  published in TestLab. A build that trusts it accepts certificates anyone can sign.
- Builds without `CONFIG_EDS_AUTH` are byte-identical to builds before this change.
- **It needs a hardware RNG in every build**, development included: without one every challenge is
  refused with NRC 0x59. Of the Zephyr example boards on v3.7 (v3.7.0 to the pinned v3.7-branch commit), the NUCLEO-H743ZI/H753ZI have one;
  the FRDM-MCXN947 and the MR-CANHUBK3 do not ([per board](docs/SECURITY_NOTICE.md#entropy-per-board-zephyr-examples)).
- **A signature check takes long on a microcontroller:** about 225 ms per check on a Cortex-M7 at
  480 MHz. The Zephyr provider therefore verifies on its own low-priority thread
  (`CONFIG_EDS_AUTH_VERIFY_THREAD`, default y): 0x01 and 0x03 answer 0x78 and then the result, and
  the diagnostic thread goes on running (#708; before that fix one request reset a NUCLEO-H753ZI,
  its 100 ms watchdog expiring). A provider without `verify_start`/`verify_poll`, the FreeRTOS
  reference included, verifies inside the request: only usable where that is shorter than the
  watchdog window and P2server_max.
- Anyone who can send 0x01 can make the ECU spend one verification (a certificate must reach the
  signature check: right format and issuer). Failures count in the lockout.
- Tested on the host, on native_sim, and on one NUCLEO-H753ZI (2026-12-04: TestLab's
  authentication campaign over CAN and over DoIP with the 100 ms watchdog). Other boards: not run.
- How to turn it on: [`docs/INTEGRATION_GUIDE.md`](docs/INTEGRATION_GUIDE.md#authentication).

**Firmware download and boot (`safeboot_ecu`, `safeboot_freertos_ecu` on `nucleo_h743zi`):** both
require an MCUboot-signed image and refuse a lower version (a software check). EDS's own check
during `0x36`/`0x37` is integrity only; authenticity rests on MCUboot's signature check and your
signing key, and a debug probe bypasses both. `safeboot_freertos_ecu` on `qemu_cortex_m4` is
CRC-only. Limits: [Security boundary](examples/safeboot_ecu/README.md#security-boundary-what-this-actually-guarantees-232-319).

**DoIP, one tester at a time:** a second tester that asks for routing activation makes the server
send the current one an alive check; a silent tester is replaced, a live one is kept and the
newcomer gets response code 0x01 (#409). This is availability handling, not access control: DoIP
carries no authentication here, and source addresses are not proof of identity.

**ASIL-B-oriented DID access chain:** The 5-step validation chain is enforced at code generation
time. It cannot be disabled by runtime configuration. Any mechanism that allows DID
access to bypass one or more steps is considered a critical vulnerability.

---

## Acknowledgements

*This section will be updated as reports are received and resolved.*
