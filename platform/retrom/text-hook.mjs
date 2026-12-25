// Retrom SystemNNN RTXTTHK1 zero-latency external TextHook (GPL-2.0-only).
// Decodes the engine-agnostic RTXTTHK1 binary dictionary and resolves speaker,
// dialogue, choice, backlog, modal, and save-summary strings while preserving
// SystemNNN inline control/formatting codes (#R/#W/etc., ruby, emphasis).

export const TEXT_HOOK_MAGIC = "RTXTTHK1";
export const TEXT_HOOK_VERSION = 1;
export const TEXT_HOOK_FLAG_FONT_PRIORITY = 1 << 0;

const MAGIC_BYTES = Object.freeze([0x52, 0x54, 0x58, 0x54, 0x54, 0x48, 0x4b, 0x31]);
const MAX_TEXT_HOOK_BYTES = 64 * 1024 * 1024;
const MAX_SECTION_ENTRIES = 2_000_000;
const MAX_STRING_BYTES = 1024 * 1024;
const MAX_TRANSLATED_OUTPUTS = 16384;

const utf8FatalDecoder = new TextDecoder("utf-8", {fatal: true, ignoreBOM: false});
const utf8Encoder = new TextEncoder();
const objectToString = Object.prototype.toString;

const COLOR_TAG_CHARS = new Set([
  "B", "U", "R", "P", "G", "C", "Y", "W", "O",
  "\u9ed2", "\u9752", "\u8d64", "\u7d2b", "\u7dd1", "\u6c34", "\u9ec4", "\u767d", "\u6a59",
]);

const WHITESPACE_CHAR = /\s/;

/**
 * Cross-realm-safe normalization of an optional `RTXTTHK1` payload.
 * Accepts `Uint8Array`, any `ArrayBufferView`, `ArrayBuffer`, `null`, or `undefined`.
 * Treats empty (0-byte) buffers as `null` (hook disabled).
 * Throws `Error("SYSTEMNNN_TEXT_HOOK_INVALID")` on invalid types.
 */
export function normalizeTextHookBytes(raw) {
  if (raw == null) return null;
  if (raw instanceof ArrayBuffer || Reflect.apply(objectToString, raw, []) === "[object ArrayBuffer]") {
    if (raw.byteLength === 0) return null;
    return new Uint8Array(raw).slice();
  }
  if (ArrayBuffer.isView(raw)) {
    if (raw.byteLength === 0) return null;
    return new Uint8Array(raw.buffer, raw.byteOffset, raw.byteLength).slice();
  }
  throw new Error("SYSTEMNNN_TEXT_HOOK_INVALID");
}

function readSection(bytes, view, offset, label) {
  if (offset + 4 > bytes.byteLength) {
    throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: truncated ${label} count`);
  }
  const count = view.getUint32(offset, true);
  if (count > MAX_SECTION_ENTRIES) {
    throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${label} count ${count} exceeds limit`);
  }
  let pos = offset + 4;
  const map = new Map();
  for (let i = 0; i < count; i += 1) {
    if (pos + 4 > bytes.byteLength) {
      throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: truncated ${label}[${i}] key length`);
    }
    const keyLen = view.getUint32(pos, true);
    pos += 4;
    if (keyLen > MAX_STRING_BYTES || pos + keyLen + 4 > bytes.byteLength) {
      throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${label}[${i}] key length ${keyLen} out of bounds`);
    }
    let key;
    try {
      key = utf8FatalDecoder.decode(bytes.subarray(pos, pos + keyLen));
    } catch {
      throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${label}[${i}] key is invalid UTF-8`);
    }
    pos += keyLen;
    const valLen = view.getUint32(pos, true);
    pos += 4;
    if (valLen > MAX_STRING_BYTES || pos + valLen > bytes.byteLength) {
      throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${label}[${i}] value length ${valLen} out of bounds`);
    }
    let value;
    try {
      value = utf8FatalDecoder.decode(bytes.subarray(pos, pos + valLen));
    } catch {
      throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${label}[${i}] value is invalid UTF-8`);
    }
    pos += valLen;
    map.set(key, value);
  }
  return {map, nextOffset: pos};
}

/**
 * Strictly decode and validate an `RTXTTHK1` binary dictionary.
 */
export function decodeTextHookBinary(bytes) {
  if (!(bytes instanceof Uint8Array)) {
    throw new Error("SYSTEMNNN_TEXT_HOOK_INVALID: requires Uint8Array");
  }
  if (bytes.byteLength < 28 || bytes.byteLength > MAX_TEXT_HOOK_BYTES) {
    throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: payload size ${bytes.byteLength} out of bounds`);
  }
  for (let i = 0; i < MAGIC_BYTES.length; i += 1) {
    if (bytes[i] !== MAGIC_BYTES[i]) {
      throw new Error("SYSTEMNNN_TEXT_HOOK_INVALID: invalid magic");
    }
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength);
  const version = view.getUint32(8, true);
  if (version !== TEXT_HOOK_VERSION) {
    throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: unsupported version ${version}`);
  }
  const flags = view.getUint32(12, true);
  const fontPriority = (flags & TEXT_HOOK_FLAG_FONT_PRIORITY) !== 0;

  let pos = 16;
  const speakers = readSection(bytes, view, pos, "speakers");
  pos = speakers.nextOffset;
  const byId = readSection(bytes, view, pos, "byId");
  pos = byId.nextOffset;
  const byText = readSection(bytes, view, pos, "byText");
  pos = byText.nextOffset;
  if (pos !== bytes.byteLength) {
    throw new Error(`SYSTEMNNN_TEXT_HOOK_INVALID: ${bytes.byteLength - pos} trailing bytes`);
  }

  return {
    version,
    fontPriority,
    speakers: speakers.map,
    byId: byId.map,
    byText: byText.map,
  };
}

function encodeSectionEntries(entries) {
  const list = entries instanceof Map ? [...entries.entries()] : Object.entries(entries || {});
  list.sort((a, b) => (a[0] < b[0] ? -1 : a[0] > b[0] ? 1 : 0));
  const pairs = [];
  let byteLength = 4;
  for (const [key, val] of list) {
    const kBytes = utf8Encoder.encode(String(key));
    const vBytes = utf8Encoder.encode(String(val));
    byteLength += 8 + kBytes.byteLength + vBytes.byteLength;
    pairs.push([kBytes, vBytes]);
  }
  return {pairs, byteLength};
}

function writeSectionEntries(out, view, offset, pairs) {
  view.setUint32(offset, pairs.length, true);
  let pos = offset + 4;
  for (const [kBytes, vBytes] of pairs) {
    view.setUint32(pos, kBytes.byteLength, true);
    pos += 4;
    out.set(kBytes, pos);
    pos += kBytes.byteLength;
    view.setUint32(pos, vBytes.byteLength, true);
    pos += 4;
    out.set(vBytes, pos);
    pos += vBytes.byteLength;
  }
  return pos;
}

/**
 * Encode an `RTXTTHK1` binary dictionary (matches retrom-runtime `encodeRetromTextHookBinary`).
 */
export function encodeTextHookBinary({fontPriority = true, speakers = {}, byId = {}, byText = {}} = {}) {
  const sp = encodeSectionEntries(speakers);
  const id = encodeSectionEntries(byId);
  const tx = encodeSectionEntries(byText);
  const totalBytes = 16 + sp.byteLength + id.byteLength + tx.byteLength;
  const out = new Uint8Array(totalBytes);
  out.set(MAGIC_BYTES, 0);
  const view = new DataView(out.buffer);
  view.setUint32(8, TEXT_HOOK_VERSION, true);
  view.setUint32(12, fontPriority ? TEXT_HOOK_FLAG_FONT_PRIORITY : 0, true);
  let pos = 16;
  pos = writeSectionEntries(out, view, pos, sp.pairs);
  pos = writeSectionEntries(out, view, pos, id.pairs);
  writeSectionEntries(out, view, pos, tx.pairs);
  return out;
}

function splitOuterWhitespace(text) {
  const trimmedStart = text.trimStart();
  const prefixLen = text.length - trimmedStart.length;
  const trimmed = trimmedStart.trimEnd();
  const suffixStart = prefixLen + trimmed.length;
  return [text.slice(0, prefixLen), trimmed, text.slice(suffixStart)];
}

function stripSpeakerBrackets(text) {
  if (text.length <= 2 || !text.startsWith("\u3010") || !text.endsWith("\u3011")) return null;
  const inner = text.slice(1, -1);
  if (inner.includes("\u3010") || inner.includes("\u3011")) return null;
  return inner;
}

function matchSystemNnnControlTag(text, at, singleByte = false) {
  if (at + 1 >= text.length || text[at] !== "#") return 0;
  const cmd = text[at + 1];
  if (COLOR_TAG_CHARS.has(cmd)) return 2;
  if (cmd === "]" || cmd === "\uff3d") return 2;
  if (cmd === "c" || cmd === "\u732b") return 2;
  // Also recognize singleByte-agnostic ruby/emphasis when matching inline tags
  const isRuby = cmd === "[" || cmd === "\uff3b";
  const isEmphasis = cmd === "." || cmd === "\u5f37";
  if (isRuby || isEmphasis) {
    const close = (cmd === "[" || cmd === ".") ? "]" : "\uff3d";
    let start = at + 2;
    if (isRuby) {
      if (start >= text.length) return 0;
      const d = text.charCodeAt(start);
      const count = d >= 49 && d <= 57 ? d - 48 : d - 0xff10;
      if (count < 1 || count > 9) return 0;
      start += 1;
    }
    let end = start;
    let glyphs = 0;
    while (end < text.length && glyphs < 100) {
      const ch = String.fromCodePoint(text.codePointAt(end));
      if (ch === close || ch === "\n" || ch === "\r") break;
      end += ch.length;
      glyphs += 1;
    }
    if (glyphs > 0 && glyphs < 100 && end < text.length && text[end] === close) {
      return end + 1 - at;
    }
  }
  void singleByte;
  return 0;
}

function matchOuterTagLength(text, at) {
  if (at + 1 >= text.length || text[at] !== "#") return 0;
  const cmd = text[at + 1];
  if (COLOR_TAG_CHARS.has(cmd) || cmd === "]" || cmd === "\uff3d" || cmd === "c" || cmd === "\u732b") {
    return 2;
  }
  return 0;
}

/**
 * Peel leading and trailing whitespace and SystemNNN color/control tags
 * (`#R`, `#W`, `#赤`, `#白`, `#c`, `#猫`, `#]`, `#］`) while leaving interior text untouched.
 */
export function splitSystemNnnOuterTags(text, singleByte = false) {
  const len = text.length;
  let leadEnd = 0;
  while (leadEnd < len) {
    if (WHITESPACE_CHAR.test(text[leadEnd])) {
      leadEnd += 1;
      continue;
    }
    const tagLen = matchOuterTagLength(text, leadEnd);
    if (tagLen > 0) {
      leadEnd += tagLen;
      continue;
    }
    break;
  }
  if (leadEnd >= len) return [text, "", ""];

  let contentEnd = leadEnd;
  let i = leadEnd;
  while (i < len) {
    if (WHITESPACE_CHAR.test(text[i])) {
      i += 1;
      continue;
    }
    const outerLen = matchOuterTagLength(text, i);
    if (outerLen > 0) {
      i += outerLen;
      continue;
    }
    const inlineLen = matchSystemNnnControlTag(text, i, singleByte);
    if (inlineLen > 0) {
      i += inlineLen;
      contentEnd = i;
      continue;
    }
    const ch = String.fromCodePoint(text.codePointAt(i));
    i += ch.length;
    contentEnd = i;
  }
  return [text.slice(0, leadEnd), text.slice(leadEnd, contentEnd), text.slice(contentEnd)];
}

/**
 * Strip SystemNNN inline ruby (`#［２かんじ］`, `#[2kanji]`) and emphasis (`#強・・・］`, `#....]`)
 * annotations so translations keyed on plain base text match cleanly.
 */
export function stripSystemNnnRuby(text, singleByte = false) {
  if (!text || !text.includes("#")) return text;
  let out = "";
  for (let i = 0; i < text.length;) {
    if (text[i] === "#" && i + 1 < text.length) {
      const cmd = text[i + 1];
      if (cmd === "[" || cmd === "\uff3b" || cmd === "." || cmd === "\u5f37") {
        const tagLen = matchSystemNnnControlTag(text, i, singleByte);
        if (tagLen > 0) {
          i += tagLen;
          continue;
        }
      }
    }
    const ch = String.fromCodePoint(text.codePointAt(i));
    out += ch;
    i += ch.length;
  }
  return out;
}

function splitLineSegments(text) {
  const segments = [];
  const delimiters = [];
  let start = 0;
  let i = 0;
  while (i < text.length) {
    const ch = text[i];
    if (ch === "\r" || ch === "\n") {
      segments.push(text.slice(start, i));
      const delimStart = i;
      while (i < text.length && (text[i] === "\r" || text[i] === "\n")) {
        i += 1;
      }
      delimiters.push(text.slice(delimStart, i));
      start = i;
    } else {
      i += 1;
    }
  }
  if (delimiters.length === 0) return null;
  segments.push(text.slice(start));
  return {segments, delimiters};
}

function normalizeScriptKeys(script) {
  if (!script) return [];
  const raw = String(script);
  const slash = raw.replace(/\\/g, "/");
  const base = slash.includes("/") ? slash.slice(slash.lastIndexOf("/") + 1) : slash;
  const stem = base.replace(/\.[^.]+$/, "");
  const out = [];
  for (const candidate of [raw, slash, slash.toLowerCase(), base, base.toLowerCase(), stem, stem.toLowerCase()]) {
    if (candidate && !out.includes(candidate)) out.push(candidate);
  }
  return out;
}

export class SystemNnnTextHook {
  constructor({fontPriority = false, speakers = new Map(), byId = new Map(), byText = new Map()} = {}) {
    this.fontPriority = Boolean(fontPriority);
    this.speakers = speakers instanceof Map ? speakers : new Map(Object.entries(speakers || {}));
    this.byId = byId instanceof Map ? byId : new Map(Object.entries(byId || {}));
    this.byText = byText instanceof Map ? byText : new Map(Object.entries(byText || {}));
    this.hasTextRules = this.speakers.size > 0 || this.byId.size > 0 || this.byText.size > 0;
    this.active = this.hasTextRules || this.fontPriority;
    this.translatedOutputs = new Set();
  }

  static parse(raw) {
    const bytes = normalizeTextHookBytes(raw);
    if (!bytes) return null;
    return new SystemNnnTextHook(decodeTextHookBinary(bytes));
  }

  noteTranslated(output) {
    if (typeof output !== "string" || !output.length) return;
    const add = value => {
      if (!value.length || this.translatedOutputs.has(value)) return;
      this.translatedOutputs.add(value);
      if (this.translatedOutputs.size > MAX_TRANSLATED_OUTPUTS) {
        const oldest = this.translatedOutputs.values().next().value;
        if (oldest !== undefined) this.translatedOutputs.delete(oldest);
      }
    };
    add(output);
    const [, trimmed] = splitOuterWhitespace(output);
    if (trimmed && trimmed !== output) add(trimmed);
    const [, inner] = splitSystemNnnOuterTags(output);
    if (inner && inner !== output) add(inner);
    const bracketed = stripSpeakerBrackets(trimmed || output);
    if (bracketed) add(bracketed);
  }

  #lookupDirect(candidate, preferSpeaker) {
    const primary = preferSpeaker ? this.speakers : this.byText;
    const secondary = preferSpeaker ? this.byText : this.speakers;
    const first = primary.get(candidate);
    if (first !== undefined) return first;
    const second = secondary.get(candidate);
    if (second !== undefined) return second;
    const bracketed = stripSpeakerBrackets(candidate);
    if (bracketed !== null) {
      const mapped = this.speakers.get(bracketed);
      if (mapped !== undefined) return `\u3010${mapped}\u3011`;
    }
    return null;
  }

  #lookupNormalized(candidate, preferSpeaker) {
    const direct = this.#lookupDirect(candidate, preferSpeaker);
    if (direct !== null) return direct;
    if (candidate.includes("\r")) {
      const normalized = candidate.replace(/\r\n/g, "\n").replace(/\r/g, "\n");
      if (this.translatedOutputs.has(normalized)) return null;
      return this.#lookupDirect(normalized, preferSpeaker);
    }
    return null;
  }

  #resolveSingle(input, preferSpeaker, singleByte = false) {
    if (!input.length || this.translatedOutputs.has(input)) return null;

    const exact = this.#lookupNormalized(input, preferSpeaker);
    if (exact !== null) return exact;

    const [wsPre, trimmed, wsPost] = splitOuterWhitespace(input);
    if (!trimmed.length) return null;
    if (trimmed !== input) {
      if (this.translatedOutputs.has(trimmed)) return null;
      const mapped = this.#lookupNormalized(trimmed, preferSpeaker);
      if (mapped !== null) return wsPre + mapped + wsPost;
    }

    const [tagPre, inner, tagPost] = splitSystemNnnOuterTags(input, singleByte);
    if (!inner.length) return null;
    if (tagPre || tagPost) {
      if (this.translatedOutputs.has(inner)) return null;
      const mapped = this.#lookupNormalized(inner, preferSpeaker);
      if (mapped !== null) return tagPre + mapped + tagPost;
    }

    const core = tagPre || tagPost ? inner : trimmed;
    const outerPre = tagPre || tagPost ? tagPre : wsPre;
    const outerPost = tagPre || tagPost ? tagPost : wsPost;

    const stripped = stripSystemNnnRuby(core, singleByte);
    if (stripped !== core) {
      if (this.translatedOutputs.has(stripped)) return null;
      const mapped = this.#lookupNormalized(stripped, preferSpeaker);
      if (mapped !== null) return outerPre + mapped + outerPost;
    }

    // Unwrapped line fallback: SystemNNN .spt dialogue often hard-wraps mid-sentence with \r\n.
    if (!preferSpeaker && (core.includes("\n") || core.includes("\r"))) {
      const unwrapped = core.replace(/\r\n|\r|\n/g, "");
      if (unwrapped && unwrapped !== core && !this.translatedOutputs.has(unwrapped)) {
        const mapped = this.#lookupDirect(unwrapped, false);
        if (mapped !== null) return outerPre + mapped + outerPost;
      }
      if (stripped !== core) {
        const unwrappedStripped = stripped.replace(/\r\n|\r|\n/g, "");
        if (unwrappedStripped && !this.translatedOutputs.has(unwrappedStripped)) {
          const mapped = this.#lookupDirect(unwrappedStripped, false);
          if (mapped !== null) return outerPre + mapped + outerPost;
        }
      }
    }

    return null;
  }

  #lookupById(options) {
    if (!options || this.byId.size === 0) return undefined;
    if (options.id != null) {
      return this.byId.get(String(options.id));
    }
    if (options.script != null) {
      const scripts = normalizeScriptKeys(options.script);
      const indices = [];
      if (options.tableIndex != null) indices.push(String(options.tableIndex));
      if (options.line != null) indices.push(String(options.line));
      if (options.messageId != null && options.messageId > 0) indices.push(String(options.messageId));
      for (const sc of scripts) {
        for (const idx of indices) {
          const hit = this.byId.get(`${sc}\0${idx}`);
          if (hit !== undefined) return hit;
        }
      }
      return undefined;
    }
    if (options.line != null) {
      return this.byId.get(String(options.line));
    }
    return undefined;
  }

  #resolve(text, preferSpeaker, options = null) {
    if (!this.hasTextRules || typeof text !== "string" || !text.length) return null;
    if (this.translatedOutputs.has(text)) return null;
    const singleByte = Boolean(options?.singleByte);

    if (!preferSpeaker && options) {
      const byIdHit = this.#lookupById(options);
      if (byIdHit !== undefined) {
        this.noteTranslated(byIdHit);
        return byIdHit;
      }
    }

    const single = this.#resolveSingle(text, preferSpeaker, singleByte);
    if (single !== null) {
      this.noteTranslated(single);
      return single;
    }

    // APPEND / LPRINT prefix+tail split when prior text and appended line are translated separately
    if (!preferSpeaker && options?.appendPrefix && text.startsWith(options.appendPrefix)) {
      const prefix = options.appendPrefix;
      const tail = text.slice(prefix.length);
      if (prefix.length > 0 && tail.length > 0) {
        const mappedPrefix = this.resolveText(prefix, {singleByte});
        const mappedTail = this.resolveText(tail, {singleByte});
        if (mappedPrefix !== null || mappedTail !== null) {
          const joined = (mappedPrefix ?? prefix) + (mappedTail ?? tail);
          this.noteTranslated(joined);
          return joined;
        }
      }
    }

    // Multi-line segment fallback (e.g. LPRINT / APPEND concatenated lines)
    const [tagPre, inner, tagPost] = splitSystemNnnOuterTags(text, singleByte);
    if (!inner.length || this.translatedOutputs.has(inner)) return null;
    const split = splitLineSegments(inner);
    if (!split) return null;

    let anyMatched = false;
    const matchedSegments = [];
    let rebuilt = "";
    for (let i = 0; i < split.segments.length; i += 1) {
      const seg = split.segments[i];
      if (seg.length) {
        const translated = this.#resolveSingle(seg, preferSpeaker, singleByte);
        if (translated !== null) {
          anyMatched = true;
          matchedSegments.push(translated);
          rebuilt += translated;
        } else {
          rebuilt += seg;
        }
      }
      if (i < split.delimiters.length) rebuilt += split.delimiters[i];
    }
    if (!anyMatched) return null;

    const full = tagPre + rebuilt + tagPost;
    this.noteTranslated(full);
    for (const seg of matchedSegments) this.noteTranslated(seg);
    return full;
  }

  resolveText(text, options = null) {
    return this.#resolve(text, false, options);
  }

  resolveSpeaker(name, options = null) {
    return this.#resolve(name, true, options);
  }

  /**
   * Resolve a decoded SystemNNN dialogue frame (or backlog row).
   * Preserves `rawSpeaker` so `namecol.xtx` speaker color lookup stays accurate.
   */
  resolveDialogue({
    script = null,
    tableIndex = null,
    messageId = null,
    speaker = "",
    body = "",
    display = "",
    appendPrefix = "",
    singleByte = false,
  } = {}) {
    const rawSpeaker = speaker || "";
    if (!this.hasTextRules) {
      return {speaker: rawSpeaker, rawSpeaker, body: body || ""};
    }

    const mappedSpeaker = rawSpeaker ? this.resolveSpeaker(rawSpeaker, {singleByte}) : null;
    let outSpeaker = mappedSpeaker ?? rawSpeaker;

    const resolveOpts = {script, tableIndex, messageId, appendPrefix, singleByte};
    const mappedBody = body ? this.resolveText(body, resolveOpts) : null;
    if (mappedBody !== null) {
      return {speaker: outSpeaker, rawSpeaker, body: mappedBody};
    }

    // Fallback: raw .spt translation packs may map the full combined "speaker\r\nbody" block.
    if (rawSpeaker && display && display !== body) {
      const combined = this.resolveText(display, {script, tableIndex, messageId, singleByte});
      if (combined !== null) {
        const nl = combined.indexOf("\n");
        if (nl >= 0) {
          const first = combined.slice(0, nl).replace(/\r$/, "");
          const rest = combined.slice(nl + 1);
          if (mappedSpeaker === null && first) outSpeaker = first;
          return {speaker: outSpeaker, rawSpeaker, body: rest};
        }
        return {speaker: outSpeaker, rawSpeaker, body: combined};
      }
    }

    return {speaker: outSpeaker, rawSpeaker, body: body || ""};
  }
}
