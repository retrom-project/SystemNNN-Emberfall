import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import {fileURLToPath} from "node:url";
import {ContentIoVfs} from "./vfs.mjs";
import {formatPcSaveTime} from "./save-store.mjs";
import {base64ToBytes, GameTextDecoder} from "./text-decoder.mjs";
import {encodeTextHookBinary, SystemNnnTextHook} from "./text-hook.mjs";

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
  const varFxf = Uint8Array.from(
    new TextEncoder().encode("mode,listenbgmmode,listenbgmnumber,\r\n"),
    b => b ^ 0xff,
  );

  const memFiles = [
    {path: "spt/sys.spt", bytes: new Uint8Array(sysSpt)},
    {path: "spt/var.fxf", bytes: varFxf},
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

  // Verify ListenBGM system variable binding (CGameCallBack::SetListenBGMParam)
  const readVar = name => {
    const b = new TextEncoder().encode(name);
    const p = wasm._malloc(b.length);
    wasm.HEAPU8.set(b, p);
    try {
      return wasm._nnn_menu_variable(h1, p, b.length);
    } finally {
      wasm._free(p);
    }
  };
  wasm._nnn_set_listen_bgm_param(h1, 1, 23);
  assert.equal(readVar("listenbgmmode"), 1);
  assert.equal(readVar("listenbgmnumber"), 23);
  wasm._nnn_set_listen_bgm_param(h1, 2, 23);
  assert.equal(readVar("listenbgmmode"), 2);
  wasm._nnn_set_listen_bgm_param(h1, 0, 23);
  assert.equal(readVar("listenbgmmode"), 0);
  assert.equal(readVar("listenbgmnumber"), 23);

  // Step script and verify session runs cleanly
  assert.equal(wasm._nnn_tick(h1, 20, -1, -1, 0, 0, 0, metaPtr), 1);
  const wait = wasm.HEAP32[metaPtr >> 2];
  assert.ok(wait >= 0 && wait <= 10 && wait !== 6, `unexpected wait state ${wait}`);

  const detLen = wasm._nnn_frame_details_json(h1);
  assert.ok(detLen > 0);
  const det = JSON.parse(new TextDecoder().decode(wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + detLen)));
  const dec = new GameTextDecoder(null, null, "auto");
  const decodedBody = dec.decode(base64ToBytes(det.bodyB64));
  assert.equal(typeof decodedBody, "string");
  assert.equal(typeof det.tableIndex, "number");
  if (decodedBody.length > 0) {
    const hook = SystemNnnTextHook.parse(
      encodeTextHookBinary({fontPriority: true, byText: {[decodedBody]: "【Retrom实测】鲷鱼烧·邋遢·骤"}}),
    );
    assert.equal(hook.resolveText(decodedBody), "【Retrom实测】鲷鱼烧·邋遢·骤");
  }

  // Export PC save and verify nnn_inspect_pc_save_json timestamp layout + restore on a fresh handle
  const beforeSave = new Date();
  const saveLen = wasm._nnn_export_pc_save(h1, 0, 0, 0);
  const afterSave = new Date();
  assert.ok(saveLen > 128);
  const saveBytes = wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + saveLen);

  const sPtr = wasm._malloc(saveBytes.length);
  wasm.HEAPU8.set(saveBytes, sPtr);

  // Inspect live exported PC save header: verify time = [year, month, day, hour, minute, second, ms]
  const liveInspectLen = wasm._nnn_inspect_pc_save_json(sPtr, saveBytes.length, 256 * 256);
  assert.ok(liveInspectLen > 0);
  const liveInfo = JSON.parse(
    new TextDecoder().decode(wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + liveInspectLen)),
  );
  assert.equal(liveInfo.time.length, 7);
  const liveFormatted = formatPcSaveTime(liveInfo.time);
  const pad2 = n => String(n).padStart(2, "0");
  const expectedBefore = `${beforeSave.getFullYear()}/${pad2(beforeSave.getMonth() + 1)}/${pad2(beforeSave.getDate())} ${pad2(beforeSave.getHours())}:${pad2(beforeSave.getMinutes())}`;
  const expectedAfter = `${afterSave.getFullYear()}/${pad2(afterSave.getMonth() + 1)}/${pad2(afterSave.getDate())} ${pad2(afterSave.getHours())}:${pad2(afterSave.getMinutes())}`;
  assert.ok(
    liveFormatted === expectedBefore || liveFormatted === expectedAfter,
    `expected ${expectedBefore} or ${expectedAfter}, got ${liveFormatted} (raw=${JSON.stringify(liveInfo.time)})`,
  );

  // Patch deterministic GAMESTATUS timestamp (weekday=4, hour=9, minute=59, second=52) in real PC save bytes
  // and verify nnn_inspect_pc_save_json + formatPcSaveTime yield exact "2026/12/03 09:59" (not "59:52")!
  const patched = saveBytes.slice();
  const tag = new TextEncoder().encode("GAMESTATUS\0");
  let tagIdx = -1;
  for (let i = 0; i <= patched.length - tag.length; i += 1) {
    let ok = true;
    for (let j = 0; j < tag.length; j += 1) {
      if (patched[i + j] !== tag[j]) {
        ok = false;
        break;
      }
    }
    if (ok) {
      tagIdx = i;
      break;
    }
  }
  assert.ok(tagIdx >= 16, "GAMESTATUS header not found in exported PC save");
  const statusBase = tagIdx - 16;
  const view = new DataView(patched.buffer, patched.byteOffset, patched.byteLength);
  const fixedDateTime = [2026, 12, 3, 4, 9, 59, 52, 123];
  for (let i = 0; i < fixedDateTime.length; i += 1) {
    view.setInt32(statusBase + 32 + i * 4, fixedDateTime[i], true);
  }
  const pPtr = wasm._malloc(patched.length);
  wasm.HEAPU8.set(patched, pPtr);
  const patchedInspectLen = wasm._nnn_inspect_pc_save_json(pPtr, patched.length, 256 * 256);
  wasm._free(pPtr);
  assert.ok(patchedInspectLen > 0);
  const patchedInfo = JSON.parse(
    new TextDecoder().decode(wasm.HEAPU8.slice(wasm._nnn_buf_ptr(), wasm._nnn_buf_ptr() + patchedInspectLen)),
  );
  assert.deepEqual(patchedInfo.time, [2026, 12, 3, 9, 59, 52, 123]);
  assert.equal(formatPcSaveTime(patchedInfo.time), "2026/12/03 09:59");

  const h2 = wasm._nnn_open(rootPtr, 48000, tok, 0);
  assert.ok(h2 > 0);
  assert.equal(wasm._nnn_restore_pc_save(h2, sPtr, saveBytes.length, h1, metaPtr), 1);

  wasm._free(sPtr);
  wasm._nnn_close(h2);
  wasm._nnn_close(h1);
  wasm._nnn_release_context(tok);
  wasm._free(metaPtr);
  wasm._free(rootPtr);
});
