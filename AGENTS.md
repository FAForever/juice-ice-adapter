## Agent skills

### Issue tracker

Issues and specs are tracked in GitHub Issues (`FAForever/juice-ice-adapter`). See `docs/agents/issue-tracker.md`.

### Triage labels

Standard five triage labels (`needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`). See `docs/agents/triage-labels.md`.

### Domain docs

Single-context layout (`GLOSSARY.md` and `docs/adr/` at repo root). See `docs/agents/domain.md`.

### User docs & verification

- Run `scripts/verify.ps1` (supports `-SkipE2E` and `-SkipDocs`); see `docs/guides/e2e-and-telemetry.md` for e2e options.
- When changing CLI flags, JSON-RPC methods, peer/GPGNet lifecycle, or public headers in `native_ice_core` (excluding `*ForTesting` helpers), update `docs/reference.md` (and check `#java-ice-adapter-compatibility`).
- When changing headings or adding/renaming pages in `docs/` (tracked in `docs/urls.txt`), run `scripts/check-docs.py --update-urls` (and link new pages in `docs/README.md`).
- After pushing multi-threaded C++ changes, check that the CI `linux-tsan` job passes.
- When changing `cmake/patches/*`, delete `build/<preset>/_deps/libjuice-subbuild` before reconfiguring so `FetchContent` re-applies patches.
