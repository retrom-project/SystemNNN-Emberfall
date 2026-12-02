# SystemNNN-Emberfall for Retrom

This maintenance branch compiles `SystemNNN-Emberfall` (`core/`, `platform/render/`, `platform/scene/`) to WebAssembly via Emscripten and provides a complete self-drawn browser frontend in `platform/retrom/` matching the Android player architecture (`platform/android/player/java/`).

## Architecture

- **WASM Core (`platform/retrom/wasm/emberfall_wasm.cpp`)**: Exports the `nnn_*` C ABI covering session lifecycle, CPU layer composition, UI texture decoding, audio PCM pull, PC save export/restore/inspection, global progress snapshots, backlog, and modals.
- **Content I/O VFS (`platform/retrom/vfs.mjs`)**: Mounts Retrom's indexed project files at `/game` using Emscripten custom `FS` backed by bounded synchronous Range reads over `SharedArrayBuffer`, small-file LRU caching (<= 256 KiB files, 8 MiB cap), 64 KiB stream read-ahead, and an in-memory write overlay for derived `emberfall-system.cfg`.
- **Self-Drawn UI & Worker Loop (`platform/retrom/worker.mjs`, `ui-assets.mjs`, `ui-renderer.mjs`)**: Runs off the main thread on `OffscreenCanvas`, coalescing rapid clicks and skip steps onto a 60 Hz schedule. Supports Title, Story (dialogue, ruby/color markup, portraits, cut-in, choices, story controls), System Menu, Save/Load slots with thumbnails, Quick Save/Load, Backlog (voice replay & jump), Settings, Gallery (CG & BGM), Place & Script modals, and custom self-drawn dialogs.
- **Persistence (`platform/retrom/save-store.mjs`)**: Stores PC `.sav` slots (`dataNNN.sav` / `quick.sav`), `progress.json`, and `settings.json` inside Retrom's `systemnnn-save-files-v1` `GAME_SAVE` checkpoint envelope.

## Reproducible Candidate Build

Run `.github/rpg-runtime/build-candidate.sh /abs/path/to/empty/dir` to build `systemnnn.mjs`, `systemnnn-worker.mjs`, `systemnnn.wasm`, `audio-worklet.mjs`, `font.ttf`, licenses, deterministic `systemnnn-source.tar.gz`, and `retrom-core-candidate.json`.
