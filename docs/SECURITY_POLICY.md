# Security policy and development constraints

Accepted threat model: controlled physical placement, trusted local management, restricted remote connectivity. Physical flash extraction or unauthorized firmware may reveal credentials. Local HTTP itself is plaintext. Do not describe this device as physically tamper-resistant or as providing encrypted HTTP.

Retain AES-256-GCM reversible secret vault with ordinary NVS key, salted PBKDF2-HMAC-SHA256 administrator password hashing (200,000 rounds), protected per-device setup AP, authenticated private management, masked credentials, bounded public map status, restricted WireGuard routes and explicit physical factory reset. Hardware-backed NVS, secure boot, full flash encryption and permanent debug restrictions are deferred. HTTPS is excluded. Do not erase NVS on initialization errors or change partitions/eFuses without explicit approval.

Use unique revocable VPN peers and restricted destination/port policies; isolate receiver Wi-Fi and use trusted management paths. Revoke peer and rotate affected credentials if lost. Setup code retrieval is local UART only; never share its output. No secrets, private IPs, DDNS, receiver coordinates, serial identifiers, raw RF captures or unreviewed logs in Git, CI artifacts, issues or PRs. Keep backups private. Public map intentionally exposes aircraft positions, configured map origin and minimal health; it must never expose private status JSON or configuration. Browser map tiles disclose the viewed region to providers.

## Boot crypto checks

Account creation, password changes and login use 200,000 PBKDF2 rounds. Boot reads the account record without verifying a password. Only the public known-answer test uses two rounds of the same PSA PBKDF2-HMAC-SHA256 implementation, covering the first block and the second-round XOR. It checks all 32 bytes before the randomized AES-256-GCM vault round trip. A backend error or mismatch leaves security unavailable.

The existing `password_kdf_ms` field measures this boot test. It can round down to zero milliseconds. Compare it and `aead_ms` on the physical receiver before reporting a startup improvement. Neither field measures login latency.

## Local coding agent
Use least-privilege workspace access and approvals for external actions. Keep credentials and private files outside the workspace. No production DietPi/UDM administrative access or unattended hardware flashing. Use a test receiver, and require explicit approval for destructive/reset operations, production changes or C6 firmware updates.

See [production acceptance](PRODUCTION_ACCEPTANCE.md) for recovery gates and [third-party ledger](../THIRD_PARTY.md) for source provenance. Review existing Git history and CI artifacts before release; this document is not an assertion that a complete privacy audit has passed.

## PR 31 source review

The physical console remains privileged. A complete printable `+APCODE` line explicitly retrieves the credential. Malformed or overlong lines are discarded through the next terminator. Never collect this response in support logs. Application diagnostics omit SDR strings, rejected coordinates, SSIDs, credentials and endpoint addresses. Vendor messages, boot ROM output and the local console still require manual review. The public map deliberately shares the origin and aircraft positions. Serial mode and diagnostic history are authenticated management data.

Management object handlers bound input before parsing, reject nested objects, arrays, raw or escaped NULs and require complete JSON. Authentication rejects duplicate names. Wi-Fi uses RAM driver storage. AES-GCM protects the upstream password, VPN private key and preshared key, and feedback token. The random setup credential seed and the vault key reside in ordinary NVS. Physical extraction can recover both. Network identifiers, destination settings and receiver configuration are sensitive metadata even when stored outside the vault. Self-test failures leave security unavailable. Only physical reset should erase NVS.

Review covered current project source, configuration, CI artifact paths and managed notices. It does not certify git history, vendor binaries, field logs or network isolation. Do not upload support captures. Use synthetic test data and review build artifacts before distribution.

## Administrator login isolation

A valid-form login reserves one asynchronous HTTP request. HTTPD checks network policy, Host, origin, content, configuration and rate limits before dispatch. Concurrent login and password change requests receive 503 while busy. Worker creation or request-copy exhaustion fails closed without falling back to synchronous login. Invalid credentials still trigger the existing exponential login delay (4, 8, 16, 32, then 64 seconds). Dispatch failure charges a failed attempt on the next authentication admission. HTTPD rechecks access before returning a cookie and rejects a successful result older than 60 seconds. This is a stale-result guard, not a cancellation of the KDF. The worker must retain request ownership until the response callback finishes. If HTTPD stops servicing its control channel the slot stays unavailable.

The worker retains one bounded password copy only through verification and wipes it before response dispatch. Verification snapshots the account under the vault mutex, derives outside it and checks the current salt and digest again before acceptance. Setup and changes remain serialized by HTTPD at reduced priority during account operations. They can still delay other HTTP work. NVS mutations stay under the vault mutex. Successful changes invalidate all sessions. Existing PBKDF2 cost, random salt, vault format, AES-GCM and setup AP behavior are unchanged. Log only boot-relative timings, aggregate counters and task health. Never include authentication material, endpoint identifiers or request bodies.

The [December reliability results](PRODUCTION_ACCEPTANCE.md#pr-31-extended-reliability-acceptance) confirm isolated verification under live load. Login timing does not justify lowering the production work factor. Review of source and synthetic failures does not establish resistance to physical access or replace penetration testing.

Configuration and Wi-Fi startup return NVS initialization failures without erasing the partition. Distinguish the explicit physical factory reset from legacy migration. With no configured account, the existing migration logically clears the old plaintext bench namespace when it opens successfully. Logical deletion cannot sanitize flash. Keep test credentials disposable.

## Incomplete storage and recovery

Never generate a replacement vault key for an existing account. Reject wrong record sizes, unreadable metadata and secret records without an owner before first-claim cleanup. The account and secret formats, physical access assumptions and password work factor stay unchanged. An unavailable station secret cannot select open authentication. An authenticated empty value still can. Snapshot errors stop a save, and failed persistence attempts restoration. Two namespaces cannot provide a single atomic power-loss transaction.

If storage is inconsistent, preserve it and stop provisioning. Record only sanitized status and seek a separately approved recovery plan. Never use physical reset as rollback. Missing or malformed MLAT status remains unknown. Continue to restrict management access and protect serial logs and rollback files.

## Station save recovery

Use a complete pair for authenticated configuration updates. Partial SSID-only or password-only changes are rejected. For an open network use explicit selection and the normal provisioning endpoint. Existing valid records need no migration.

The empty SSID is a durable disabled state. Never connect using a secret alone or infer an open network from a read error. The password must commit before publication. The authenticated password can be empty. A failed publish can leave a fully saved new pair. Hide the SSID again before rolling the secret back. If restoring the password fails, leave the SSID hidden. On a pending NVS removal require reboot and inspection before retry. Do not attempt further writes in the ambiguous generation.

After interruption verify actual station status locally. A saved password indicator alone is insufficient. If the SSID is empty, use protected AP management for a separately authorized complete reprovisioning. Do not erase NVS, print secrets or assume application rollback also restores configuration. No paired storage protocol can detect an already inconsistent legacy pair without independent evidence.
