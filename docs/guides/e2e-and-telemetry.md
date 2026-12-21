# E2E tests and telemetry

Run the Go end-to-end suite in `tests/e2e` against the compiled `juice-ice-adapter` binary, `faf-ice-adapter.jar`, and Forged Alliance, and collect JSONL telemetry for charting.

| File | Scope | Key helpers / requirements |
|---|---|---|
| `tests/e2e/process_test.go` | Adapter process & GPGNet lifecycle (no game exe) | `findAdapterExe`, `NewRpcClient`, `EncodeGpgMessage` |
| `tests/e2e/impair_test.go` | Loss, jitter, burst, partition, `--duplicate-ms` | `ImpairProxy`, `FakeGame` |
| `tests/e2e/compat_test.go` | 2-player matrix (`juice` / `faf-ice-adapter.jar`) | Needs `FAF_ICE_ADAPTER_JAR` + `FAF_JAVA_EXE` |
| `tests/e2e/realgame_test.go` | Real Forged Alliance match | Needs `FAF_GAME_EXE` |
| `tests/e2e/rpc.go` | JSON-RPC & GPGNet test client | `RpcClient.Call` returns `RpcMessage{Result json.RawMessage}` |

For fast iteration on a new Go E2E test, run `scripts/verify.ps1 -SkipE2E` and `go test -v -count=1 -run <TestName> ./...` in `tests/e2e`, then run full `scripts/verify.ps1` once before committing (`verify.ps1` passes `-short`, skipping `realgame_test.go`).

## 1. Local configuration (`.env`)

Copy `.env.example` to `.env` at the repository root and set your local paths (`.env` is gitignored and auto-loaded by `tests/e2e`):

```ini
FAF_ICE_ADAPTER_JAR=<path-to-faf-ice-adapter.jar>
FAF_JAVA_EXE=<path-to-java>
FAF_CLIENT_LIB_DIR=<path-to-faf-client-lib-dir>
FAF_GAME_EXE=<path-to-game-exe>
FAF_REALGAME_HOLD=30s
```

## 2. Process and network-impairment tests

Build `juice-ice-adapter` first, then run the Go suite:

```powershell
cd tests/e2e
$env:JUICE_METRICS_DIR = "$PWD/results"
go test -v -run "TestCli|TestEarlyIdle|TestAutoInit|TestImpair" ./...
```

- `TestEarlyIdleBeforeAccept`: races `GameState Idle` against adapter startup across 10 rounds.
- `TestImpairLossAndJitter`: 50 ms ± 20 ms latency and 5 % packet loss over a user-space UDP proxy.
- `TestImpairPartition2s` and `TestImpairPartition12sRestartsIce`: 2 s and 12 s UDP partitions verifying recovery and offerer ICE restart after echo timeout.
- `TestDuplicateMsReducesLoss`: compares 10 % packet loss with `--duplicate-ms -1` (disabled, default) vs explicit `--duplicate-ms 20` (`JUICE_E2E_DUPLICATE_MS=20`), recording RTT percentiles, freeze/pause counts, and `ImpairProxy` counters.
- `TestImpairBurstAndTelemetry`: tests Gilbert-Elliott burst loss (`BurstMeanLen=2.5`) and a `256` kbit/s uplink limit, verifying `FakeGame` RTT percentiles (`P50`/`P95`/`P99`) and `ImpairProxy.Stats()`.

## 3. Compatibility matrix with `faf-ice-adapter.jar`

With `.env` configured (or the `FAF_*` variables exported), run all four pairings (`juice` ↔ `juice` and `jar` ↔ `juice`, direct and `--force-relay` through the embedded `pion/turn` server):

```powershell
cd tests/e2e
$env:JUICE_METRICS_DIR = "$PWD/results"
go test -v -run TestCompat ./...
```

In GitHub Actions, this 4-pair matrix runs as the `net-compat` job in `.github/workflows/ci.yml` when triggered manually via `workflow_dispatch`.

## 4. Real-game match (`jar` vs `juice`)

```powershell
cd tests/e2e
$env:JUICE_METRICS_DIR = "$PWD/results"
go test -v -run TestRealGameJarVsJuice ./...
```

Player 1 runs behind `faf-ice-adapter.jar` and Player 2 runs behind `juice-ice-adapter` on `SCMP_009` in `autolobby` mode. Set `FAF_GAME_EXE_B=<path-to-second-game-exe>` to test mixed engine builds.

To verify `--duplicate-ms 20` on a real match under 5 % simulated packet loss:

```powershell
cd tests/e2e
go test -v -run TestRealGameJuiceDuplicateMsUnderLoss ./...
```

## 5. Three-way adapter benchmark (`juice` vs `faf-netbridge` vs `jar`)

To benchmark startup latency, working-set RSS, link setup time, and loopback RTT across `juice-ice-adapter`, `faf-netbridge`, and `faf-ice-adapter.jar`:

```powershell
cd tests/e2e
$env:JUICE_BENCH = "1"
$env:FAF_NETBRIDGE_EXE = "<path-to-faf-netbridge>"
$env:JUICE_METRICS_DIR = "$PWD/results"
go test -v -run TestBenchmarkAdapters ./...
```

Results are written to `results/Benchmark3Way.jsonl`.

## 6. External adapter and game quirks

- `faf-ice-adapter.jar` requires `--game-id` alongside `--id` and `--login`, expects `iceMsg` `params[1]` as a JSON string (not a JSON object), and needs up to ~15 s for JVM + RPC startup.
- `ice4j` skips loopback `127.0.0.1` when `ALLOWED_ADDRESSES=127.0.0.1` is set and cannot send TURN `ALLOCATE-REQUEST` from a LAN-bound socket to `127.0.0.1`, so the embedded TURN server binds a non-loopback IPv4 when available.
- Retail 32-bit `ForgedAlliance.exe` may fail D3D9 device creation in background/non-interactive sessions; 64-bit `main_x64.exe` (D3D12) runs cleanly in occluded windows, and `autolobby` requires `/players 2 /team ... /faction ... /startspot ... /color ...` plus a relative `/prefs` name.

## 7. JSONL telemetry schema

When `JUICE_METRICS_DIR` is set, `MetricsRecorder` writes `<scenario>.jsonl` with one JSON object per line:

| Field | Type | Description |
|---|---|---|
| `t_ms` | `int64` | Milliseconds elapsed since scenario start |
| `scenario` | `string` | Scenario name (e.g. `CompatJarJuiceDirect`, `RealGameJarVsJuice`) |
| `kind` | `string` | Event type: `gpgnet`, `ice_state`, `connected`, `status`, `udp_metrics`, `summary` |
| `uid` | `int64` | Local player ID (`0` for run-wide `summary`) |
| `adapter` | `string` | `juice` or `jar` |
| `detail` | `object` | Event-specific payload (`GameState`, `status` snapshot, or `PeerMetrics`) |
| `value` | `float64` | Numeric metric (`1`/`0` for `connected`, `Acked` count for `udp_metrics`) |

Summarize all `*.jsonl` `summary` events into a Markdown table (and optionally an SVG chart) using the built-in Go CLI:

```powershell
cd tests/e2e
go run ./cmd/report -dir "$PWD/results" -svg "$PWD/results/summary.svg"
```

Example output generated across all E2E scenarios (`Benchmark3Way`, `Compat*`, `DuplicateMsReducesLoss`, `ImpairBench3Way`, `ImpairBurstAndTelemetry`, and `RealGame*`):

![E2E Summary Chart](e2e-summary.svg)

To filter by adapter/scenario (for example, `java-ice-adapter` only):

```powershell
cd tests/e2e
go run ./cmd/report -dir "$PWD/results" -filter jar -title "java-ice-adapter (faf-ice-adapter.jar) E2E Summary" -svg "$PWD/results/java-ice-adapter.svg"
```

![java-ice-adapter E2E Summary Chart](java-ice-adapter.svg)

Or load any `.jsonl` file in Python for charting:

```python
import json, pandas as pd
rows = [json.loads(line) for line in open("tests/e2e/results/RealGameJarVsJuice.jsonl")]
df = pd.DataFrame(rows)
```

## 8. Linux sanitizers, `NetworkLab`, and pre-commit hook

Run Linux release, ASan/LSan/UBSan, and TSan presets on any Linux host or container (`setarch x86_64 -R` disables high ASLR entropy that triggers TSan `unexpected memory mapping` on newer kernels):

```bash
cmake --preset linux-asan && cmake --build --preset linux-asan
ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  ctest --test-dir build/linux-asan --output-on-failure

cmake --preset linux-tsan && cmake --build --preset linux-tsan
TSAN_OPTIONS="halt_on_error=1:suppressions=$PWD/.github/tsan.supp" \
  setarch x86_64 -R ctest --test-dir build/linux-tsan --output-on-failure
```

To run `FAForever/java-ice-adapter`'s Docker `NetworkLab` suites against a Linux `juice-ice-adapter` binary:

```bash
# Standard NetworkLab suites (pass NETLAB_TASK=largeLobbyIntegrationTest or -PnetlabSlow for slow suites)
docker run --rm --privileged --pids-limit=-1 \
  -e NETLAB_TASK=netlabIntegrationTest \
  -e ICE_IT_ADAPTER_BINARY=/opt/juice-ice-adapter \
  -v "<path-to-java-ice-adapter>:/src:ro" \
  -v "<path-to-linux-juice-ice-adapter>:/opt/juice-ice-adapter:ro" \
  -v "<path-to-output-dir>:/out" \
  faf-ice-adapter-netlab:latest \
  bash -c 'cp /src/src/integrationTest/netlab/entrypoint.sh /tmp/entrypoint.sh && exec bash /tmp/entrypoint.sh "$@"' \
  entrypoint --rerun --continue

# coturn-backed TURN suites require host networking and Docker socket access
docker run --rm --privileged --network=host --pids-limit=-1 \
  -e NETLAB_TASK=turnIntegrationTest \
  -e ICE_IT_REQUIRE_TURN=1 \
  -e ICE_IT_ADAPTER_BINARY=/opt/juice-ice-adapter \
  -v /var/run/docker.sock:/var/run/docker.sock \
  -v "<path-to-java-ice-adapter>:/src:ro" \
  -v "<path-to-linux-juice-ice-adapter>:/opt/juice-ice-adapter:ro" \
  -v "<path-to-output-dir>:/out" \
  faf-ice-adapter-netlab:latest \
  bash -c 'cp /src/src/integrationTest/netlab/entrypoint.sh /tmp/entrypoint.sh && exec bash /tmp/entrypoint.sh "$@"' \
  entrypoint --rerun --continue
```

Enable the repository's lightweight pre-commit hook (runs `scripts/check-docs.py` to validate doc links, reference coverage, patch syntax, and local paths):

```bash
git config core.hooksPath .githooks
```
