import test from "node:test";
import assert from "node:assert/strict";
import {formatPcSaveTime, SaveStore, savePath, progressPattern} from "./save-store.mjs";

test("formatPcSaveTime formats PcSavePreview::time [Y,M,D,H,Min,Sec,Ms] as YYYY/MM/DD HH:MM", () => {
  // Regression test: index 3 is hour and index 4 is minute (weekday is omitted by inspect_pc_save).
  // Must format 04:59, never 59:52 (minute:second).
  assert.equal(formatPcSaveTime([2026, 12, 3, 4, 59, 52, 0]), "2026/12/03 04:59");
  assert.equal(formatPcSaveTime([2026, 1, 5, 0, 7, 45, 999]), "2026/01/05 00:07");
  assert.equal(formatPcSaveTime([2026, 12, 31, 23, 59, 59, 0]), "2026/12/31 23:59");
  assert.equal(formatPcSaveTime([0, 0, 0, 0, 0, 0, 0]), "");
  assert.equal(formatPcSaveTime([]), "");
  assert.equal(formatPcSaveTime(null), "");
});

test("savePath validates and normalizes relative paths", () => {
  assert.equal(savePath("Data001.sav"), "data001.sav");
  assert.equal(savePath("sub/Quick.sav"), "sub/quick.sav");
  assert.throws(() => savePath("../escape.sav"), /SYSTEMNNN_SAVE_PATH_INVALID/);
  assert.throws(() => savePath("C:\\bad.sav"), /SYSTEMNNN_SAVE_PATH_INVALID/);
  assert.throws(() => savePath(""), /SYSTEMNNN_SAVE_PATH_INVALID/);
});

test("SaveStore tracks progress, revisions, export and restore round-trip", () => {
  const store = new SaveStore("game-digest-1");
  assert.deepEqual(store.status(), {progress: false, revision: "0", changed: false});
  assert.throws(() => store.export(), /SYSTEMNNN_NO_SAVE/);

  store.write("progress.json", new Uint8Array([1, 2, 3, 4]));
  assert.equal(store.status().progress, false);
  assert.equal(store.status().revision, "1");

  const payload = new Uint8Array(64).fill(0x5a);
  store.write("data001.sav", payload);
  assert.equal(progressPattern.test("data001.sav"), true);
  assert.equal(progressPattern.test("quick.sav"), true);
  assert.equal(store.status().progress, true);
  assert.equal(store.status().changed, true);

  const exported = store.export();
  assert.equal(exported.snapshot.format, "systemnnn-save-files");
  assert.equal(exported.snapshot.version, 1);
  assert.equal(exported.snapshot.scope, "game-digest-1");

  store.acknowledge(store.status().revision);
  assert.equal(store.status().changed, false);

  const restored = new SaveStore("game-digest-1", exported.snapshot);
  assert.deepEqual(restored.get("data001.sav"), payload);
  assert.equal(restored.status().progress, true);
  assert.throws(() => new SaveStore("other-scope", exported.snapshot), /SYSTEMNNN_SAVE_INVALID/);
});
