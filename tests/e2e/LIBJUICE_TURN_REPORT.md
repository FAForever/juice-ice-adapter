# `libjuice` + `coturn` TURN Issue Report (`NetworkLab`)

This document describes the root cause of the `libjuice` + `coturn` TURN connectivity failure observed in `NetworkLab` and the implemented fix.

---

## 1. Root Cause

When `forceRelay` is `false` and a TURN server is configured, `libjuice` (both `v1.7.4` and `v1.7.6`) pairs every local `RELAYED` candidate with **all** remote candidates of the same address family, including private `host` candidates (`192.168.x.100`).

From `JUICE_LOG_LEVEL=DEBUG` and `coturn.log` in `NetworkLab` (`NatTraversalIT > peersBehindSymmetricNatsConnectThroughTurn`):
1. Both peers allocate TURN relays on `203.0.113.2:3478` (`--listening-ip=203.0.113.2`, `--relay-ip=203.0.113.2`, no `--allow-loopback-peers`).
2. `libjuice` sends `CreatePermission` and immediately follows with `SendIndication` for the remote peer's private `host` candidate (`192.168.x.100`).
3. Inside the `iceit-turn` namespace (as on public TURN servers on the internet), there is no route to `192.168.x.0/24`. `coturn`'s relay socket `sendto()` returns `ENETUNREACH` (`udp send: Network is unreachable`), causing **`coturn` to immediately close and delete the entire client TURN allocation** (`closed (2nd stage) ... reason: general`).
4. Subsequent `CreatePermission` and `SendIndication` packets from `libjuice` hit the already-deleted session, producing `438 Wrong nonce` and `400 Bad Request`, so no `DataIndication` is ever delivered when direct `srflx -> relay` checks arrive.

By contrast:
- `java-ice-adapter` (`ice4j`) passes on the same `coturn` / `NetworkLab` (`37 s`) because it filters private/unroutable candidates out of TURN (`GuardedTurnCandidateHarvester`).
- Local `TestJuiceTurnFallbackWithoutForceRelay` ([compat_test.go](compat_test.go)) on `pion/turn` ([turn_server.go](turn_server.go)) passed (`1.49 s`) because `pion/turn` runs on `127.0.0.1` and does not tear down allocations on relay `sendto` errors.

---

## 2. Solution

1. **Upgraded `libjuice` from `v1.7.4` to `v1.7.6`** in [CMakeLists.txt](../../CMakeLists.txt#L28-L34):
   - Zero public header (`include/`) changes.
   - Pulls upstream fixes including duplicate `401` TURN auth race (`3cfafa9`), early `prflx` preservation (`8b65691`), `USE-CANDIDATE` retention on nominated pairs (`76ac6a5`), and Windows `EMSGSIZE` handling (`994ec8f`).
2. **Added [libjuice-skip-private-relay-pairs.patch](../../cmake/patches/libjuice-skip-private-relay-pairs.patch)** applied via `PATCH_COMMAND` in `FetchContent_Declare(libjuice ...)`:
   - Adds `addr_is_private(const struct sockaddr *sa)` in `src/addr.h` / `src/addr.c` covering `addr_is_any`, `addr_is_local` (`127.0.0.0/8`, `169.254.0.0/16`, `::1`, `fe80::/10`), RFC 1918 (`10.0.0.0/8`, `172.16.0.0/12`, `192.168.0.0/16`), CGNAT (`100.64.0.0/10`), IPv6 ULA (`fc00::/7`), and IPv4-mapped IPv6 addresses.
   - Adds `agent_should_pair_relay_with_remote()` in `src/agent.c` (`agent_add_local_relayed_candidate` and `agent_add_candidate_pairs_for_remote`): skips pairing a **public** (`!addr_is_private`) local `RELAYED` candidate with a **private/local** (`addr_is_private`) remote candidate.
   - Direct `(host/srflx, remote host)` pairs remain untouched (LAN direct connectivity still works), and local/private TURN servers (such as `127.0.0.1` in `compat_test.go`) still pair with local/private remote candidates.

3. **Added [libjuice-turn-release.patch](../../cmake/patches/libjuice-turn-release.patch) and [libjuice-consent-requests.patch](../../cmake/patches/libjuice-consent-requests.patch):**
   - `libjuice-turn-release.patch`: sends a TURN `Refresh` with `LIFETIME=0` (RFC 8656 §7) in `agent_destroy` for every active relay allocation before closing the connection, preventing `486 Allocation Quota Reached` on `coturn` during reconnects.
   - `libjuice-consent-requests.patch`: adds opt-in `juice_config_t.consent_from_requests` (enabled in `IceAgent::Start`) with an 8-entry transaction-ID replay ring buffer so authenticated incoming STUN Binding checks from the peer renew `consent_expiry` under asymmetric packet loss.

---

## 3. Verification Results

After applying the `v1.7.6` upgrade and patch on a clean Linux build (Ubuntu 24.04 x86-64, `NetworkLab` + `coturn`):
- `NatTraversalIT`: **15/15 PASSED** (up from 13/15; `peersBehindSymmetricNatsConnectThroughTurn` and `peersBehindRoutersWithoutAFirewallConnect` now pass)
- `TurnLatencyFilterIT`: **4/4 PASSED** (up from 0/4)
- `TurnServerRestartIT`: **2/2 PASSED** (up from 0/2)
- Total across those three suites: **21/21 PASSED** (`4m 27s`)
