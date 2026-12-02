import test from "node:test";
import assert from "node:assert/strict";
import {ContentIoVfs} from "./vfs.mjs";

test("ContentIoVfs performs bounded range reads, small-file LRU caching, and case-insensitive lookup", () => {
  const smallData = new Uint8Array([10, 20, 30, 40, 50]);
  const bigData = new Uint8Array(512 * 1024);
  for (let i = 0; i < bigData.length; i += 1) bigData[i] = i & 0xff;

  const files = [
    {path: "Init/Game.xtx", sizeBytes: smallData.length},
    {path: "dwq/bg.gpk", sizeBytes: bigData.length},
  ];
  const calls = [];
  const vfs = new ContentIoVfs(files, (id, offset, out) => {
    calls.push({id, offset, len: out.length});
    const src = id === 0 ? smallData : bigData;
    out.set(src.subarray(offset, offset + out.length));
    return out.length;
  });

  // Case-insensitive lookup
  const initEntry = vfs.findEntry("init", "game.xtx");
  assert.ok(initEntry);
  assert.equal(initEntry.fileId, 0);

  // Small file read twice -> cached on second read
  const b1 = vfs.readRelativeBytes("init/game.xtx");
  const b2 = vfs.readRelativeBytes("INIT/GAME.XTX");
  assert.deepEqual(b1, smallData);
  assert.deepEqual(b2, smallData);
  assert.equal(calls.length, 1);
  assert.equal(vfs.stats.cacheHits, 1);

  // Large file bounded range read -> never reads whole file
  const slice = new Uint8Array(128);
  const n = vfs.readRange(1, bigData.length, 4096, slice);
  assert.equal(n, 128);
  assert.deepEqual(slice, bigData.subarray(4096, 4096 + 128));
  assert.equal(calls.length, 2);
  assert.equal(calls[1].len, 128);

  // Past EOF returns 0 cleanly
  assert.equal(vfs.readRange(1, bigData.length, bigData.length, slice), 0);
});
