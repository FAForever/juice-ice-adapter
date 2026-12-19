# Coding Standards

Review guidelines for `juice-ice-adapter` (checked during code review).

## Event Loop & Concurrency

- **`Bridge::Run()` is single-threaded:** never perform blocking DNS (`getaddrinfo`), blocking network I/O, or sleeps on `Bridge::Run()`, including inside `IceAgent::Start()` and `PeerSession::Tick()`. Offload slow lookups or keep them asynchronous.
- **Keep `libjuice` callbacks fast:** `OnJuiceStateChanged`, `OnJuiceGatheringDone`, and `OnJuiceRecv` run on `libjuice` threads; avoid taking locks that can invert with `Bridge` or `PeerSession`.

## Third-Party Patches (`libjuice`)

- Keep all `libjuice` fixes as minimal, targeted patches in `cmake/patches/` rather than committing edits inside `build/_deps/`, and ensure `CMakeLists.txt` still verifies patch markers for local `-DNATIVE_ICE_LIBJUICE_DIR` builds.

## Input Boundaries

- Catch `nlohmann::json::exception` or verify field types before calling `.value()` / `.get()` on untrusted JSON (`iceMsg`, `setIceServers`).
