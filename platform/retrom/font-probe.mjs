// Retrom SystemNNN SFNT/TTC Simplified Chinese font coverage probe & font_priority resolver (GPL-2.0-only).
// Probes TTF/OTF/TTC Unicode cmap tables against the canonical 24-char SC_COVERAGE_PROBE
// and extracts variable font `fvar` `wght` ranges so Canvas2D / FontFace pins regular weight (400.0)
// instead of falling back to Thin (100.0) or synthetic faux-bold.

export const HOST_FONT_FAMILY = "RetromSystemNNN";
export const GAME_FONT_FAMILY = "RetromSystemNNNGame";
export const FALLBACK_FONT_FAMILIES = '"Noto Sans SC", "Noto Sans JP", sans-serif';
export const DEFAULT_FONT_FAMILY = `"${HOST_FONT_FAMILY}", ${FALLBACK_FONT_FAMILIES}`;
export const PINNED_REGULAR_WEIGHT = 400;

const MAX_FONT_BYTES = 64 * 1024 * 1024;
const FONT_EXTENSIONS = [".ttf", ".otf", ".ttc"];

// Canonical 24-codepoint Simplified Chinese coverage probe shared across all Retrom VN cores.
export const SC_COVERAGE_PROBE = Object.freeze([
  0x8fd9, // 这
  0x4eec, // 们
  0x8bf4, // 说
  0x6ca1, // 没
  0x5bf9, // 对
  0x8ba9, // 让
  0x8fd8, // 还
  0x8fdb, // 进
  0x7ed9, // 给
  0x8fc7, // 过
  0x4f1a, // 会
  0x6765, // 来
  0x7740, // 着
  0x91cc, // 里
  0x4e48, // 么
  0x4e3a, // 为
  0x79cd, // 种
  0x6837, // 样
  0x70b9, // 点
  0x5934, // 头
  0x9cb7, // 鲷
  0x908b, // 邋
  0x9062, // 遢
  0x9aa4, // 骤
]);

function readTag(bytes, offset) {
  if (offset + 4 > bytes.byteLength) return "";
  return String.fromCharCode(bytes[offset], bytes[offset + 1], bytes[offset + 2], bytes[offset + 3]);
}

function asUint8Array(raw) {
  if (!raw) return null;
  if (raw instanceof Uint8Array) return raw;
  if (ArrayBuffer.isView(raw)) return new Uint8Array(raw.buffer, raw.byteOffset, raw.byteLength);
  if (raw instanceof ArrayBuffer || Object.prototype.toString.call(raw) === "[object ArrayBuffer]") {
    return new Uint8Array(raw);
  }
  return null;
}

function resolveFaceHeader(bytes, view, faceIndex = 0) {
  if (bytes.byteLength < 12) return null;
  const tag = readTag(bytes, 0);
  const sfntVersion = view.getUint32(0, false);

  if (tag === "ttcf") {
    if (bytes.byteLength < 12) return null;
    const major = view.getUint16(4, false);
    if (major !== 1 && major !== 2) return null;
    const numFonts = view.getUint32(8, false);
    if (numFonts === 0 || numFonts > 4096) return null;
    if (faceIndex < 0 || faceIndex >= numFonts) return null;
    const offsetPos = 12 + faceIndex * 4;
    if (offsetPos + 4 > bytes.byteLength) return null;
    const faceOffset = view.getUint32(offsetPos, false);
    if (faceOffset + 12 > bytes.byteLength) return null;
    const innerVer = view.getUint32(faceOffset, false);
    const innerTag = readTag(bytes, faceOffset);
    if (innerVer !== 0x00010000 && innerTag !== "OTTO" && innerTag !== "true") return null;
    return {format: "ttc", faceOffset, faceCount: numFonts};
  }

  if (sfntVersion === 0x00010000 || tag === "true") {
    return {format: "ttf", faceOffset: 0, faceCount: 1};
  }
  if (tag === "OTTO") {
    return {format: "otf", faceOffset: 0, faceCount: 1};
  }
  return null;
}

function parseTableDirectory(bytes, view, faceOffset) {
  if (faceOffset + 12 > bytes.byteLength) return null;
  const numTables = view.getUint16(faceOffset + 4, false);
  if (numTables === 0 || numTables > 512) return null;
  const dirEnd = faceOffset + 12 + numTables * 16;
  if (dirEnd > bytes.byteLength) return null;

  const tables = new Map();
  for (let i = 0; i < numTables; i += 1) {
    const rec = faceOffset + 12 + i * 16;
    const tag = readTag(bytes, rec);
    const offset = view.getUint32(rec + 8, false);
    const length = view.getUint32(rec + 12, false);
    if (offset + length <= bytes.byteLength) {
      tables.set(tag, {offset, length});
    }
  }
  return tables;
}

function lookupFormat4(view, subOffset, subLimit, cp) {
  if (cp > 0xffff || subOffset + 14 > subLimit) return 0;
  const segCountX2 = view.getUint16(subOffset + 6, false);
  if (segCountX2 === 0 || (segCountX2 & 1) !== 0) return 0;
  const segCount = segCountX2 >>> 1;
  const endCodesStart = subOffset + 14;
  const startCodesStart = endCodesStart + segCountX2 + 2;
  const idDeltaStart = startCodesStart + segCountX2;
  const idRangeOffsetStart = idDeltaStart + segCountX2;
  if (idRangeOffsetStart + segCountX2 > subLimit) return 0;

  let lo = 0;
  let hi = segCount - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >>> 1;
    const endCode = view.getUint16(endCodesStart + mid * 2, false);
    if (cp > endCode) {
      lo = mid + 1;
    } else {
      const startCode = view.getUint16(startCodesStart + mid * 2, false);
      if (cp < startCode) {
        hi = mid - 1;
      } else {
        const idRangeOffsetPos = idRangeOffsetStart + mid * 2;
        const idRangeOffset = view.getUint16(idRangeOffsetPos, false);
        const idDelta = view.getInt16(idDeltaStart + mid * 2, false);
        if (idRangeOffset === 0) {
          return (cp + idDelta) & 0xffff;
        }
        const glyphPtr = idRangeOffsetPos + idRangeOffset + (cp - startCode) * 2;
        if (glyphPtr + 2 > subLimit) return 0;
        const gid = view.getUint16(glyphPtr, false);
        if (gid === 0) return 0;
        return (gid + idDelta) & 0xffff;
      }
    }
  }
  return 0;
}

function lookupFormat12(view, subOffset, subLimit, cp) {
  if (subOffset + 16 > subLimit) return 0;
  const numGroups = view.getUint32(subOffset + 12, false);
  const groupsStart = subOffset + 16;
  if (groupsStart + numGroups * 12 > subLimit) return 0;

  let lo = 0;
  let hi = numGroups - 1;
  while (lo <= hi) {
    const mid = (lo + hi) >>> 1;
    const gOff = groupsStart + mid * 12;
    const startChar = view.getUint32(gOff, false);
    const endChar = view.getUint32(gOff + 4, false);
    if (cp < startChar) {
      hi = mid - 1;
    } else if (cp > endChar) {
      lo = mid + 1;
    } else {
      const startGlyph = view.getUint32(gOff + 8, false);
      return startGlyph + (cp - startChar);
    }
  }
  return 0;
}

function lookupFormat6(view, subOffset, subLimit, cp) {
  if (cp > 0xffff || subOffset + 10 > subLimit) return 0;
  const firstCode = view.getUint16(subOffset + 6, false);
  const entryCount = view.getUint16(subOffset + 8, false);
  if (subOffset + 10 + entryCount * 2 > subLimit) return 0;
  if (cp < firstCode || cp >= firstCode + entryCount) return 0;
  return view.getUint16(subOffset + 10 + (cp - firstCode) * 2, false);
}

function lookupFormat0(bytes, subOffset, subLimit, cp) {
  if (cp > 0xff || subOffset + 262 > subLimit) return 0;
  return bytes[subOffset + 6 + cp];
}

function subtablePriority(platformId, encodingId, format) {
  if (format === 12) {
    if (platformId === 3 && encodingId === 10) return 100;
    if (platformId === 0 && (encodingId === 4 || encodingId === 6)) return 95;
    if (platformId === 0) return 90;
    return 0;
  }
  if (format === 4) {
    if (platformId === 3 && encodingId === 1) return 80;
    if (platformId === 0 && encodingId === 3) return 75;
    if (platformId === 0) return 70;
    return 0;
  }
  if (format === 6 && (platformId === 0 || (platformId === 3 && encodingId === 1))) return 40;
  if (format === 0 && platformId === 0) return 20;
  return 0;
}

function selectUnicodeCmap(bytes, view, cmapTable) {
  if (!cmapTable || cmapTable.length < 4) return null;
  const base = cmapTable.offset;
  const end = base + cmapTable.length;
  const numTables = view.getUint16(base + 2, false);
  if (base + 4 + numTables * 8 > end) return null;

  let best = null;
  for (let i = 0; i < numTables; i += 1) {
    const rec = base + 4 + i * 8;
    const platformId = view.getUint16(rec, false);
    const encodingId = view.getUint16(rec + 2, false);
    const relOffset = view.getUint32(rec + 4, false);
    const subOffset = base + relOffset;
    if (subOffset + 4 > end) continue;
    const format = view.getUint16(subOffset, false);
    const prio = subtablePriority(platformId, encodingId, format);
    if (prio <= 0) continue;

    let subLength = 0;
    if (format === 12) {
      if (subOffset + 12 > end) continue;
      subLength = view.getUint32(subOffset + 4, false);
    } else {
      subLength = view.getUint16(subOffset + 2, false);
    }
    const subLimit = Math.min(end, subOffset + Math.max(4, subLength));
    if (!best || prio > best.prio) {
      best = {prio, format, subOffset, subLimit};
    }
  }
  if (!best) return null;

  return cp => {
    if (best.format === 12) return lookupFormat12(view, best.subOffset, best.subLimit, cp);
    if (best.format === 4) return lookupFormat4(view, best.subOffset, best.subLimit, cp);
    if (best.format === 6) return lookupFormat6(view, best.subOffset, best.subLimit, cp);
    if (best.format === 0) return lookupFormat0(bytes, best.subOffset, best.subLimit, cp);
    return 0;
  };
}

function parseVariableWeightAxis(bytes, view, fvarTable) {
  if (!fvarTable || fvarTable.length < 16) return null;
  const base = fvarTable.offset;
  const end = base + fvarTable.length;
  const major = view.getUint16(base, false);
  if (major !== 1) return null;
  const axesOffset = view.getUint16(base + 4, false);
  const axisCount = view.getUint16(base + 8, false);
  const axisSize = view.getUint16(base + 10, false);
  if (axisSize < 20 || axisCount === 0 || axisCount > 64) return null;
  const axesStart = base + axesOffset;
  if (axesStart + axisCount * axisSize > end) return null;

  for (let i = 0; i < axisCount; i += 1) {
    const off = axesStart + i * axisSize;
    if (readTag(bytes, off) === "wght") {
      const min = view.getInt32(off + 4, false) / 65536;
      const defaultValue = view.getInt32(off + 8, false) / 65536;
      const max = view.getInt32(off + 12, false) / 65536;
      if (Number.isFinite(min) && Number.isFinite(max) && max >= min && max > 0) {
        return {min, defaultValue, max};
      }
    }
  }
  return null;
}

/**
 * Inspect TTF/OTF/TTC font bytes:
 * - Validates SFNT container & Unicode cmap
 * - Checks coverage of all 24 canonical `SC_COVERAGE_PROBE` characters
 * - Detects variable font `fvar` `wght` axis and computes `FontFace` descriptors
 *   that pin regular rendering to `wght=400.0` (never Thin default 100.0 or faux-bold).
 */
export function probeSfntFont(rawBytes, {faceIndex = 0} = {}) {
  const invalid = {
    valid: false,
    format: null,
    faceCount: 0,
    coversSc: false,
    missingScProbe: [...SC_COVERAGE_PROBE],
    variableWeight: null,
    pinnedRegularWeight: PINNED_REGULAR_WEIGHT,
    fontFaceDescriptors: {},
    hasCodepoint: () => false,
  };
  const bytes = asUint8Array(rawBytes);
  if (!bytes || bytes.byteLength < 12 || bytes.byteLength > MAX_FONT_BYTES) {
    return invalid;
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const header = resolveFaceHeader(bytes, view, faceIndex);
  if (!header) return invalid;

  const tables = parseTableDirectory(bytes, view, header.faceOffset);
  if (!tables) return invalid;

  const lookup = selectUnicodeCmap(bytes, view, tables.get("cmap"));
  if (!lookup) return invalid;

  const missingScProbe = [];
  for (const cp of SC_COVERAGE_PROBE) {
    if (lookup(cp) === 0) missingScProbe.push(cp);
  }

  const variableWeight = parseVariableWeightAxis(bytes, view, tables.get("fvar"));
  let pinnedRegularWeight = PINNED_REGULAR_WEIGHT;
  const fontFaceDescriptors = {};
  if (variableWeight) {
    const minW = Math.max(1, Math.min(1000, Math.round(variableWeight.min)));
    const maxW = Math.max(minW, Math.min(1000, Math.round(variableWeight.max)));
    pinnedRegularWeight = Math.max(minW, Math.min(maxW, PINNED_REGULAR_WEIGHT));
    fontFaceDescriptors.weight = minW === maxW ? String(minW) : `${minW} ${maxW}`;
  }

  return {
    valid: true,
    format: header.format,
    faceCount: header.faceCount,
    coversSc: missingScProbe.length === 0,
    missingScProbe,
    variableWeight,
    pinnedRegularWeight,
    fontFaceDescriptors,
    hasCodepoint: cp => lookup(cp) !== 0,
  };
}

export function fontCoversSimplifiedChinese(rawBytes, options = {}) {
  return probeSfntFont(rawBytes, options).coversSc;
}

/**
 * Resolve Canvas2D font stack according to unified `font_priority` rules:
 * - Under `fontPriority=true`: preserve game-bundled font iff all 24 `SC_COVERAGE_PROBE`
 *   chars are covered (with host CJK font as per-glyph fallback); otherwise switch to host
 *   CJK fallback font as primary.
 * - Under `fontPriority=false`: keep game-bundled font primary when present (with host CJK
 *   as per-glyph fallback).
 */
export function resolveFontStack({
  hasGameFont = false,
  gameFontCoversSc = false,
  fontPriority = false,
  hostFamily = HOST_FONT_FAMILY,
  gameFamily = GAME_FONT_FAMILY,
} = {}) {
  const preserveGame = Boolean(hasGameFont) && (!fontPriority || Boolean(gameFontCoversSc));
  if (preserveGame) {
    return {
      primary: gameFamily,
      fontFamily: `"${gameFamily}", "${hostFamily}", ${FALLBACK_FONT_FAMILIES}`,
      usesGameFontPrimary: true,
      switchedToHostFallback: false,
    };
  }
  const switched = Boolean(hasGameFont) && Boolean(fontPriority) && !gameFontCoversSc;
  return {
    primary: hostFamily,
    fontFamily: hasGameFont
      ? `"${hostFamily}", "${gameFamily}", ${FALLBACK_FONT_FAMILIES}`
      : `"${hostFamily}", ${FALLBACK_FONT_FAMILIES}`,
    usesGameFontPrimary: false,
    switchedToHostFallback: switched,
  };
}

function isFontFilename(pathStr) {
  const low = String(pathStr || "").toLowerCase();
  return FONT_EXTENSIONS.some(ext => low.endsWith(ext));
}

function fontPathRank(pathStr) {
  const low = String(pathStr || "").replace(/\\/g, "/").replace(/^\/+/, "").toLowerCase();
  const depth = low.split("/").length - 1;
  if (depth === 0) return 0;
  if (low.startsWith("font/") || low.startsWith("fonts/")) return 1;
  if (low.startsWith("init/") || low.startsWith("init2/")) return 2;
  return 3 + depth;
}

/**
 * Discover candidate game-bundled TTF/OTF/TTC font entries in `ContentIoVfs`,
 * prioritizing any font file explicitly named in `game.xtx` / `printmessage.xtx`,
 * followed by deterministic path order.
 */
export function discoverBundledFontEntries(vfs, configs = []) {
  if (!vfs) return [];
  const results = [];
  const seenIds = new Set();

  const pushEntry = entry => {
    if (!entry || entry.kind !== "file" || entry.sizeBytes <= 0 || entry.sizeBytes > MAX_FONT_BYTES) return;
    if (seenIds.has(entry.fileId)) return;
    seenIds.add(entry.fileId);
    results.push(entry);
  };

  // 1. Check explicit font filename keys in SystemNNN init configs if present
  const configKeys = ["fontfilename", "filenamefont", "fontfile", "ttffilename", "fontpath"];
  for (const cfg of configs) {
    if (!cfg || typeof cfg.value !== "function") continue;
    for (const key of configKeys) {
      const val = cfg.value(key, "").trim();
      if (!val || !isFontFilename(val)) continue;
      pushEntry(vfs.findEntry(val));
      pushEntry(vfs.findEntry("font", val));
      pushEntry(vfs.findEntry("fonts", val));
      pushEntry(vfs.findEntry("init", val));
    }
  }

  // 2. Scan VFS file index for any bundled .ttf / .otf / .ttc files
  const scanned = [];
  for (let id = 0; id < (vfs.files?.length || 0); id += 1) {
    const file = vfs.files[id];
    if (!file || !isFontFilename(file.path)) continue;
    if (file.sizeBytes <= 0 || file.sizeBytes > MAX_FONT_BYTES) continue;
    const entry = vfs.findEntry(file.path);
    if (entry && entry.kind === "file" && !seenIds.has(entry.fileId)) {
      scanned.push(entry);
    }
  }
  scanned.sort((a, b) => {
    const rankDiff = fontPathRank(a.path) - fontPathRank(b.path);
    if (rankDiff !== 0) return rankDiff;
    return a.path.toLowerCase().localeCompare(b.path.toLowerCase());
  });
  for (const entry of scanned) pushEntry(entry);

  return results;
}
