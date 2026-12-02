# SystemNNN-Emberfall Retrom Maintenance Guide

This repository is the Retrom WebAssembly fork of `SIRENA-Core/SystemNNN-Emberfall` (GPL-2.0-only).

## Branches and Boundaries

- `main`: untouched mirror of upstream `SIRENA-Core/SystemNNN-Emberfall`.
- `retrom/0.8.1`: Retrom maintenance branch hosting `platform/retrom/` (WASM host bridge, Content I/O Emscripten VFS, self-drawn Canvas2D UI renderer, AudioWorklet, save store), `tools/build_retrom_candidate.py`, `.github/rpg-runtime/build-candidate.sh`, and generic engine fixes in `core/` and `platform/scene/`.
- Never add per-game title/hash/filename whitelists. Keep engine, VFS, text decoding, and UI behavior generic.
- Never use browser `window.alert`, `window.confirm`, or `window.prompt`. All confirmations are self-drawn in-canvas; text input modals use custom `<div role="dialog">` overlays.
- Keep `retrom-fork.json` synchronized with `releaseAssets` and `adapterAbi` (`systemnnn-host-v1`).

## Build and Verification

- Native C++ tests: `cmake -S . -B build/host-test -GNinja -DCMAKE_BUILD_TYPE=Release && cmake --build build/host-test && ctest --test-dir build/host-test --output-on-failure`
- JS unit & WASM smoke tests: `npm test --prefix platform/retrom`
- Deterministic candidate build: `.github/rpg-runtime/build-candidate.sh /abs/empty/output/dir`
