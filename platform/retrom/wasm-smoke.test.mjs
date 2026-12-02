import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import {fileURLToPath} from "node:url";
import {ContentIoVfs} from "./vfs.mjs";
import {base64ToBytes, GameTextDecoder} from "./text-decoder.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "../..");
const wasmJsPath = path.join(repoRoot, "build/wasm/systemnnn_wasm.mjs");
const fixtureDir = path.join(repoRoot, "core/tests/fixtures");

test("WASM core loads synthetic fixture through ContentIoVfs, steps dialogue, exports and restores PC save", {
  skip: !fs.existsSync(wasmJsPath),
}, async () => {
  const {default: createSystemNnnWasm} = await import(wasmJsPath);

  const sysSpt = fs.readFileSync(path.join(fixtureDir, "flow.spt"));
  const cfgText = [
    "emberfall_system 4",
    "file_layer_records 32",
    "file_message_width 1024",
    "file_status_bytes 7088",
    "file_okikae 0",
    "file_system_save_version 2",
    "exe_analyzed 0",
    "system_save_version 2",
    "system_save_trial 0",
    "system_save_source game_files",
    "ext_start_code 无",
    "ext_block_count 0",
    "",
  ].join("\n");
  const gameXtx = "screenSizeX 640\nscreenSizeY 480\n";

  const memFiles = [
    {path: "spt/sys.spt", bytes: new Uint8Array(sysSpt)},
    {path: "init/emberfall-system.cfg", bytes: new TextEncoder().encode(cfgText)},
    {path: "init/game.xtx", bytes: new TextEncoder().encode(gameXtx)},
  ];

  const vfs = new ContentIoVfs(
    memFiles.map(f => ({path: f.path, sizeBytes: f.bytes.length})),
    (id, offset, out) => {
      const src = memFiles[id].bytes;
      out.set(src.subarray(offset, offset + out.length));
      return out.length;
    },
  );

  const wasm = await createSystemNnnWasm();
  vfs.mount(wasm.FS, "/game");

  const rootBytes = new TextEncoder().encode("/game\0");
  const rootPtr = wasm._malloc(rootBytes.length);
  wasm.HEAPU8.set(rootBytes, rootPtr);
  const metaPtr = wasm._malloc(20 * 4);

  const h1 = wasm._nnn_open(rootPtr, 48000, 0, 0);
  assert.ok(h1 > 0, `nnn_open failed: ${wasm.UTF8ToString(wasm._nnn_last_error())}`);
  const tok = wasm._nnn_retain_context(h1);
  assert.ok(tok > 0);

  // Step script and verify session runs cleanly
  assert.equal(wasm._nnn_tick(h1, 20, -1, -1, 0, 0, 0, metaPtr), 1);
  const wait = wasm.HEAP32[metaPtr >> 2];
  assert.ok(wait >= 0 && wait <= 10 && wait !== 6, `unexpected wait state ${wait}`);

  const detLen = wasm._nnn_frame_details_json(h1);
  assert.ok(detLen > 0);
  const det = JSON.parse(new TextDecoder().decode(wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + detLen)));
  const dec = new GameTextDecoder(null, null, "auto");
  assert.equal(typeof dec.decode(base64ToBytes(det.bodyB64)), "string");

  // Export PC save and restore on a fresh handle
  const saveLen = wasm._nnn_export_pc_save(h1, 0, 0, 0);
  assert.ok(saveLen > 128);
  const saveBytes = wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + saveLen);

  const h2 = wasm._nnn_open(rootPtr, 48000, tok, 0);
  assert.ok(h2 > 0);
  const sPtr = wasm._malloc(saveBytes.length);
  wasm.HEAPU8.set(saveBytes, sPtr);
  assert.equal(wasm._nnn_restore_pc_save(h2, sPtr, saveBytes.length, h1, metaPtr), 1);

  wasm._free(sPtr);
  wasm._nnn_close(h2);
  wasm._nnn_close(h1);
  wasm._nnn_release_context(tok);
  wasm._free(metaPtr);
  wasm._free(rootPtr);
});
