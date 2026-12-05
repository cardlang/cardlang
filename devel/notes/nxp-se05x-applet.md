# NXP's SE05x IoT applet: its APDU interface, and whether CardLang could offer it

Written 2026-12-05, to help decide what else goes into the device vault (`examples/device-vault`). It answers two questions: what the interface of the IoT applet on NXP's EdgeLock SE05x secure elements covers, and whether a CardLang applet may implement the same interface.

**This is not legal advice.** Part 2 separates what the documents say (marked **Fact**) from my reading of them (marked **Reading**), and ends with the points a lawyer should check.

## Sources

| Ref | Document | Access |
|---|---|---|
| [AN12413] | NXP, *SE050 APDU Specification*, AN12413, Rev. 2.12, 24 March 2021, 138 pages. <https://www.nxp.com/docs/en/application-note/AN12413.pdf> | Public, no login. Covers applet versions 3.1.0, 3.1.1 and 3.6.0 |
| [AN12543] | NXP, *SE05x IoT applet APDU Specification*, AN12543, Rev. 4.5, 27 March 2024. Listed on <https://www.nxp.com/products/SE051> | Tagged "Account Required". The download link (`/webapp/Download?colCode=AN12543`) redirects to NXP's login. **Not read** |
| [SE051 page] | NXP product page for the SE051, documentation list. <https://www.nxp.com/products/SE051> | Public. Also lists, behind an account: AN12730 *SE051 User Guidelines*, UM11225 *SE05x T=1 over I2C*, AN13030 *Plug & Trust Middleware Documentation*, AN13015 *PERSO applet*, the errata. Public: AN13014 (*Moving from SE050 to SE051*), AN12907 (*Secure update of the SE051 IoT applet*), AN12973 (*SE051 configurations*), AN13013, the data sheet |
| [nano] | NXP, *Plug & Trust nano package*, <https://github.com/NXPPlugNTrust/nano-package>. `lib/apdu/se05x_types.h` and `lib/apdu/se05x_APDU_impl.c` encode the commands on the host side | Public. Header: "Copyright 2021,2022,2024,2026 NXP", "SPDX-License-Identifier: Apache-2.0" |
| [Google] | *Google LLC v. Oracle America, Inc.*, 593 U.S. 1 (2021) | Public |
| [SAS] | CJEU, *SAS Institute Inc. v World Programming Ltd*, C‑406/10, 2 May 2012 | Public |
| [Dir] | Directive 2009/24/EC on the legal protection of computer programs, Art. 1(2), Art. 6, recitals 10–11 | Public |

Only [AN12413] was read in full. The current applet (version 7.x on SE050E, SE051 and later parts) is specified in [AN12543], which I did not read, because it needs an NXP account. What follows about the interface is therefore the applet 3.x interface. I have not checked how far 7.x differs; [nano], which targets current parts, is the public evidence of what 7.x looks like on the wire.

## 1. What the interface covers

### Platform

- A Java Card applet on JCOP 4.7, in a security domain NXP controls, with mandated DAP, so "only signed applets can be loaded" ([AN12413] §2.1). Instance AID `A0000003965453000000010300000000`; `A000000396` is NXP's registered application provider identifier.
- The host talks ISO 7816-4 APDUs over I²C (T=1 over I²C, [UM11225]); the SE050 also has a contactless interface and can be an I²C master to a sensor.
- APDU buffer 894 bytes, so at most 889 bytes of payload without secure messaging. Extended-length APDUs are accepted.

### Object model ([AN12413] §3.2)

Everything is a **Secure Object** with a 4-byte identifier. The classes:

| Class | What it is |
|---|---|
| ECKey | key pair, private or public key, on one of the supported curves (NIST P-192 to P-521, Brainpool, secp k1 curves, Ed25519, X25519, BN-P256 for ECDAA) |
| RSAKey | raw or CRT, 512 to 4096 bits |
| AESKey, DESKey, HMACKey | symmetric keys |
| BinaryFile | 1 to 0x7FFF bytes, zero-initialised |
| Counter | monotonic, 1 to 8 bytes; can only be incremented or set higher |
| PCR | 32-byte SHA-256 register, created with an initial value and extended; can be required by a policy (a measured-boot check) |
| UserID | 4 to 16 bytes, only as an authentication object |

**Attributes** (Table 3): identifier, class, an authentication-object flag, a failed-attempts counter and its maximum, the identifier of the owner (the authentication object of the session that created it), the policy, and the **origin** (external, generated inside, or provisioned by NXP). Only the attempt counter and the origin change after creation.

**Transient objects** exist persistently but their content is cleared on deselect, and only the user who created them can use them. Transient keys can be **exported and re-imported** as a blob encrypted and MACed with an internal AES-256 key and a CMAC key (§3.2.8), into the same identifier only.

**Reserved identifiers** (§3.2.5) carry the platform's own credentials: the transport-lock key, the device's ECKey-session key pair, a key for external import, the feature-configuration key (NXP's), the factory-reset key, the device unique ID (a read-only file), the platform-SCP key, I²C-master access and the attack counter.

**Crypto Objects** (§3.3) are 2-byte-identified contexts for multi-part digest, cipher and MAC operations (Init/Update/Final).

### Policies ([AN12413] §3.7, §4.3.34, §6.1)

An object carries a **policy set** fixed at creation: a list of policies, each naming an authentication object (or `00000000` for "everyone else") and a 4-byte access-rule bitmap with optional extensions. The rules are: allow sign, verify, encrypt, decrypt, key agreement, KDF, wrap, read, write, generate, delete, attestation, import/export, DESFire authentication and session-key dumping; require secure messaging; require a PCR value (an extension carries the PCR identifier and the expected value); forbid all. Policies are validated against the object class (a symmetric key can't be readable). Without a policy, defaults apply (everything except attestation, SM, PCR and forbid-all). Authentication objects take a restricted set and a maximum-attempts count.

A **session policy** (1–6 bytes) limits a session's lifetime in APDUs or time and whether it may be refreshed.

### Commands ([AN12413] §4)

**Structure.** CLA `80` (plain) or `84` (secure messaging), nothing else. INS has a 5-bit instruction (`01` write, `02` read, `03` crypto, `04` management, `05` process session command, `06` import external) and three flag bits: transient, authentication object, attest. P1 selects the object or key type, P2 the operation. Payloads are TLVs with one-byte tags (`TAG_1`, `TAG_2`, …, `TAG_POLICY`, `TAG_SESSION_ID`, …) in a fixed order, lengths up to `82 xx xx`. Status words are ISO's: `9000`, `6985`, `6982`, `6A80`, `6984`, `6986`.

**The command groups** (about 90 commands):

- **Sessions:** CreateSession, ExchangeSessionData, ProcessSessionCmd, RefreshSession, CloseSession, VerifySessionUserID, SCPInitializeUpdate/SCPExternalAuthenticate, ECKeySessionGetECKAPublicKey/ECKeySessionInternalAuthenticate.
- **Module management:** SetLockState (transport lock), SetPlatformSCPRequest, SetAppletFeatures (a 16-bit feature bitmap, owned by NXP), GetVersion, GetTimestamp, GetFreeMemory, GetRandom, DeleteAll (factory reset; keeps NXP-provisioned objects).
- **Secure objects:** WriteECKey, WriteRSAKey, WriteSymmKey, WriteBinary, WriteUserID, WriteCounter, WritePCR (write creates or updates; a key written without a value is generated inside), ImportObject, ImportExternalObject, ReadObject (optionally with attestation), ExportObject, ReadType, ReadSize, ReadIDList, CheckObjectExists, DeleteSecureObject.
- **Curves:** CreateECCurve, SetECCurveParam, GetECCurveID, ReadECCurveList, DeleteECCurve; **crypto objects:** Create, ReadList, Delete.
- **EC:** ECDSASign/Verify (the host hashes; the signature is DER), EdDSASign/Verify, ECDAASign, ECDHGenerateSharedSecret. **RSA:** Sign, Verify, Encrypt, Decrypt.
- **Symmetric:** CipherInit/Update/Final/OneShot (AES ECB/CBC/CTR, DES), MACInit/Update/Final/OneShot (CMAC, HMAC), DigestInit/Update/Final/OneShot.
- **KDF:** HKDF, PBKDF2. **TLS:** TLSGenerateRandom, TLSCalculatePreMasterSecret, TLSPerformPRF (PSK and ECDHE handshakes, keeping the premaster secret inside).
- **Special:** MIFARE DESFire key diversification and authentication (NXP's own card protocol), I2CM_ExecuteCommandSet (the SE as I²C master to a sensor, with attested reads).

### Sessions and secure messaging ([AN12413] §3.5–3.6)

- **Session-less access** is the default: any command, no authentication, unless a policy says otherwise.
- **Applet sessions**, at most two at once, opened only from session-less access: CreateSession with an authentication object returns an 8-byte session ID, authentication follows, then every command is wrapped in ProcessSessionCmd. Three kinds:
  - **UserID**: the host presents a stored value. No secure messaging. Meant for a trusted host OS separating its applications.
  - **AESKey**: GlobalPlatform SCP03 (INITIALIZE UPDATE, EXTERNAL AUTHENTICATE) with one AES-128 key as master for all three session keys.
  - **ECKey**: the host sends an ephemeral P-256 key signed by its authentication key; the applet derives an SCP03-style master key from ECDH, a random and the parameters (SHA-256), then the three session keys with GP's CMAC derivation, and returns a receipt.
- **Platform SCP03**, separately, is the card manager's own channel between host and chip, against local bus attacks. It can be made mandatory.
- Security levels follow GlobalPlatform (C-MAC, C-DEC, R-MAC, R-ENC).
- **Lifecycle:** Active, or Inactive (transport lock), where only GetVersion, the unique ID, GetRandom and CreateSession work; unlocking needs the transport key.

### Attestation

ReadObject with the attest flag returns the object (or a public key's value, or attributes), plus a 12-byte relative timestamp, the caller's 16-byte freshness, the chip's unique ID, and a signature by an attestation key that carries the attestation policy. NXP provisions attestation keys and certificates at the factory.

### Compared with the device vault

| | Device vault now | SE05x IoT applet |
|---|---|---|
| Messages | a command byte and a CBOR map (CTAP style), over the raw binding | ISO 7816-4 APDUs, TLVs with one-byte tags |
| Keys | three fixed: device key (P-256), seal key (AES-256), backend key | any number of objects, created, generated, imported, deleted by the host; many algorithms and curves |
| Access control | two phases (provisioning, then locked for good); the caller is trusted | per-object policies naming authentication objects, sessions, PCR conditions |
| Secure channel | none: the caller is the firmware next door | UserID, SCP03 and ECKey sessions, platform SCP03 |
| Counters | eight `u32`, only up | any number, 1–8 bytes, only up |
| Data at rest outside the vault | sealed blobs (AES-GCM, tied to a counter, so retirable) | export/import of transient objects (AES-CBC + CMAC), no rollback binding |
| Attestation | a signature over a label, the nonce and the signature count | attested reads of any object, with a timestamp and the chip ID |
| Signed commands | yes, with a sequence number | no equivalent |
| Measured boot | no | PCRs, policies that require a PCR value |
| Factory reset, unlock | deliberately absent | DeleteAll and a transport lock, each with its own credential |

**Reading.** The two are the same kind of product, a key store the host uses but cannot read, but at different sizes. The vault is a fixed, opinionated service; the SE05x applet is a general object store with a policy language, closer to a PKCS#11 token. Offering the SE05x interface would make the vault a different applet: it would need a TLV/APDU front end (the raw binding would carry it, the Base Profile has the crypto for the P-256/AES/HMAC/SHA-2 subset), dynamic object storage with 4-byte identifiers, the policy evaluator, sessions with SCP03 secure messaging, and attestation. RSA, DES, ECDAA, Ed25519/X25519 beyond what the platform offers, DESFire, the I²C master and NXP's feature and provisioning objects would be left out or answer "not supported", as the applet itself does when a feature is configured off.

What looks worth taking into the vault on its own merits, without the wire format: monotonic counters of chosen widths, PCRs with policies that require a PCR value, attested reads of a public key or counter (timestamp, freshness, device ID), and perhaps per-command policies on keys. A compatible subset (the session-less commands for EC keys, binary files, counters, random, ECDSA, ECDH, HKDF, digests) would let NXP's Plug & Trust middleware, and the libraries built on it (mbedTLS alt, OpenSSL provider, PKCS#11), talk to a CardLang enclave unchanged. That interoperability is the real gain, and would be a separate example applet rather than the device vault.

## 2. Would implementing the same interface be legal?

### What the documents say

- **Fact. Copyright.** Every page of [AN12413] says "© NXP B.V. 2021. All rights reserved." and "All information provided in this document is subject to legal disclaimers."
- **Fact. No licence granted.** §11.2, "No offer to sell or license": nothing in the document is to be construed as "the grant, conveyance or implication of any license under any copyrights, patents or other industrial or intellectual property rights."
- **Fact. No use restriction either.** The legal section (§11, pages 131–132) has the usual NXP disclaimers (warranty, right to make changes, suitability, applications, export control, security). It contains no terms of use, no prohibition on implementing the interface, no confidentiality marking, and names no patents.
- **Fact. Trademarks.** §11.3: "JCOP", "NXP" and "EdgeLock" are trademarks of NXP B.V.; other names belong to their owners. MIFARE and DESFire, which the document uses, are also NXP marks.
- **Fact. Distribution.** [AN12413] (applet 3.x) is public. [AN12543] (the current SE05x applet) and the user guidelines need an NXP account. I did not log in and have not seen the account terms or any terms shown at download, so I don't know whether they include confidentiality or use restrictions.
- **Fact. Host code.** NXP publishes the host side of the interface under Apache-2.0 in [nano]: the command encodings for the current applet are in `lib/apdu/se05x_types.h` and `se05x_APDU_impl.c`.
- **Fact. Standards it builds on.** ISO/IEC 7816-4 APDUs and TLVs, GlobalPlatform SCP03 for AESKey sessions and the platform channel. These have their own owners and terms.
- **Fact. The law.**
  - EU: under [Dir] Art. 1(2) the ideas and principles underlying a program, "including those which underlie its interfaces", are not protected by copyright; Art. 6 allows decompilation for interoperability. In [SAS] the CJEU held that a program's functionality, its programming language and its data file formats are not protected as such, but that a manual is protected as a literary work, so copying its expression (as opposed to using it) can infringe.
  - US: in [Google] the Supreme Court held that Google's reuse of the Java SE API's declaring code to build a new implementation was fair use. It assumed, without deciding, that the API was copyrightable.

### Reading

- **Copyright on the interface.** Implementing a command set (INS/P1/P2 values, tag numbers, status words, object and policy encodings) from a public specification, with our own code and our own documentation, is the case EU law addresses directly in our favour (an interface's ideas and principles, a data format), and the US case most like it (Google) was decided as fair use. I see no copyright obstacle to an applet that **speaks** the interface, provided we don't copy NXP's text, tables or figures into our documentation, and write our own description. Short identifiers and numeric codes are not expression worth protecting; prose and tables are.
- **Using NXP's Apache-2.0 host code** as a reference, or even copying constants from `se05x_types.h`, is permitted by that licence (keeping its notice). It also shows that NXP itself publishes the wire format openly.
- **The account-only specification** is the main risk. If [AN12543] was obtained under terms that restrict use (confidentiality, "for use with NXP products only"), building from it could be a breach of contract, whatever copyright law says. Building only from public sources (AN12413, the Apache-2.0 code, observed behaviour) avoids that. Anyone on the project who has accepted NXP's terms should check them before contributing.
- **Patents.** NXP names none, and its disclaimer grants none. The general mechanisms (SCP03, ECDH-based key establishment, policies, attestation) are published standards or widely known; the ECKey session and the PCR/policy combination are NXP's own designs, and I don't know whether NXP holds patents on them. Apache-2.0's patent grant covers only what is embodied in NXP's contributed host code, not an applet. This needs a search.
- **Trademarks.** We may say truthfully that an applet is compatible with the SE05x APDU interface (nominative use), but must not call it "EdgeLock", suggest it is NXP's or endorsed by NXP, or use NXP's logos. MIFARE DESFire support is best left out altogether.
- **The AID.** NXP's `A000000396…` AID is its registered identifier. Using it in our applet would let unchanged middleware select us, but it presents our applet under NXP's registered identity; that is worth avoiding, or at least checking. Middleware that takes the AID as a parameter wouldn't need it.
- **Attestation and provisioning.** We cannot (and shouldn't try to) reproduce NXP's provisioned keys, certificates, or the feature object NXP owns. A compatible applet would attest with its own keys, and verifiers would see a non-NXP certificate chain, as they should.
- **GlobalPlatform SCP03.** The specification is published by GlobalPlatform under its own licence terms, which should be checked too.

### Points for a lawyer to check

1. Whether implementing the published SE05x command interface, with our own code and our own documentation, infringes NXP's copyright in the jurisdictions where CardLang is developed and distributed (EU Software Directive Art. 1(2) and [SAS]; US [Google] and the open question of API copyrightability).
2. The terms of NXP's account registration and of the download of AN12543 and the other "Account Required" documents: confidentiality, permitted use, and whether anyone on the project has accepted them.
3. A patent search for NXP (and others) on the ECKey session protocol, the policy and PCR mechanism, attested reads, and the secure-object export format.
4. How much of NXP's specification may be described in our documentation (names, numbers, structure), and what must be rewritten.
5. Trademark use: wording such as "compatible with the NXP SE05x APDU interface", and avoiding JCOP, EdgeLock, MIFARE and DESFire beyond that.
6. Whether using NXP's registered AID (RID `A000000396`) in a third-party applet is acceptable, or whether we should register our own RID or use a proprietary AID.
7. The terms of GlobalPlatform's SCP03 specification for an implementation, and of ISO/IEC 7816-4.
8. Export control: NXP flags its document and products; a crypto applet shipped as source may have its own export obligations.
9. The Apache-2.0 obligations if we copy constants or code from NXP's Plug & Trust packages.
