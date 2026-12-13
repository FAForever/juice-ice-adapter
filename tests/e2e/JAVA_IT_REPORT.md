# `juice-ice-adapter` Verification Report Against `java-ice-adapter` (`integrationTest` & `netlab`)

## 1. Test Environment & Method

- **Test suite:** [FAForever/java-ice-adapter](https://github.com/FAForever/java-ice-adapter), branch `experimental/juice-ice-adapter-tests`.
- **Environment:** Dedicated Ubuntu 24.04 x86-64 host (running natively inside Docker `faf-ice-adapter-netlab` without `qemu-user`), `juice-ice-adapter` built in Release configuration.
- **Integration:** `ICE_IT_ADAPTER_BINARY=/opt/juice-ice-adapter` (all players run `juice-ice-adapter`, except `ClientCommandLineIT` which tests the jar CLI).

---

## 2. Base `integrationTest` Suite Progress (37 Tests)

| Stage | Passed | Failed | Notes |
|---|---:|---:|---|
| `v1.1.0` (baseline in `juice/README.md`) | 11 | 26 | 2 of 11 are `ClientCommandLineIT` (jar) |
| Initial run (`6404416`) | 20 | 17 | 5 jar-specific checks + 12 behavioral/timing |
| After Batch 1 (`a9ad090`) | 28 | 9 | Fixed RPC/GPGNet lifecycle, reconnect, 4000 ms latency |
| After Batch 2 (`4a5f5a6`) | **32** | **5** | All behavioral tests pass; only 5 jar-specific checks remain |

### Fixes Implemented in `juice-ice-adapter`

1. **Commit `a9ad090` (`fix: harden RPC/GPGNet lifecycle, peer reconnect, and ICE handshake backoff`):**
   - [Bridge.cpp](../../src/bridge/Bridge.cpp): `IsInActiveMatch()` now treats only `Launching` (and an active `keepSession` window) as an active match, so dropping RPC in `Lobby` cleanly stops the adapter (`GpgNetHandshakeIT` ×3).
   - [RpcProtocol.cpp](../../src/bridge/RpcProtocol.cpp) / [Bridge.cpp](../../src/bridge/Bridge.cpp): On `-32700 Parse error`, sends the JSON-RPC error, stops parsing the buffer, and triggers `HandleRpcClientLost`.
   - [Bridge.cpp](../../src/bridge/Bridge.cpp): `AcceptGpg()` preserves `mPendingLobbyMessages` on the initial game connection (`wasConnected == false`) so `JoinGame`/`HostGame` queued before game startup are not lost (`TwoPeerSessionIT`).
   - [Bridge.cpp](../../src/bridge/Bridge.cpp): Repeated `connectToPeer` outside `Launching` recreates the peer (`ReconnectIT`), while during `Launching` it is ignored (`MatchLifecycleIT`).
   - [PeerSession.cpp](../../src/bridge/PeerSession.cpp): Increased initial handshake timeout from 4 s to 6 s with `6s -> 12s -> 24s` backoff (`SignallingLatencyIT` up to 4000 ms one-way).

2. **Commit `4a5f5a6` (`fix: defer answerer start until offer and buffer brief ICE-restart UDP packets`):**
   - [PeerSession.cpp](../../src/bridge/PeerSession.cpp): Deferred `IceAgent` start for the `answerer` (`offerer == false`) until the first offer arrives in `OnRemoteIceMsg` (`SignallingFaultsIT > offererOffersAgainWhenItsOfferIsLost`).
   - [PeerSession.cpp](../../src/bridge/PeerSession.cpp): Added a 5 s cooldown (`mOfferCooldownUntil`) before re-offering after a handshake timeout while ignoring late answers (`SignallingLatencyIT > connectsWithinTwoOffers...`).
   - [PeerSession.cpp](../../src/bridge/PeerSession.cpp): Added a 32-slot / 500 ms TTL outbound UDP ring buffer active after the first connection (`mHasEverConnected`), eliminating `gaps = 1` in `FourPlayerSessionIT`. Verified lockstep/rejoin/timeout safety against [FAForever/faf-re](https://github.com/FAForever/faf-re).

### Remaining 5 `integrationTest` Failures

All 5 remaining failures stem from `java-ice-adapter` implementation details rather than `juice-ice-adapter` bugs (detailed in [JAVA_IT_FIXES.md](JAVA_IT_FIXES.md)):
- `GameReplacedIT`: checks the `"gpgpnet"` typo instead of `"gpgnet"` in `status()`.
- 4 tests (`GpgNetHandshakeIT`, `MatchLifecycleIT`, `ReconnectIT`, `SignallingFaultsIT`): wait for exact jar logger strings via `awaitLog(...)`.

---

## 3. Network Lab Results (`netlabIntegrationTest`)

### `NatTraversalIT`: **15/15 PASSED** (after `libjuice v1.7.6` + private-relay-pair patch)
- All 15 tests pass, including `HOME_ROUTER`, `CARRIER_GRADE` (CGNAT), `FULL_CONE`, `SYMMETRIC -> PUBLIC`, `dualStack` IPv4/IPv6 (5/5), `dualStack -> IPv4`, `ipv6ConnectsPeersWhoseIpv4NeedsTurn`, `peersOnTheSameLanAddressBehindDifferentRoutersConnectWithoutTurn`, `peersBehindSymmetricNatsConnectThroughTurn`, and `peersBehindRoutersWithoutAFirewallConnect` (`OPEN_ROUTER`).

### `TurnLatencyFilterIT` (**4/4 PASSED**), `TurnServerRestartIT` (**2/2 PASSED**) & `TurnRelayIT` (**3/3 behavioral PASSED**)
- `TurnLatencyFilterIT` (up to `1200 ms` TURN RTT) and `TurnServerRestartIT` pass 6/6.
- `TurnRelayIT` passes `peersConnectAndForwardGameTrafficThroughTurn`, `repeatedReconnectsThroughTurnRebuildTheConnection` (5 reconnects in a row with `assertAllocationsDeleted(coturn)` confirming 100% zero-lifetime TURN deallocation), and `unreachableTurnServerListedFirstDoesNotStopTheConnection` (via `PeerSession`'s `3.5 s` partial-gathering deadline when at least one usable candidate is ready).

### Extended `NetworkLab` Suites: **48/48 PASSED**
- `ChaosIT`: **4/4 PASSED** (multi-player lobby recovering from randomized network faults).
- `UnstableLinkIT`: **9/9 PASSED** (heavily lossy links, 1-minute flapping link, 3 s bufferbloat, 20 s one-way upload/download outages).
- `VirtualAdaptersIT`: **9/9 PASSED** (up to 24 virtual interfaces, 1500 ms signalling delay, container bridge default route).
- `FarAwayPlayerIT`: **7/7 PASSED** (up to 600 ms uplink RTT + 2500 ms each-way signalling delay).
- `IcmpBlockedIT`: **6/6 PASSED** (blocked ICMP with up to 10 s ping timeout and 1500 ms signalling delay).
- `FreezeIT`: **5/5 PASSED** (15 s game freeze, offerer/answerer/both adapter freezes).
- `DegradedLinkIT`: **4/4 PASSED** (symmetric NAT on slow lossy link, TURN outage on direct link, packet-reordering jitter, slow lossy TURN relay).
- `PublicStunIT`: **4/4 PASSED** (answering, non-resolving, and blackholed public STUN servers).

### `NetworkChangeIT`: **4/7 PASSED, 3 expected Java-specific/architectural differences**
- **Passed (4):** `outageShorterThanTheEchoTimeoutLeavesTheConnectionAlone`, `outageLongerThanTheEchoTimeoutIsRecoveredByReconnecting`, `newPublicAddressDuringTheMatchIsRecoveredByReconnecting` (also verifying `PeerSession` updates `mUsingRelay` from `relay` to `direct` on `IceState::Completed`), and `newPublicAddressMidGameIsRecoveredByReconnecting`.
- **Expected differences (3):**
  - 2 tests (`outageDuringTheMatchIsRecoveredByReconnecting`, `longOutageIsRecoveredOverADirectPair`) — reconnect and traffic succeeded; failed only on matching jar log `/Sending own candidates to \d+, offered candidates: (.*)$/`.
  - `newLocalAddressMidGameIsRecoveredByReconnecting` — `libjuice`'s wildcard socket survived the `.100 -> .101` LAN IP change without dropping the session (`890/917` datagrams delivered), whereas the test expects `ice4j`'s per-IP socket drop (`down -> up`).

### Slow & Large-Lobby `NetworkLab` Suites (`largeLobbyIntegrationTest` & `-PnetlabSlow`): **27/27 PASSED**
- `LargeLobbyIT` (`@Tag("large-lobby")`, `3m 36s`): **3/3 PASSED**
  - `fifteenPlayersJoiningAtOnceReachAFullMesh` (16 players / 120 bidirectional links joining simultaneously).
  - `sixteenPlayersJoiningOneAfterAnotherReachAFullMesh` (sequential 16-player full mesh).
  - `fullLobbyKeepsForwardingWithoutLossOrDisconnects` (continuous 16-player traffic soak without packet loss or disconnects).
- `ImpairedLargeLobbyIT` (`@Tag("slow")`): **2/2 PASSED**
  - `sixteenPlayersOnMixedNetworksReachAFullMeshAndKeepIt` (16 players across mixed NATs, impairments, and TURN relay).
  - `departuresAndRejoinsInAFullLobbyLeaveTheOthersAlone` (churn/rejoins in a 16-player impaired lobby without disturbing remaining links).
- `LongMatchIT` (`@Tag("slow")`, two 15-minute matches): **2/2 PASSED**
  - `relayedLinkHoldsForAWholeMatchOverLossyLinks` (15 minutes behind symmetric NATs with 2% loss on both players and TURN uplink — zero connection drops across TURN 5-min permission and 10-min channel/allocation refreshes).
  - `directLinkHoldsForAWholeMatchOverLossyLinks` (15 minutes behind home routers with 2% loss and 10 ms jitter — zero connection drops).
- `NominationRaceIT` (`@Tag("slow")`, 20 repetitions at 80 ms delay + 2% loss): **20/20 PASSED**
  - All 20 repetitions connected cleanly (`2/20` already on `direct srflx <-> srflx` and `18/20` initially on `RELAYED srflx <-> relay` at the moment `lobby.join()` returned on `IceState::Connected`).

---

## 4. `libjuice` + `coturn` TURN Fix (`v1.7.6` + Patch)

Detailed analysis and packet/log evidence are in [LIBJUICE_TURN_REPORT.md](LIBJUICE_TURN_REPORT.md).
- **Root cause:** `libjuice` paired public `RELAYED` candidates with private remote `host` candidates (`192.168.x.100`). `SendIndication` to an unroutable private IP caused `coturn`'s relay `sendto()` to return `ENETUNREACH`, making `coturn` immediately close and delete the client's TURN allocation.
- **Fix:** Upgraded `libjuice` to `v1.7.6` in [CMakeLists.txt](../../CMakeLists.txt#L28-L34) and applied [libjuice-skip-private-relay-pairs.patch](../../cmake/patches/libjuice-skip-private-relay-pairs.patch) to skip pairing public `RELAYED` candidates with private/local remote addresses while preserving direct LAN checks and local/private TURN servers.
- **Local fallback test:** `TestJuiceTurnFallbackWithoutForceRelay` in [compat_test.go](compat_test.go) verifies `juice` fallback to `LocalTurnServer` (`pion/turn`) without `--force-relay`.

---

## 5. Verification (`scripts/verify.ps1` & Linux Sanitizers)

- **C++ unit & integration tests:** `53/53 active + 1/1 slow (DISABLED_ConsentSurvives...) passed` on Windows (`Release`) and Linux (`linux-release`, `linux-asan` with LSan + UBSan, and `linux-tsan` ThreadSanitizer).
- **Go e2e + `net-compat`:** `ok juice-ice-adapter/e2e`
- **Docs:** `Docs OK: 7 pages, 54 reference entries verified.`
