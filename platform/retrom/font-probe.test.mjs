import test from "node:test";
import assert from "node:assert/strict";
import fs from "node:fs";
import path from "node:path";
import {fileURLToPath} from "node:url";
import {
  discoverBundledFontEntries,
  fontCoversSimplifiedChinese,
  GAME_FONT_FAMILY,
  HOST_FONT_FAMILY,
  PINNED_REGULAR_WEIGHT,
  probeSfntFont,
  resolveFontStack,
  SC_COVERAGE_PROBE,
} from "./font-probe.mjs";
import {ContentIoVfs} from "./vfs.mjs";
import {UiConfig} from "./ui-assets.mjs";

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, "../..");

// ---- Minimal synthetic SFNT (TTF / OTF / TTC / fvar) builder for deterministic tests ----
function buildCmapFormat4(codepoints) {
  const sorted = [...new Set(codepoints.filter(cp => cp >= 0 && cp < 0xffff))].sort((a, b) => a - b);
  const segCount = sorted.length + 1;
  const segCountX2 = segCount * 2;
  let searchRange = 2;
  let entrySelector = 0;
  while (searchRange * 2 <= segCountX2) {
    searchRange *= 2;
    entrySelector += 1;
  }
  const rangeShift = segCountX2 - searchRange;

  const subLen = 14 + segCount * 8 + 2;
  const buf = new Uint8Array(12 + subLen);
  const view = new DataView(buf.buffer);
  // cmap header: version=0, numTables=1
  view.setUint16(0, 0, false);
  view.setUint16(2, 1, false);
  // encoding record: platformID=3 (Windows), encodingID=1 (Unicode BMP), offset=12
  view.setUint16(4, 3, false);
  view.setUint16(6, 1, false);
  view.setUint32(8, 12, false);

  const s = 12;
  view.setUint16(s + 0, 4, false);
  view.setUint16(s + 2, subLen, false);
  view.setUint16(s + 4, 0, false);
  view.setUint16(s + 6, segCountX2, false);
  view.setUint16(s + 8, searchRange, false);
  view.setUint16(s + 10, entrySelector, false);
  view.setUint16(s + 12, rangeShift, false);

  let pos = s + 14;
  for (const cp of sorted) {
    view.setUint16(pos, cp, false);
    pos += 2;
  }
  view.setUint16(pos, 0xffff, false);
  pos += 2;
  view.setUint16(pos, 0, false); // reservedPad
  pos += 2;
  for (const cp of sorted) {
    view.setUint16(pos, cp, false);
    pos += 2;
  }
  view.setUint16(pos, 0xffff, false);
  pos += 2;
  for (let i = 0; i < sorted.length; i += 1) {
    const gid = i + 1;
    const delta = (gid - sorted[i]) & 0xffff;
    view.setUint16(pos, delta, false);
    pos += 2;
  }
  view.setUint16(pos, 1, false);
  pos += 2;
  for (let i = 0; i < segCount; i += 1) {
    view.setUint16(pos, 0, false);
    pos += 2;
  }
  return buf;
}

function buildCmapFormat12(codepoints) {
  const sorted = [...new Set(codepoints)].sort((a, b) => a - b);
  const subLen = 16 + sorted.length * 12;
  const buf = new Uint8Array(12 + subLen);
  const view = new DataView(buf.buffer);
  view.setUint16(0, 0, false);
  view.setUint16(2, 1, false);
  view.setUint16(4, 3, false);
  view.setUint16(6, 10, false); // Windows Unicode full repertoire
  view.setUint32(8, 12, false);

  const s = 12;
  view.setUint16(s + 0, 12, false);
  view.setUint16(s + 2, 0, false);
  view.setUint32(s + 4, subLen, false);
  view.setUint32(s + 8, 0, false);
  view.setUint32(s + 12, sorted.length, false);
  for (let i = 0; i < sorted.length; i += 1) {
    const g = s + 16 + i * 12;
    view.setUint32(g + 0, sorted[i], false);
    view.setUint32(g + 4, sorted[i], false);
    view.setUint32(g + 8, i + 1, false);
  }
  return buf;
}

function buildFvarWght(minW, defaultW, maxW) {
  const buf = new Uint8Array(16 + 20);
  const view = new DataView(buf.buffer);
  view.setUint16(0, 1, false); // majorVersion
  view.setUint16(2, 0, false); // minorVersion
  view.setUint16(4, 16, false); // axesArrayOffset
  view.setUint16(6, 2, false); // reserved
  view.setUint16(8, 1, false); // axisCount
  view.setUint16(10, 20, false); // axisSize
  view.setUint16(12, 0, false); // instanceCount
  view.setUint16(14, 0, false); // instanceSize
  buf.set([0x77, 0x67, 0x68, 0x74], 16); // "wght"
  view.setInt32(20, Math.round(minW * 65536), false);
  view.setInt32(24, Math.round(defaultW * 65536), false);
  view.setInt32(28, Math.round(maxW * 65536), false);
  view.setUint16(32, 0, false);
  view.setUint16(34, 256, false);
  return buf;
}

function buildSyntheticSfnt({sfntTag = "ttf", cmapFormat = 4, codepoints = [], wght = null} = {}) {
  const tables = [
    ["cmap", cmapFormat === 12 ? buildCmapFormat12(codepoints) : buildCmapFormat4(codepoints)],
  ];
  if (wght) {
    tables.push(["fvar", buildFvarWght(wght.min, wght.defaultValue, wght.max)]);
  }
  tables.sort((a, b) => (a[0] < b[0] ? -1 : 1));

  const headerSize = 12 + tables.length * 16;
  let total = headerSize;
  const offsets = [];
  for (const [, data] of tables) {
    offsets.push(total);
    total += (data.length + 3) & ~3;
  }
  const out = new Uint8Array(total);
  const view = new DataView(out.buffer);
  if (sfntTag === "otf") {
    out.set([0x4f, 0x54, 0x54, 0x4f], 0); // OTTO
  } else {
    view.setUint32(0, 0x00010000, false);
  }
  view.setUint16(4, tables.length, false);

  for (let i = 0; i < tables.length; i += 1) {
    const [tag, data] = tables[i];
    const rec = 12 + i * 16;
    for (let j = 0; j < 4; j += 1) out[rec + j] = tag.charCodeAt(j);
    view.setUint32(rec + 8, offsets[i], false);
    view.setUint32(rec + 12, data.length, false);
    out.set(data, offsets[i]);
  }
  return out;
}

function buildSyntheticTtc(faces) {
  const ttcHeaderSize = 12 + faces.length * 4;
  let total = ttcHeaderSize;
  const faceOffsets = [];
  for (const f of faces) {
    faceOffsets.push(total);
    total += (f.length + 3) & ~3;
  }
  const out = new Uint8Array(total);
  const view = new DataView(out.buffer);
  out.set([0x74, 0x74, 0x63, 0x66], 0); // "ttcf"
  view.setUint16(4, 1, false);
  view.setUint16(6, 0, false);
  view.setUint32(8, faces.length, false);
  for (let i = 0; i < faces.length; i += 1) {
    const base = faceOffsets[i];
    view.setUint32(12 + i * 4, base, false);
    out.set(faces[i], base);
    // Adjust inner SFNT table offsets to be relative to TTC start (as required by OpenType TTC spec)
    const numTables = view.getUint16(base + 4, false);
    for (let t = 0; t < numTables; t += 1) {
      const rec = base + 12 + t * 16;
      const relOff = view.getUint32(rec + 8, false);
      view.setUint32(rec + 8, base + relOff, false);
    }
  }
  return out;
}

test("SC_COVERAGE_PROBE matches exact canonical 24 Simplified Chinese codepoints", () => {
  const expected = [..."这们说没对让还进给过会来着里么为种样点头鲷邋遢骤"].map(c => c.codePointAt(0));
  assert.equal(SC_COVERAGE_PROBE.length, 24);
  assert.deepEqual([...SC_COVERAGE_PROBE], expected);
});

test("probeSfntFont distinguishes full SC, JP-only, and partial subsets missing 鲷/邋/遢/骤 across TTF/OTF/TTC", () => {
  const jpOnlyCodepoints = [..."あいうえおアイウエオ日本語漢字テストABC123"].map(c => c.codePointAt(0));
  const fullScCodepoints = [...jpOnlyCodepoints, ...SC_COVERAGE_PROBE];

  // 1. Full SC TTF (Format 4 cmap)
  const fullScTtf = buildSyntheticSfnt({sfntTag: "ttf", cmapFormat: 4, codepoints: fullScCodepoints});
  const fullProbe = probeSfntFont(fullScTtf);
  assert.equal(fullProbe.valid, true);
  assert.equal(fullProbe.format, "ttf");
  assert.equal(fullProbe.coversSc, true);
  assert.deepEqual(fullProbe.missingScProbe, []);
  assert.equal(fontCoversSimplifiedChinese(fullScTtf), true);

  // 2. JP-only TTF
  const jpTtf = buildSyntheticSfnt({sfntTag: "ttf", cmapFormat: 4, codepoints: jpOnlyCodepoints});
  const jpProbe = probeSfntFont(jpTtf);
  assert.equal(jpProbe.valid, true);
  assert.equal(jpProbe.coversSc, false);
  assert.ok(jpProbe.missingScProbe.length >= 20);

  // 3. Partial SC subset: has first 20 common chars (这..头), missing 鲷(9CB7)/邋(908B)/遢(9062)/骤(9AA4)
  const missingTail4 = buildSyntheticSfnt({
    sfntTag: "ttf",
    cmapFormat: 4,
    codepoints: SC_COVERAGE_PROBE.slice(0, 20),
  });
  const tail4Probe = probeSfntFont(missingTail4);
  assert.equal(tail4Probe.valid, true);
  assert.equal(tail4Probe.coversSc, false);
  assert.deepEqual(tail4Probe.missingScProbe, [0x9cb7, 0x908b, 0x9062, 0x9aa4]);

  // 4. Individual single-character misses for 鲷, 邋, 遢, 骤
  for (const dropped of [0x9cb7, 0x908b, 0x9062, 0x9aa4]) {
    const partial = buildSyntheticSfnt({
      sfntTag: "ttf",
      cmapFormat: 4,
      codepoints: SC_COVERAGE_PROBE.filter(cp => cp !== dropped),
    });
    const p = probeSfntFont(partial);
    assert.equal(p.coversSc, false, `missing U+${dropped.toString(16)} must fail SC probe`);
    assert.deepEqual(p.missingScProbe, [dropped]);
  }

  // 5. OpenType CFF (OTTO) with Format 12 cmap
  const fullScOtf = buildSyntheticSfnt({sfntTag: "otf", cmapFormat: 12, codepoints: fullScCodepoints});
  const otfProbe = probeSfntFont(fullScOtf);
  assert.equal(otfProbe.valid, true);
  assert.equal(otfProbe.format, "otf");
  assert.equal(otfProbe.coversSc, true);

  const partialOtf = buildSyntheticSfnt({
    sfntTag: "otf",
    cmapFormat: 12,
    codepoints: SC_COVERAGE_PROBE.filter(cp => cp !== 0x9aa4),
  });
  assert.equal(probeSfntFont(partialOtf).coversSc, false);

  // 6. TrueType Collection (TTC)
  const ttcJpFirst = buildSyntheticTtc([jpTtf, fullScTtf]);
  const ttc0 = probeSfntFont(ttcJpFirst, {faceIndex: 0});
  assert.equal(ttc0.valid, true);
  assert.equal(ttc0.format, "ttc");
  assert.equal(ttc0.faceCount, 2);
  assert.equal(ttc0.coversSc, false);
  const ttc1 = probeSfntFont(ttcJpFirst, {faceIndex: 1});
  assert.equal(ttc1.valid, true);
  assert.equal(ttc1.coversSc, true);

  const ttcScFirst = buildSyntheticTtc([fullScTtf, jpTtf]);
  assert.equal(probeSfntFont(ttcScFirst).coversSc, true);
});

test("probeSfntFont extracts variable font fvar wght range and pins regular weight to 400.0", () => {
  const varFont = buildSyntheticSfnt({
    sfntTag: "ttf",
    cmapFormat: 4,
    codepoints: SC_COVERAGE_PROBE,
    wght: {min: 100, defaultValue: 100, max: 900},
  });
  const probe = probeSfntFont(varFont);
  assert.equal(probe.valid, true);
  assert.equal(probe.coversSc, true);
  assert.deepEqual(probe.variableWeight, {min: 100, defaultValue: 100, max: 900});
  assert.equal(probe.pinnedRegularWeight, PINNED_REGULAR_WEIGHT);
  assert.deepEqual(probe.fontFaceDescriptors, {weight: "100 900"});

  const staticFont = buildSyntheticSfnt({sfntTag: "ttf", cmapFormat: 4, codepoints: SC_COVERAGE_PROBE});
  const staticProbe = probeSfntFont(staticFont);
  assert.equal(staticProbe.variableWeight, null);
  assert.deepEqual(staticProbe.fontFaceDescriptors, {});
  assert.equal(staticProbe.pinnedRegularWeight, 400);
});

test("probeSfntFont safely rejects malformed or truncated font data", () => {
  for (const bad of [null, undefined, new Uint8Array(0), new Uint8Array([0, 1, 2, 3]), new TextEncoder().encode("not a font file")]) {
    const res = probeSfntFont(bad);
    assert.equal(res.valid, false);
    assert.equal(res.coversSc, false);
  }
});

test("resolveFontStack enforces font_priority SC preservation vs host CJK switch policy", () => {
  // fontPriority=true + full SC game font -> preserve game font primary, host CJK fallback
  const keepSc = resolveFontStack({hasGameFont: true, gameFontCoversSc: true, fontPriority: true});
  assert.equal(keepSc.primary, GAME_FONT_FAMILY);
  assert.equal(keepSc.usesGameFontPrimary, true);
  assert.equal(keepSc.switchedToHostFallback, false);
  assert.ok(keepSc.fontFamily.startsWith(`"${GAME_FONT_FAMILY}", "${HOST_FONT_FAMILY}"`));

  // fontPriority=true + JP-only / subset game font -> switch to host CJK primary
  const switchHost = resolveFontStack({hasGameFont: true, gameFontCoversSc: false, fontPriority: true});
  assert.equal(switchHost.primary, HOST_FONT_FAMILY);
  assert.equal(switchHost.usesGameFontPrimary, false);
  assert.equal(switchHost.switchedToHostFallback, true);
  assert.ok(switchHost.fontFamily.startsWith(`"${HOST_FONT_FAMILY}"`));

  // fontPriority=false + JP-only game font -> keep game font primary with host fallback
  const noPrio = resolveFontStack({hasGameFont: true, gameFontCoversSc: false, fontPriority: false});
  assert.equal(noPrio.primary, GAME_FONT_FAMILY);
  assert.equal(noPrio.usesGameFontPrimary, true);
  assert.equal(noPrio.switchedToHostFallback, false);

  // No game font -> host CJK primary
  const hostOnly = resolveFontStack({hasGameFont: false, gameFontCoversSc: false, fontPriority: true});
  assert.equal(hostOnly.primary, HOST_FONT_FAMILY);
  assert.equal(hostOnly.usesGameFontPrimary, false);
});

test("discoverBundledFontEntries finds and prioritizes game-bundled TTF/OTF/TTC files in VFS", () => {
  const files = [
    {path: "spt/sys.spt", sizeBytes: 128},
    {path: "data/extra/fallback.otf", sizeBytes: 1024},
    {path: "fonts/custom.ttf", sizeBytes: 2048},
    {path: "init/explicit.ttc", sizeBytes: 4096},
  ];
  const vfs = new ContentIoVfs(files, () => 0);
  const gameCfg = new UiConfig(new Map([["fontfilename", "explicit.ttc"]]));

  const ordered = discoverBundledFontEntries(vfs, [gameCfg]);
  assert.deepEqual(
    ordered.map(e => e.path),
    ["init/explicit.ttc", "fonts/custom.ttf", "data/extra/fallback.otf"],
  );
});

// Verify real bundled NotoSansSC[wght].ttf when available in the local workspace cache
function findLocalNotoSansSc() {
  let cur = repoRoot;
  for (let i = 0; i < 6; i += 1) {
    for (const rel of [
      "dist/retrom-inputs/font/NotoSansSC.ttf",
      "project/retrom-core/siglus_rs/dist/retrom-inputs/font/NotoSansSC.ttf",
      "project/retrom-core/SystemNNN-Emberfall/dist/retrom-inputs/font/NotoSansSC.ttf",
    ]) {
      const cand = path.join(cur, rel);
      if (fs.existsSync(cand)) return cand;
    }
    const parent = path.dirname(cur);
    if (parent === cur) break;
    cur = parent;
  }
  return null;
}

const localNotoPath = findLocalNotoSansSc();
test("real bundled NotoSansSC[wght].ttf covers all 24 SC probe chars, anomaly string, and pins wght=400.0", {
  skip: !localNotoPath,
}, () => {
  const bytes = fs.readFileSync(localNotoPath);
  const probe = probeSfntFont(bytes);
  assert.equal(probe.valid, true);
  assert.equal(probe.coversSc, true);
  assert.deepEqual(probe.missingScProbe, []);
  assert.ok(probe.variableWeight, "expected variable font fvar wght axis");
  assert.equal(probe.variableWeight.defaultValue, 100);
  assert.equal(probe.pinnedRegularWeight, 400);
  assert.equal(probe.fontFaceDescriptors.weight, "100 900");
  for (const ch of "【Retrom实测】鲷鱼烧·邋遢·骤") {
    assert.equal(probe.hasCodepoint(ch.codePointAt(0)), true, `missing glyph for '${ch}'`);
  }
});
