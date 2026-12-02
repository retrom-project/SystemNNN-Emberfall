// Retrom SystemNNN text decoder/encoder (GPL-2.0-only).
// Ports SjisTunnelDecoder.java + GameTextDecoder.java (CP932 + sjis_ext.bin tunnel
// + uif_config.json substitution) and adds generic GBK / Big5 / UTF-8 / auto support.

const MAX_MAPPINGS = 0x3b * 0x3a;
const MAX_LEGACY_CONFIG_MAPPINGS = 0x3b * 0x3b;
const MAX_INPUT_BYTES = 4 * 1024 * 1024;
const AVOID = [9, 10, 13, 32, 44];
const LEGACY_CONFIG_AVOID = [9, 10, 13, 32];
const WIDE_KANA =
  "。「」、・ヲァィゥェォャュョッーアイウエオカキクケコサシスセソ" +
  "タチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワン゛゜";

const cp932Strict = new TextDecoder("shift_jis", {fatal: true});
const cp932Loose = new TextDecoder("shift_jis", {fatal: false});
const gbkStrict = new TextDecoder("gbk", {fatal: true});
const gbkLoose = new TextDecoder("gbk", {fatal: false});
const big5Strict = new TextDecoder("big5", {fatal: true});
const big5Loose = new TextDecoder("big5", {fatal: false});
const utf8Strict = new TextDecoder("utf-8", {fatal: true});
const utf8Loose = new TextDecoder("utf-8", {fatal: false});

// Lazy reverse lookup tables for encoding Unicode codepoints back to CP932 / GBK.
let cp932EncodeTable = null;
let gbkEncodeTable = null;

function buildCp932EncodeTable() {
  if (cp932EncodeTable) return cp932EncodeTable;
  const map = new Map();
  const pair = new Uint8Array(2);
  for (let hi = 0x81; hi <= 0xfc; hi += 1) {
    if (hi >= 0xa0 && hi <= 0xdf) continue;
    pair[0] = hi;
    for (let lo = 0x40; lo <= 0xfc; lo += 1) {
      if (lo === 0x7f) continue;
      pair[1] = lo;
      try {
        const ch = cp932Strict.decode(pair);
        if (ch.length === 1) {
          const cp = ch.codePointAt(0);
          if (!map.has(cp)) map.set(cp, Uint8Array.of(hi, lo));
        }
      } catch {}
    }
  }
  cp932EncodeTable = map;
  return map;
}

function buildGbkEncodeTable() {
  if (gbkEncodeTable) return gbkEncodeTable;
  const map = new Map();
  const pair = new Uint8Array(2);
  for (let hi = 0x81; hi <= 0xfe; hi += 1) {
    pair[0] = hi;
    for (let lo = 0x40; lo <= 0xfe; lo += 1) {
      if (lo === 0x7f) continue;
      pair[1] = lo;
      try {
        const ch = gbkStrict.decode(pair);
        if (ch.length === 1) {
          const cp = ch.codePointAt(0);
          if (!map.has(cp)) map.set(cp, Uint8Array.of(hi, lo));
        }
      } catch {}
    }
  }
  gbkEncodeTable = map;
  return map;
}

export function encodeCp932Filename(utf8Text) {
  if (typeof utf8Text !== "string") return null;
  const out = [];
  for (const ch of utf8Text) {
    const cp = ch.codePointAt(0);
    if (cp <= 0x7f) {
      out.push(cp);
    } else if (cp >= 0xff61 && cp <= 0xff9f) {
      out.push(0xa1 + (cp - 0xff61));
    } else {
      const table = buildCp932EncodeTable();
      const bytes = table.get(cp);
      if (!bytes) return null;
      out.push(bytes[0], bytes[1]);
    }
  }
  return new Uint8Array(out);
}

export function fullWidthName(value) {
  let out = "";
  for (let i = 0; i < value.length; i += 1) {
    const ch = value[i];
    const code = ch.charCodeAt(0);
    if (ch === " ") out += "\u3000";
    else if (ch === '"') out += "\u201d";
    else if (ch === "'") out += "\u2019";
    else if (ch === "\\") out += "\uffe5";
    else if (ch === "`") out += "\u2018";
    else if (code >= 0x21 && code <= 0x7e) out += String.fromCharCode(code + 0xfee0);
    else if (code >= 0xff61 && code <= 0xff9f) out += WIDE_KANA[code - 0xff61];
    else out += ch;
  }
  return out;
}

export class SjisTunnelDecoder {
  constructor(utf16leMapping, avoid = AVOID, maximum = MAX_MAPPINGS) {
    this.avoid = avoid;
    this.rowWidth = 0x3f - avoid.length;
    const raw = utf16leMapping || new Uint8Array(0);
    if ((raw.length & 1) !== 0 || raw.length > maximum * 2) {
      throw new Error("Invalid sjis_ext.bin byte length");
    }
    this.mapping = new Uint16Array(raw.length / 2);
    for (let i = 0; i < this.mapping.length; i += 1) {
      const v = raw[i * 2] | (raw[i * 2 + 1] << 8);
      if (v === 0 || (v >= 0xd800 && v <= 0xdfff)) {
        throw new Error("Invalid sjis_ext.bin codepoint");
      }
      this.mapping[i] = v;
    }
  }

  static legacyConfiguration(utf16leMapping) {
    return new SjisTunnelDecoder(utf16leMapping, LEGACY_CONFIG_AVOID, MAX_LEGACY_CONFIG_MAPPINGS);
  }

  decode(input, fatal = true) {
    if (!input || input.length > MAX_INPUT_BYTES) {
      throw new Error("Text input exceeds limit or is missing");
    }
    const decoder = fatal ? cp932Strict : cp932Loose;
    let out = "";
    let i = 0;
    let ordinaryStart = 0;
    const flush = end => {
      if (end > ordinaryStart) {
        out += decoder.decode(input.subarray(ordinaryStart, end));
      }
    };
    while (i < input.length) {
      const high = input[i];
      if (high < 0x80 || (high >= 0xa1 && high <= 0xdf)) {
        flush(i);
        out += String.fromCharCode(high < 0x80 ? high : 0xff61 + high - 0xa1);
        i += 1;
        ordinaryStart = i;
        continue;
      }
      if (high === 0x80 || high === 0xa0 || high >= 0xfd) {
        flush(i);
        out += String.fromCharCode(high === 0x80 ? 0x80 : high === 0xa0 ? 0xf8f0 : 0xf8f1 + high - 0xfd);
        i += 1;
        ordinaryStart = i;
        continue;
      }
      const lead = (high >= 0x81 && high < 0xa0) || (high >= 0xe0 && high < 0xfd);
      if (!lead) {
        i += 1;
        continue;
      }
      if (i + 1 >= input.length) {
        if (fatal) throw new Error("Truncated CP932 character");
        flush(i);
        out += "\ufffd";
        ordinaryStart = input.length;
        break;
      }
      const low = input[i + 1];
      if (low < 0x40) {
        if (low === 0 || this.avoid.includes(low)) {
          if (fatal) throw new Error("Invalid tunnel low byte");
          flush(i);
          out += "\ufffd";
          i += 2;
          ordinaryStart = i;
          continue;
        }
        flush(i);
        const highIndex = high < 0xa0 ? high - 0x81 : 0x1f + high - 0xe0;
        let lowIndex = low;
        for (let at = this.avoid.length - 1; at >= 0; at -= 1) {
          if (lowIndex > this.avoid[at]) lowIndex -= 1;
        }
        const mappingIndex = highIndex * this.rowWidth + lowIndex - 1;
        if (mappingIndex < 0 || mappingIndex >= this.mapping.length) {
          if (fatal) throw new Error("Tunnel pair has no mapping entry");
          out += "\ufffd";
        } else {
          out += String.fromCharCode(this.mapping[mappingIndex]);
        }
        i += 2;
        ordinaryStart = i;
      } else {
        i += 2;
      }
    }
    flush(input.length);
    return out;
  }

  encodeCharacter(point) {
    if (point <= 0 || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) return null;
    if (point <= 0x80) return Uint8Array.of(point);
    if (point >= 0xff61 && point <= 0xff9f) return Uint8Array.of(0xa1 + point - 0xff61);
    if (point === 0xf8f0) return Uint8Array.of(0xa0);
    if (point >= 0xf8f1 && point <= 0xf8f3) return Uint8Array.of(0xfd + point - 0xf8f1);
    const table = buildCp932EncodeTable();
    const mapped = table.get(point);
    if (mapped) return mapped;
    for (let index = 0; index < this.mapping.length; index += 1) {
      if (this.mapping[index] !== point) continue;
      const row = Math.floor(index / this.rowWidth);
      let low = (index % this.rowWidth) + 1;
      for (const excluded of this.avoid) {
        if (low >= excluded) low += 1;
      }
      return Uint8Array.of(row < 0x1f ? 0x81 + row : 0xe0 + row - 0x1f, low);
    }
    return null;
  }
}

// Generic byte classifier distinguishing CP932 vs GBK when textEncoding === "auto" and no tunnel exists.
function scoreDecodedText(text) {
  let score = 0;
  let halfKanaRun = 0;
  for (let i = 0; i < text.length; i += 1) {
    const c = text.charCodeAt(i);
    if (c === 0xfffd) {
      score -= 40;
      halfKanaRun = 0;
      continue;
    }
    if ((c >= 0x3040 && c <= 0x30ff)) {
      // Hiragana & full-width Katakana (strong signal for Japanese CP932)
      score += 5;
      halfKanaRun = 0;
    } else if (c >= 0x4e00 && c <= 0x9fff) {
      // Common CJK unified ideographs
      score += 3;
      halfKanaRun = 0;
    } else if (
      (c >= 0x3000 && c <= 0x303f) ||
      (c >= 0xff01 && c <= 0xff60) ||
      (c >= 0x2010 && c <= 0x203b)
    ) {
      // Full-width CJK & general literary punctuation (。、「」！？…—― etc.)
      score += 4;
      halfKanaRun = 0;
    } else if (c >= 0xff61 && c <= 0xff9f) {
      // Half-width katakana: long runs are almost always misdecoded GBK bytes (0xA1-0xDF)
      halfKanaRun += 1;
      score -= halfKanaRun >= 2 ? 6 : 1;
    } else if (c >= 0xe000 && c <= 0xf8ff) {
      // Private use area -> almost certainly wrong encoding
      score -= 12;
      halfKanaRun = 0;
    } else {
      halfKanaRun = 0;
    }
  }
  return score;
}

function scoreGbkByteDistribution(bytes) {
  let score = 0;
  for (let i = 0; i < bytes.length;) {
    const b0 = bytes[i];
    if (b0 < 0x80) {
      i += 1;
      continue;
    }
    if (i + 1 >= bytes.length) break;
    const b1 = bytes[i + 1];
    if (b0 >= 0xa1 && b0 <= 0xf7 && b1 >= 0xa1 && b1 <= 0xfe) {
      // Standard GB2312 Simplified Chinese plane
      score += 2;
    } else if (b0 >= 0x81 && b0 <= 0xa0) {
      // GBK/3-4 rare extension plane (overlaps Shift-JIS punctuation/kana/JIS1)
      score -= 5;
    }
    i += 2;
  }
  return score;
}

export function classifyAutoEncoding(bytes) {
  let hasNonAscii = false;
  for (let i = 0; i < bytes.length; i += 1) {
    if (bytes[i] >= 0x80) {
      hasNonAscii = true;
      break;
    }
  }
  if (!hasNonAscii) return "cp932";

  // Check strict UTF-8 (only if multi-byte sequences actually appear and decode cleanly)
  let validUtf8 = false;
  try {
    const u = utf8Strict.decode(bytes);
    if (u.length > 0 && !u.includes("\ufffd")) validUtf8 = true;
  } catch {}

  let cp932Valid = false;
  let cp932Text = "";
  try {
    cp932Text = cp932Strict.decode(bytes);
    cp932Valid = true;
  } catch {
    cp932Text = cp932Loose.decode(bytes);
  }

  let gbkValid = false;
  let gbkText = "";
  try {
    gbkText = gbkStrict.decode(bytes);
    gbkValid = true;
  } catch {
    gbkText = gbkLoose.decode(bytes);
  }

  if (validUtf8 && !cp932Valid && !gbkValid) return "utf8";
  if (gbkValid && !cp932Valid) return "gbk";
  if (cp932Valid && !gbkValid) return "cp932";

  const cpScore = scoreDecodedText(cp932Text) + (cp932Valid ? 4 : -10);
  const gbkScore = scoreDecodedText(gbkText) + scoreGbkByteDistribution(bytes) + (gbkValid ? 4 : -10);
  if (gbkScore > cpScore + 4) return "gbk";
  return "cp932";
}

export class GameTextDecoder {
  constructor(tunnelBytes, uifBytes, mode = "auto") {
    this.mode = mode || "auto";
    this.hasTunnel = Boolean(tunnelBytes && tunnelBytes.length > 0);
    this.sjis = new SjisTunnelDecoder(tunnelBytes || new Uint8Array(0));
    this.configuration = SjisTunnelDecoder.legacyConfiguration(tunnelBytes || new Uint8Array(0));
    this.substitutions = new Map();
    this.inverseSubstitutions = new Map();
    this.hasUif = false;

    if (uifBytes && uifBytes.length > 0) {
      const text = utf8Strict.decode(uifBytes).replace(/^\ufeff/, "");
      const parsed = JSON.parse(text);
      const section = parsed?.character_substitution;
      if (section && section.enable === true) {
        const from = [...String(section.source_characters || "")].map(c => c.codePointAt(0));
        const to = [...String(section.target_characters || "")].map(c => c.codePointAt(0));
        if (from.length !== to.length) throw new Error("UIF character substitution lengths differ");
        for (let i = 0; i < from.length; i += 1) {
          this.substitutions.set(from[i], to[i]);
          if (this.inverseSubstitutions.has(to[i])) this.inverseSubstitutions.set(to[i], -1);
          else this.inverseSubstitutions.set(to[i], from[i]);
        }
        this.hasUif = this.substitutions.size > 0;
      }
    }
  }

  static fromVfs(vfs, mode = "auto") {
    const tunnel = vfs.readRelativeBytes("sjis_ext.bin", 2 * MAX_LEGACY_CONFIG_MAPPINGS);
    const uif = vfs.readRelativeBytes("uif_config.json", 1024 * 1024);
    return new GameTextDecoder(tunnel, uif, mode);
  }

  substitute(text) {
    if (this.substitutions.size === 0) return text;
    let out = "";
    for (const ch of text) {
      const cp = ch.codePointAt(0);
      const rep = this.substitutions.get(cp);
      out += rep === undefined ? ch : String.fromCodePoint(rep);
    }
    return out;
  }

  decode(bytes, {configuration = false} = {}) {
    if (!bytes || bytes.length === 0) return "";
    const raw = bytes instanceof Uint8Array ? bytes : new Uint8Array(bytes);
    if (this.mode === "gbk") return this.substitute(gbkLoose.decode(raw));
    if (this.mode === "big5") return this.substitute(big5Loose.decode(raw));
    if (this.mode === "utf8") return this.substitute(utf8Loose.decode(raw));
    if (this.mode === "cp932" || this.hasTunnel || this.hasUif) {
      const dec = configuration ? this.configuration : this.sjis;
      try {
        return this.substitute(dec.decode(raw, true));
      } catch {
        return this.substitute(dec.decode(raw, false));
      }
    }
    // mode === "auto" without sjis_ext.bin / uif_config.json
    const detected = classifyAutoEncoding(raw);
    if (detected === "gbk") return this.substitute(gbkLoose.decode(raw));
    if (detected === "utf8") return this.substitute(utf8Loose.decode(raw));
    const dec = configuration ? this.configuration : this.sjis;
    try {
      return this.substitute(dec.decode(raw, true));
    } catch {
      return this.substitute(dec.decode(raw, false));
    }
  }

  decodeConfiguration(bytes) {
    return this.decode(bytes, {configuration: true});
  }

  encodeInput(input, maxBytes) {
    if (typeof input !== "string" || maxBytes < 0 || maxBytes > MAX_INPUT_BYTES) {
      throw new Error("Invalid input length limit");
    }
    const out = [];
    for (const ch of input) {
      const point = ch.codePointAt(0);
      if (point < 0x20 || (point >= 0x7f && point <= 0x9f) || (point >= 0xd800 && point <= 0xdfff)) {
        throw new Error("Unsupported control character");
      }
      let encoded = null;
      if (this.mode === "gbk") {
        if (point <= 0x7f) encoded = Uint8Array.of(point);
        else encoded = buildGbkEncodeTable().get(point) || null;
      } else if (this.mode === "utf8") {
        encoded = new TextEncoder().encode(ch);
      } else {
        const source = this.inverseSubstitutions.get(point);
        if (source !== undefined && source < 0) {
          throw new Error("Ambiguous substituted character");
        }
        if (source !== undefined && source >= 0x20) {
          encoded = this.sjis.encodeCharacter(source);
        }
        if (!encoded && (this.substitutions.get(point) ?? point) === point) {
          encoded = this.sjis.encodeCharacter(point);
        }
      }
      if (!encoded) {
        throw new Error(`Unsupported character: ${ch}`);
      }
      if (out.length + encoded.length > maxBytes) {
        throw new Error(`Input exceeds ${maxBytes} bytes`);
      }
      for (let i = 0; i < encoded.length; i += 1) out.push(encoded[i]);
    }
    return new Uint8Array(out);
  }
}

export function base64ToBytes(b64) {
  if (!b64) return new Uint8Array(0);
  const bin = atob(b64);
  const out = new Uint8Array(bin.length);
  for (let i = 0; i < bin.length; i += 1) out[i] = bin.charCodeAt(i);
  return out;
}

export function bytesToBase64(bytes) {
  let str = "";
  for (let i = 0; i < bytes.length; i += 8192) {
    str += String.fromCharCode(...bytes.subarray(i, i + 8192));
  }
  return btoa(str);
}

export function latin1ToBytes(str) {
  const out = new Uint8Array(str.length);
  for (let i = 0; i < str.length; i += 1) out[i] = str.charCodeAt(i) & 0xff;
  return out;
}
