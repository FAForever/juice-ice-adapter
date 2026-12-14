# Juice ICE Adapter

Standalone clean-room C++20 replacement for FAF's `java-ice-adapter` built on top of `libjuice`.
Designed to be wire-compatible with vanilla **Forged Alliance** and FAF clients via GPGNet, JSON-RPC 2.0, and local UDP loopback relays.

## Key Advantages over `faf-ice-adapter.jar`

- **Zero Java/JRE dependency & tiny footprint:** standalone native binary (`~660 KB`, static CRT on Windows) using **~5.6 MB RAM** vs **~224–231 MB RAM** for `faf-ice-adapter.jar` (**~40× less memory**).
- **~5× faster startup & ~5–34× faster link setup:** RPC ready in **106–114 ms** (vs **506–624 ms**) and ICE link setup in **~99 ms** direct / **~648 ms** relay (vs **~3.2–3.35 s**), avoiding `ice4j`'s multi-second external STUN gathering stalls (`~14.6 s` in mixed `jar ↔ juice` compat runs vs `~0.9–1.5 s` in `juice ↔ juice`).
- **Sub-millisecond adapter data plane:** **0.14–0.34 ms** local loopback RTT in `juice ↔ juice` direct and TURN relay tests (vs **0.95–2.68 ms** in `jar ↔ juice` compat and **75–95 ms** in `jar` benchmark runs), with lower tail spikes under severe impairment (`384–385 ms` max RTT vs `545–883 ms` under 150 ms ± 50 ms, 5% loss, 2 s partition).
- **Event-driven data plane & packet-loss resilience:** readiness-driven `poll`/`WSAPoll` loop with wakeup channel and dynamic timeout (`timeBeginPeriod(1)` scoped to `--duplicate-ms > 0`), non-blocking STUN/TURN DNS cache pre-warmed on `setIceServers`, zero-lifetime TURN allocation release on close, peer-request ICE consent renewal under asymmetric loss, Windows `SIO_UDP_CONNRESET` resilience, automatic ICE restart on echo/data timeout, and optional `--duplicate-ms 20` (disabled `-1` by default; auto-skipped on TURN `relay` and re-enabled if `Completed` upgrades to direct P2P), cutting simulated 10% packet loss from **28** down to **3** lost pings in E2E tests.
- **Embeddable C++20 core:** use as a drop-in CLI process or link `native_ice_core` directly into C++20 applications without IPC overhead.

See [E2E tests and telemetry](docs/guides/e2e-and-telemetry.md) for benchmark methodology and charts.

## Download

Prebuilt 64-bit binaries with static CRT (Windows) and `juice-ice-adapter-<tag>-SHA256SUMS.txt` are published on [GitHub Releases](https://github.com/FAForever/juice-ice-adapter/releases) and mirrored to the FAF downloads bucket (Cloudflare R2):

- **Windows:** `juice-ice-adapter-<tag>-windows.exe` (standalone binary, no runtime DLL dependencies)
- **Linux:** `juice-ice-adapter-<tag>-linux` (standalone binary; run `chmod +x` after manual download)

## Build

Requires CMake 3.24+ and a C++20 compiler.
By default, CMake fetches `libjuice` v1.7.6 (and applies the patches in `cmake/patches/`), `nlohmann/json` v3.11.3, and `googletest` v1.15.2 via `FetchContent` (or you can pass `-DNATIVE_ICE_LIBJUICE_DIR=<path>` to use a local patched `libjuice` copy).

```powershell
cmake --preset windows-x64-release
cmake --build --preset windows-x64-release
ctest --test-dir build/windows-x64-release -C Release --output-on-failure
```

## Usage (Java ICE Adapter compatible CLI)

```text
juice-ice-adapter --id <player_id> --login <login> --rpc-port <port> --gpgnet-port <port>
                  [--game-id <id>] [--lobby-port <port>] [--force-relay]
                  [--duplicate-ms <ms|off>] [--bind-address <ip>]
                  [--game-address <ip>] [--log-file <path>]
```

For step-by-step walkthroughs, see [Quick start: CLI Bridge](docs/quickstart-cli.md) and [Quick start: C++ Core](docs/quickstart-cpp.md).

## CI & Releases

- **CI ([`.github/workflows/ci.yml`](.github/workflows/ci.yml)):** runs `build-and-test` (`windows-2022` and `ubuntu-latest`, including `ctest`, Go E2E suite, and `scripts/check-docs.py`) and `sanitizers` (`linux-asan` / `linux-tsan`) on every push/PR to `master`. The `net-compat` job (`faf-ice-adapter.jar` compatibility matrix) is triggered manually via `workflow_dispatch`.
- **Releases ([`.github/workflows/release.yml`](.github/workflows/release.yml)):** triggered by pushing a `v*` tag or via `workflow_dispatch`; builds, tests, and publishes `juice-ice-adapter-<tag>-windows.exe`, `juice-ice-adapter-<tag>-linux`, and `juice-ice-adapter-<tag>-SHA256SUMS.txt` to GitHub Releases and uploads them to R2 (`deploy` environment).

## Documentation

See [docs/README.md](docs/README.md) for quick starts, architecture overview, testing guides, and full CLI/JSON-RPC/C++ reference.

## Layout

- `src/netlink/` — `libjuice` ICE agent wrapper and signalling types.
- `src/bridge/` — JSON-RPC 2.0 server (`--rpc-port`), GPGNet TCP server (`--gpgnet-port`), and UDP peer relay.
- `src/main.cpp` — CLI argument parser and entry point.
