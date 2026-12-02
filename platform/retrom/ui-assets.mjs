// Retrom SystemNNN UI configuration, sprite atlas & layout models (GPL-2.0-only).
// Faithful 1:1 behavioral port of GameUiAssets, ButtonArt, SpriteAnimation,
// MenuModeButton, DialogueLayout, DialogueStyle, DialogueMarkup,
// GameStoryControlsModel, OriginalSettingsModel, SaveSlots, and GalleryCatalog.

import {latin1ToBytes} from "./text-decoder.mjs";

export const clamp = (v, lo, hi) => Math.max(lo, Math.min(hi, v));

function trimAscii(value) {
  let start = 0;
  let end = value.length;
  while (start < end && (value[start] === " " || value[start] === "\t")) start += 1;
  while (end > start && (value[end - 1] === " " || value[end - 1] === "\t")) end -= 1;
  return value.slice(start, end);
}

export function imageKey(value) {
  const name = trimAscii(String(value || ""));
  let out = "";
  for (let i = 0; i < name.length; i += 1) {
    const c = name.charCodeAt(i);
    if (((c >= 0x81 && c <= 0x9f) || (c >= 0xe0 && c <= 0xfc)) && i + 1 < name.length) {
      const trail = name.charCodeAt(i + 1);
      if (trail >= 0x40 && trail <= 0xfc && trail !== 0x7f) {
        out += name[i] + name[i + 1];
        i += 1;
        continue;
      }
    }
    if (name[i] === "\\") out += "/";
    else if (c >= 65 && c <= 90) out += String.fromCharCode(c + 32);
    else out += name[i];
  }
  return out.endsWith(".dwq") ? out.slice(0, -4) : out;
}

export function systemImageKey(value) {
  const name = imageKey(value);
  return !name || name.includes("/") ? name : `sys/${name}`;
}

export class UiConfig {
  constructor(values = new Map(), decoder = null) {
    this.values = values;
    this.decoder = decoder;
  }

  has(name) {
    return this.values.has(String(name).toLowerCase());
  }

  value(name, fallback = "") {
    const v = this.values.get(String(name).toLowerCase());
    return v === undefined || v === "" ? fallback : v;
  }

  rawValue(name, fallback = "") {
    const v = this.values.get(String(name).toLowerCase());
    return v === undefined ? fallback : v;
  }

  number(name, fallback = 0) {
    const v = trimAscii(this.value(name, ""));
    if (!v) return fallback;
    let end = 0;
    while (end < v.length && v[end] !== " " && v[end] !== "\t") end += 1;
    const parsed = Number.parseInt(v.slice(0, end), 10);
    return Number.isNaN(parsed) ? fallback : parsed;
  }

  text(name, fallback = "") {
    const v = this.value(name, "");
    if (!v || !this.decoder) return fallback;
    try {
      return this.decoder.decodeConfiguration(latin1ToBytes(v));
    } catch {
      return fallback;
    }
  }

  imageNames(predicate = () => true) {
    const out = new Set();
    for (const [k, v] of this.values) {
      if (k.includes("filename") && predicate(k) && v) {
        out.add(systemImageKey(v));
      }
    }
    return out;
  }
}

export const EMPTY_CONFIG = new UiConfig();

export function readUiConfig(vfs, name, decoder = null) {
  if (!/^[A-Za-z0-9_]+$/.test(name)) return EMPTY_CONFIG;
  let entry = vfs.findEntry("init2", `${name}.fxf`);
  let encrypted = Boolean(entry);
  if (!entry) entry = vfs.findEntry("init", `${name}.xtx`);
  if (!entry) return new UiConfig(new Map(), decoder);
  return parseConfigBytes(vfs.readEntryBytes(entry, 1024 * 1024), encrypted, decoder);
}

export function parseConfigBytes(rawBytes, encrypted, decoder = null) {
  if (!rawBytes || rawBytes.length === 0) return new UiConfig(new Map(), decoder);
  const bytes = encrypted ? rawBytes.map(b => b ^ 0xff) : rawBytes;
  let text = "";
  for (let i = 0; i < bytes.length; i += 8192) {
    text += String.fromCharCode(...bytes.subarray(i, i + 8192));
  }
  const values = new Map();
  const lines = text.split(/\r\n|\n|\r/);
  for (let rawLine of lines) {
    const line = trimAscii(rawLine);
    let split = 0;
    while (split < line.length && line[split] !== " " && line[split] !== "\t") split += 1;
    if (split === line.length) continue;
    const field = line.slice(0, split);
    while (split < line.length && (line[split] === " " || line[split] === "\t")) split += 1;
    if (/^[A-Za-z0-9_]+$/.test(field)) {
      const k = field.toLowerCase();
      if (!values.has(k)) values.set(k, line.slice(split));
    }
  }
  return new UiConfig(values, decoder);
}

// Sprite bitmap wrapper retaining alpha channel for pixel-exact SystemNNN hit testing.
export class SpriteSurface {
  constructor(width, height, rgba) {
    this.width = width;
    this.height = height;
    this.rgba = rgba;
    this.canvas = null;
    if (typeof OffscreenCanvas === "function") {
      const off = new OffscreenCanvas(width, height);
      const ctx = off.getContext("2d");
      if (ctx) {
        const clamped = new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength);
        ctx.putImageData(new ImageData(clamped, width, height), 0, 0);
        this.canvas = off;
      }
    }
  }

  alphaAt(x, y) {
    const ix = Math.floor(x);
    const iy = Math.floor(y);
    if (ix < 0 || iy < 0 || ix >= this.width || iy >= this.height) return 0;
    return this.rgba[(iy * this.width + ix) * 4 + 3];
  }
}

export class SpriteAnimation {
  constructor(x, y, w, h, type, count, speed, horizontal) {
    this.x = x;
    this.y = y;
    this.w = Math.max(1, w);
    this.h = Math.max(1, h);
    this.horizontal = Boolean(horizontal);
    this.count = clamp(count, 1, 256);
    this.speed = clamp(speed, 1, 1000);
    this.pingPong = type === 3 || type === 4 || type === 7 || type === 8;
    this.limited = type === 2 || type === 4 || type === 6 || type === 8;
    this.blend = type >= 5;
  }

  static buttonStates(art, width, height) {
    return art.states.map(
      st => new SpriteAnimation(st.x, st.y, width, height, st.type, st.frames, st.speed, art.horizontal),
    );
  }

  cycle() {
    return this.pingPong ? Math.max(1, 2 * (this.count - 1)) : this.count;
  }

  active(frame) {
    return this.count > 1 && (!this.limited || frame < this.cycle() * this.speed);
  }

  pattern(n) {
    if (this.count === 1) return 0;
    return this.pingPong && n >= this.count ? 2 * (this.count - 1) - n : n;
  }

  rect(sprite, index) {
    if (!sprite || index < 0 || this.x < 0 || this.y < 0 || this.x >= sprite.width || this.y >= sprite.height) {
      return null;
    }
    let left = this.x;
    let top = this.y;
    if (this.horizontal) {
      const firstRow = Math.max(1, Math.floor((sprite.width - this.x) / this.w));
      if (index < firstRow) left += index * this.w;
      else {
        const cols = Math.max(1, Math.floor(sprite.width / this.w));
        const extra = index - firstRow;
        top += this.h * (1 + Math.floor(extra / cols));
        left = this.w * (extra % cols);
      }
    } else {
      const firstCol = Math.max(1, Math.floor((sprite.height - this.y) / this.h));
      if (index < firstCol) top += index * this.h;
      else {
        const rows = Math.max(1, Math.floor(sprite.height / this.h));
        const extra = index - firstCol;
        left += this.w * (1 + Math.floor(extra / rows));
        top = this.h * (extra % rows);
      }
    }
    if (left >= sprite.width || top >= sprite.height) return null;
    const rw = Math.min(this.w, sprite.width - left);
    const rh = Math.min(this.h, sprite.height - top);
    if (rw <= 0 || rh <= 0) return null;
    return {x: left, y: top, w: rw, h: rh};
  }

  hit(sprite, rx, ry) {
    const r = this.rect(sprite, 0);
    if (!r) return true;
    const px = r.x + clamp(Math.floor(rx * this.w), 0, this.w - 1);
    const py = r.y + clamp(Math.floor(ry * this.h), 0, this.h - 1);
    return px >= r.x && py >= r.y && px < r.x + r.w && py < r.y + r.h && sprite.alphaAt(px, py) !== 0;
  }

  draw(ctx, sprite, dx, dy, dw, dh, elapsed, alpha = 1) {
    if (!sprite?.canvas || alpha <= 0) return false;
    const cyc = this.cycle();
    const total = cyc * this.speed;
    const time = this.limited ? Math.min(Math.max(0, elapsed), total) : ((Math.max(0, elapsed) % total) + total) % total;
    const last = this.pingPong ? cyc : cyc - 1;
    const n = Math.floor(time / this.speed);
    const a = this.pattern(Math.min(last, n));
    const b = this.pattern(this.limited ? Math.min(last, n + 1) : (n + 1) % cyc);
    let rA = this.rect(sprite, a);
    if (!rA) {
      rA = this.rect(sprite, 0);
      if (!rA) return false;
    }
    const rB = this.blend && a !== b ? this.rect(sprite, b) : null;
    const mix = rB ? (time % this.speed) / this.speed : 0;

    ctx.save();
    if (mix > 0 && rB) {
      ctx.globalAlpha = alpha * (1 - mix);
      ctx.drawImage(sprite.canvas, rA.x, rA.y, rA.w, rA.h, dx, dy, (dw * rA.w) / this.w, (dh * rA.h) / this.h);
      ctx.globalAlpha = alpha * mix;
      ctx.drawImage(sprite.canvas, rB.x, rB.y, rB.w, rB.h, dx, dy, (dw * rB.w) / this.w, (dh * rB.h) / this.h);
    } else {
      ctx.globalAlpha = alpha;
      ctx.drawImage(sprite.canvas, rA.x, rA.y, rA.w, rA.h, dx, dy, (dw * rA.w) / this.w, (dh * rA.h) / this.h);
    }
    ctx.restore();
    return true;
  }
}

function cfgNum(cfg, key, fallback, suffix, def) {
  const v = cfg.number(`${key}${suffix}`, Number.NaN);
  if (!Number.isNaN(v)) return v;
  if (fallback) {
    const fb = cfg.number(`${fallback}${suffix}`, Number.NaN);
    if (!Number.isNaN(fb)) return fb;
  }
  return def;
}

export class ButtonArt {
  constructor(config, key, fallbackOrWidth = null, previous = null, resetSource = false) {
    if (typeof fallbackOrWidth === "number") {
      const width = fallbackOrWidth;
      this.image = config.value(`${key}FileName`, previous ? previous.image : "");
      this.horizontal = config.number(`${key}TateYoko`, previous?.horizontal ? 1 : 0) !== 0;
      this.states = [];
      let defaults = {x: 0, y: 0, type: 1, frames: 1, speed: 1};
      for (let i = 0; i < 4; i += 1) {
        const st = i + 1;
        const base = previous ? previous.states[i] : defaults;
        const x = !previous || resetSource ? width * i : base.x;
        const y = !previous || resetSource ? 0 : base.y;
        const next = {
          x: config.number(`${key}PicSrcX${st}`, x),
          y: config.number(`${key}PicSrcY${st}`, y),
          type: config.number(`${key}AnimeType${st}`, base.type),
          frames: config.number(`${key}AnimePattern${st}`, base.frames),
          speed: config.number(`${key}AnimeSpeed${st}`, base.speed),
        };
        this.states.push(next);
        defaults = next;
      }
    } else {
      const fb = fallbackOrWidth;
      this.image = config.value(`${key}FileName`, fb ? config.value(`${fb}FileName`, "") : "");
      this.horizontal = cfgNum(config, key, fb, "TateYoko", 0) !== 0;
      const normalX = cfgNum(config, key, fb, "PicSrcX1", 0);
      const normalY = cfgNum(config, key, fb, "PicSrcY1", 0);
      this.states = [];
      for (let i = 0; i < 4; i += 1) {
        const st = i + 1;
        this.states.push({
          x: cfgNum(config, key, fb, `PicSrcX${st}`, normalX),
          y: cfgNum(config, key, fb, `PicSrcY${st}`, st === 4 ? -1 : normalY),
          type: cfgNum(config, key, fb, `AnimeType${st}`, 1),
          frames: cfgNum(config, key, fb, `AnimePattern${st}`, 1),
          speed: cfgNum(config, key, fb, `AnimeSpeed${st}`, 1),
        });
      }
    }
  }
}

export class ButtonSetup {
  constructor(config, key, previous = null, resetSource = false) {
    this.width = clamp(config.number(`${key}SizeX`, previous ? previous.width : 16), 1, 4096);
    this.height = clamp(config.number(`${key}SizeY`, previous ? previous.height : 16), 1, 4096);
    this.art = new ButtonArt(config, key, this.width, previous ? previous.art : null, resetSource);
    this.clickTime = clamp(config.number(`${key}ClickTime`, previous ? previous.clickTime : 8), 0, 1000);
    const cue = n => (n > 0 ? n - 1 : -1);
    this.sound = cue(config.number(`${key}ClickSound`, previous ? previous.sound + 1 : 0));
    this.voice = cue(config.number(`${key}ClickVoice`, previous ? previous.voice + 1 : 0));
    this.hitX = config.number(`${key}CheckDeltaX`, previous ? previous.hitX : 0);
    this.hitY = config.number(`${key}CheckDeltaY`, previous ? previous.hitY : 0);
    this.hitPicX = config.number(`${key}CheckPicX`, previous ? previous.hitPicX : 0);
    this.hitPicY = config.number(`${key}CheckPicY`, previous ? previous.hitPicY : 0);
    this.hitWidth = config.number(`${key}CheckSizeX`, this.width);
    this.hitHeight = config.number(`${key}CheckSizeY`, this.height);
    this.pixelHit = config.number(`${key}PrintMode`, previous && !previous.pixelHit ? 0 : 2) !== 0;
  }
}

export function makeButtonSpec(config, key, fallback, w, h) {
  const art = new ButtonArt(config, key, fallback);
  return {
    image: art.image,
    states: SpriteAnimation.buttonStates(art, w, h),
    hitX: cfgNum(config, key, fallback, "CheckDeltaX", 0),
    hitY: cfgNum(config, key, fallback, "CheckDeltaY", 0),
    pixelHit: cfgNum(config, key, fallback, "PrintMode", 2) !== 0,
    hit: new SpriteAnimation(
      cfgNum(config, key, fallback, "CheckPicX", 0),
      cfgNum(config, key, fallback, "CheckPicY", 0),
      cfgNum(config, key, fallback, "CheckSizeX", w),
      cfgNum(config, key, fallback, "CheckSizeY", h),
      1,
      1,
      1,
      false,
    ),
    clickTime: clamp(cfgNum(config, key, fallback, "ClickTime", 1), 0, 1000),
    sound: cfgNum(config, key, fallback, "ClickSound", 0) - 1,
    voice: cfgNum(config, key, fallback, "ClickVoice", 0) - 1,
    width: w,
    height: h,
  };
}

export function makeSetupSpec(setup) {
  return {
    image: setup.art.image,
    states: SpriteAnimation.buttonStates(setup.art, setup.width, setup.height),
    hitX: setup.hitX,
    hitY: setup.hitY,
    pixelHit: setup.pixelHit,
    hit: new SpriteAnimation(setup.hitPicX, setup.hitPicY, setup.hitWidth, setup.hitHeight, 1, 1, 1, false),
    clickTime: setup.clickTime,
    sound: setup.sound,
    voice: setup.voice,
    width: setup.width,
    height: setup.height,
  };
}

export function buttonHitTest(btn, px, py) {
  const lx = px - btn.x;
  const ly = py - btn.y;
  if (lx < 0 || ly < 0 || lx >= btn.w || ly >= btn.h) return false;
  if (!btn.spec || !btn.sprite) return true;
  const hx = (lx * btn.spec.width) / Math.max(1, btn.w) - btn.spec.hitX;
  const hy = (ly * btn.spec.height) / Math.max(1, btn.h) - btn.spec.hitY;
  if (hx < 0 || hy < 0 || hx >= btn.spec.hit.w || hy >= btn.spec.hit.h) return false;
  if (!btn.spec.pixelHit) return true;
  return btn.spec.hit.hit(btn.sprite, hx / btn.spec.hit.w, hy / btn.spec.hit.h);
}

// DialogueMarkup: ruby, emphasis, and color tags (#R, #W, etc.).
export function colorTag(ch) {
  switch (ch) {
    case "B": case "\u9ed2": return "#000000";
    case "U": case "\u9752": return "#3377ff";
    case "R": case "\u8d64": return "#ff4444";
    case "P": case "\u7d2b": return "#ff66ff";
    case "G": case "\u7dd1": return "#44ee44";
    case "C": case "\u6c34": return "#44ffff";
    case "Y": case "\u9ec4": return "#ffee44";
    case "W": case "\u767d": return "#ffffff";
    case "O": case "\u6a59": return "#ff9922";
    default: return null;
  }
}

export function parseDialogueMarkup(source, singleByte, showAnnotations = true, backlog = false) {
  if (!source || !source.includes("#")) {
    const glyphs = [...(source || "")].filter(c => c !== "\n" && c !== "\r").length;
    return {text: source || "", glyphCount: glyphs, annotations: [], colors: []};
  }
  const ruby = singleByte ? "[" : "\uff3b";
  const emphasis = singleByte ? "." : "\u5f37";
  const close = singleByte ? "]" : "\uff3d";
  let visible = "";
  const annotations = [];
  const colors = [];
  let curColor = null;
  let colorStart = 0;
  let lineGlyphs = 0;

  for (let i = 0; i < source.length;) {
    const cp = source.codePointAt(i);
    const ch = String.fromCodePoint(cp);
    if (ch === "#" && i + 1 < source.length) {
      const cmd = source[i + 1];
      const nextColor = colorTag(cmd);
      if (nextColor) {
        if (curColor && visible.length > colorStart) {
          colors.push({start: colorStart, end: visible.length, color: curColor});
        }
        curColor = nextColor;
        colorStart = visible.length;
        i += 2;
        continue;
      }
      if (backlog && cmd === (singleByte ? "c" : "\u732b")) {
        i += 2;
        continue;
      }
      if (cmd === close) {
        i += 2;
        continue;
      }
      if (cmd === ruby || cmd === emphasis) {
        const marks = cmd === emphasis;
        let start = i + 2;
        let count = 0;
        if (!marks && start < source.length) {
          const digit = source.charCodeAt(start++);
          count = digit >= 49 && digit <= 57 ? digit - 48 : digit - 0xff10;
        }
        if (marks || (count >= 1 && count <= 9)) {
          let end = start;
          let labelGlyphs = 0;
          while (end < source.length && labelGlyphs < 100) {
            const ncp = source.codePointAt(end);
            const nch = String.fromCodePoint(ncp);
            if (nch === close || nch === "\n" || nch === "\r") break;
            end += nch.length;
            labelGlyphs += 1;
          }
          if (labelGlyphs > 0 && labelGlyphs < 100 && end < source.length && source[end] === close) {
            const baseGlyphs = marks ? labelGlyphs : count;
            if (showAnnotations && baseGlyphs <= lineGlyphs && annotations.length < 256) {
              const chars = [...visible];
              const baseStart = chars.slice(0, chars.length - baseGlyphs).join("").length;
              annotations.push({
                start: baseStart,
                end: visible.length,
                label: source.slice(start, end),
                emphasis: marks,
              });
            }
            i = end + 1;
            continue;
          }
        }
      }
    }
    visible += ch;
    if (ch === "\n" || ch === "\r") lineGlyphs = 0;
    else lineGlyphs += 1;
    i += ch.length;
  }
  if (curColor && visible.length > colorStart) {
    colors.push({start: colorStart, end: visible.length, color: curColor});
  }
  const glyphs = [...visible].filter(c => c !== "\n" && c !== "\r").length;
  return {text: visible, glyphCount: glyphs, annotations, colors};
}

export function offsetForGlyphs(text, count) {
  let seen = 0;
  let i = 0;
  while (i < text.length) {
    const cp = text.codePointAt(i);
    const ch = String.fromCodePoint(cp);
    if (ch !== "\n" && ch !== "\r") {
      if (seen >= count) break;
      seen += 1;
    }
    i += ch.length;
  }
  return i;
}

export const STORY_CONTROL_NAMES = [
  "optionButton",
  "quickSaveButton",
  "quickLoadButton",
  "quickConfigButton",
  "quickBacklogButton",
  "freeSaveButton",
  "freeLoadButton",
  "freeAutoButton",
  "freeSkipButton",
  "freeWindowOffButton",
  "skipFilmButton",
];

export const STORY_CONTROL_ACTIONS = [
  "MENU",
  "QUICK_SAVE",
  "QUICK_LOAD",
  "CONFIG",
  "BACKLOG",
  "SAVE",
  "LOAD",
  "AUTO",
  "SKIP",
  "HIDE",
  "FILM_SKIP",
];

export const STORY_CONTROL_LABELS = [
  "菜单",
  "快存",
  "快读",
  "设置",
  "回看",
  "存档",
  "读档",
  "自动",
  "快进",
  "隐藏",
  "跳过",
];

export function buildStoryControlsModel(assets) {
  const {game, printMessage, storyButtons} = assets;
  const drawDuringTransitions = printMessage.number("drawOverrapOptionFlag", 1) !== 0;
  const qSave = game.number("quickSaveEnable", 0);
  const qLoad = game.number("quickLoadEnable", qSave);
  const buttons = [];
  for (let i = 0; i < STORY_CONTROL_NAMES.length; i += 1) {
    const name = STORY_CONTROL_NAMES[i];
    const cfg = storyButtons.get(name);
    if (!cfg || game.number(`${name}CreateFlag`, i === 0 ? 1 : 0) === 0) continue;
    if (!cfg.has(`${name}FileName`) && !(i === 0 && cfg.has(`${name}SizeX`))) continue;
    if (i === 1 && qSave === 0) continue;
    if (i === 2 && qLoad === 0) continue;
    const art = new ButtonArt(cfg, name, null);
    const x = clamp(cfg.number(`${name}PrintX`, 0), -4096, 4096);
    const y = clamp(cfg.number(`${name}PrintY`, 0), -4096, 4096);
    const w = clamp(cfg.number(`${name}SizeX`, 16), 1, 4096);
    const h = clamp(cfg.number(`${name}SizeY`, 16), 1, 4096);
    const checkX = cfg.number(`${name}CheckPicX`, art.states[0].x);
    const checkY = cfg.number(`${name}CheckPicY`, art.states[0].y);
    const checkW = clamp(cfg.number(`${name}CheckSizeX`, w), 1, 4096);
    const checkH = clamp(cfg.number(`${name}CheckSizeY`, h), 1, 4096);
    const checkDX = clamp(cfg.number(`${name}CheckDeltaX`, 0), -4096, 4096);
    const checkDY = clamp(cfg.number(`${name}CheckDeltaY`, 0), -4096, 4096);
    const printMode = cfg.number(`${name}PrintMode`, 1);
    buttons.push({
      action: STORY_CONTROL_ACTIONS[i],
      label: STORY_CONTROL_LABELS[i],
      x,
      y,
      w,
      h,
      sprite: assets.image(art.image),
      spec: {
        image: art.image,
        states: SpriteAnimation.buttonStates(art, w, h),
        hitX: checkDX,
        hitY: checkDY,
        pixelHit: printMode !== 0,
        hit: new SpriteAnimation(checkX, checkY, checkW, checkH, 1, 1, 1, false),
        clickTime: clamp(cfg.number(`${name}ClickTime`, 0), 0, 1000),
        sound: cfg.number(`${name}ClickSound`, 0) - 1,
        voice: cfg.number(`${name}ClickVoice`, 0) - 1,
        width: w,
        height: h,
      },
    });
  }
  return {
    buttons,
    original: buttons.some(b => b.action !== "FILM_SKIP"),
    drawDuringTransitions,
  };
}

export function buildSaveLayout(config, game, data, saving) {
  const columns = clamp(config.number("blockNumberX", 4), 1, 16);
  const rows = clamp(config.number("blockNumberY", 3), 1, 16);
  const perPage = columns * rows;
  const rawPageMode = config.number("pageMode", -1);
  const maxPages = rawPageMode === 2 ? Math.min(193, Math.floor(4096 / perPage)) : Math.floor(4096 / perPage);
  const pages = clamp(config.number("page", 10), 1, Math.max(1, maxPages));
  const pageMode = rawPageMode < 0 ? (pages > 1 ? 1 : 0) : Math.min(2, rawPageMode);
  const quickEnabled = game.number(saving ? "quickSaveEnable" : "quickLoadEnable", game.number("quickSaveEnable", 0)) !== 0;
  const quickNum = data.number("quickSlotNumber", 1);
  const quickPosition = quickEnabled && quickNum > 0 && quickNum <= perPage * pages ? quickNum - 1 : -1;
  return {columns, rows, perPage, pages, pageMode, quickPosition};
}

export function readMenuModeButtons(config, readVar, basic, builtIn, includeBasic = true) {
  const modes = clamp(config.number("extModeNumber", 0), 0, 32);
  const extra = modes === 0 ? 0 : clamp(config.number("extButtonNumber", 1), 0, 64);
  const varName = config.value("extModeCheckVarName", "");
  let mode = modes === 0 || !varName ? 0 : readVar(varName);
  if (mode < 0 || mode > modes) mode = 0;

  const buttons = [];
  let previous = null;
  let x = 0;
  let y = 0;
  const nextX = config.number("menuNextX", 0);
  const nextY = config.number("menuNextY", config.number("menu1Button1SizeY", 16));
  for (let index = 0; index < basic + extra; index += 1) {
    let tag = `menu1Button${index + 1}`;
    if (index > 0) {
      x += nextX;
      y += nextY;
    }
    x = config.number(`${tag}PrintX`, x);
    y = config.number(`${tag}PrintY`, y);
    previous = new ButtonSetup(config, tag, previous, false);
    const target = index < basic
      ? config.number(`basicButtonSpecialMode${index + 1}`, -1)
      : config.number(`extButtonSpecialMode${index - basic + 1}`, -1);
    let scenario = 0;
    if (index < builtIn) {
      if (!includeBasic || index >= basic) continue;
    } else if (target > 49) {
      continue;
    } else if (target <= 0) {
      if (!includeBasic) continue;
      scenario = index < basic ? -(index - builtIn + 1) : index - builtIn + 1;
    }
    let exists = config.number(`${tag}ExistFlag`, index < basic ? 1 : 0) !== 0;
    let enabled = config.number(`${tag}EnableFlag`, exists ? 1 : 0) !== 0;
    let resolved = previous;
    let atX = x;
    let atY = y;
    for (let variant = 1; variant <= mode; variant += 1) {
      tag = `menu${variant + 1}Button${index + 1}`;
      if (variant === 1 && index >= basic) exists = true;
      exists = config.number(`${tag}ExistFlag`, exists ? 1 : 0) !== 0;
      enabled = config.number(`${tag}EnableFlag`, exists && (index >= basic || enabled) ? 1 : 0) !== 0;
      resolved = new ButtonSetup(config, tag, resolved, false);
      atX = config.number(`${tag}PrintX`, atX);
      atY = config.number(`${tag}PrintY`, atY);
    }
    if (exists) {
      buttons.push({
        index,
        mode: scenario !== 0 ? 0 : target,
        scenario,
        x: atX,
        y: atY,
        label: config.text(`${tag}Name`, ""),
        enabled,
        setup: resolved,
      });
    }
  }
  return buttons;
}

export function loadDialogueStyle(vfs, decoder, assets) {
  const pm = assets.printMessage;
  const mw = assets.messageWindow;
  const game = assets.game;
  const shared = assets.shared;
  const singleByte = shared.codeByte === 1 || game.number("codeByte", 2) === 1;

  // Name color table
  const names = new Map();
  const useNameTable = pm.number("nameColorChangeFlag", 1) !== 0 || pm.number("autoNameWindowFlag", 0) !== 0;
  if (useNameTable) {
    let entry = vfs.findEntry("spt", "namecol.xtx");
    let encrypted = false;
    if (!entry) {
      entry = vfs.findEntry("spt", "namecol.fxf");
      encrypted = Boolean(entry);
    }
    if (entry) {
      let raw = vfs.readEntryBytes(entry, 1024 * 1024);
      if (encrypted) raw = raw.map(b => b ^ 0xff);
      const text = decoder.decode(raw);
      for (const row of text.split(/[\r\n]+/)) {
        const fields = row.trim().split(/\s+/);
        if (fields.length < 4 || fields[0].startsWith("@") || fields[0].startsWith("//")) continue;
        const r = Number.parseInt(fields[fields.length - 3], 10);
        const g = Number.parseInt(fields[fields.length - 2], 10);
        const b = Number.parseInt(fields[fields.length - 1], 10);
        if (Number.isNaN(r) || Number.isNaN(g) || Number.isNaN(b)) continue;
        const nm = fields.slice(0, fields.length - 3).join(" ");
        if (!names.has(nm)) {
          names.set(nm, `rgb(${clamp(r, 0, 255)},${clamp(g, 0, 255)},${clamp(b, 0, 255)})`);
        }
      }
    }
  }

  const cCount = clamp(mw.number("windowNumberConfig", 1), 1, 16);
  const sCount = clamp(mw.number("windowNumberScript", 1), 1, 16);
  const fCount = clamp(mw.number("windowNumberFontSizeType", 1), 1, Math.max(1, Math.floor(256 / (cCount * sCount))));
  const counts = {config: cCount, script: sCount, font: fCount};
  const idxOf = (s, c, f) =>
    clamp(f, 0, counts.font - 1) * counts.script * counts.config +
    clamp(s, 0, counts.script - 1) * counts.config +
    clamp(c, 0, counts.config - 1);
  const variantKey = (prefix, s, c, f) => {
    const suffix = counts.script > 1 && counts.config > 1 ? `${s + 1}_${c + 1}` : String((counts.script <= 1 ? c : s) + 1);
    return `${prefix}${suffix}${f > 0 ? `_Font${f}` : ""}`;
  };
  const loadVariants = (prefix, fallback) => {
    const base = mw.value(prefix, fallback);
    const out = new Array(counts.config * counts.script * counts.font);
    for (let f = 0; f < counts.font; f += 1) {
      for (let s = 0; s < counts.script; s += 1) {
        for (let c = 0; c < counts.config; c += 1) {
          const nm = mw.value(variantKey(prefix, s, c, f), base);
          out[idxOf(s, c, f)] = assets.image(nm);
        }
      }
    }
    return out;
  };

  const nameWindowEnabled = mw.number("nameWindowFlag", 0) !== 0;
  const windows = loadVariants("filenameWindow", "ta_meswin");
  const nameWindows = nameWindowEnabled ? loadVariants("filenameNameWindow", "ta_namewin") : [];

  const layoutCount = clamp(pm.number("fontSizeTypeNumber", 0), 0, 63) + 1;
  const baseFont = Math.min(72, shared.messageFontSize || pm.number("fontSize", 24));
  const baseX = shared.printX;
  const baseY = shared.printY;
  const baseNX = shared.nextX;
  const baseNY = shared.nextY || baseFont + 6;
  const baseSpace = pm.number("space", 1);
  const layouts = [{font: baseFont, x: baseX, y: baseY, nextX: baseNX, nextY: baseNY, space: baseSpace}];
  for (let i = 1; i < layoutCount; i += 1) {
    layouts.push({
      font: Math.min(72, pm.number(`fontSizeByFontSizeType${i}`, baseFont)),
      x: pm.number(`printXByFontSizeType${i}`, baseX),
      y: pm.number(`printYByFontSizeType${i}`, baseY),
      nextX: pm.number(`nextXByFontSizeType${i}`, baseNX),
      nextY: pm.number(`nextYByFontSizeType${i}`, baseNY),
      space: pm.number(`spaceByFontSizeType${i}`, baseSpace),
    });
  }
  const longLayouts = layouts.map(l => ({
    font: l.font,
    x: shared.lprintX,
    y: shared.lprintY,
    nextX: shared.lnextX,
    nextY: shared.lnextY,
    space: l.space,
  }));

  const nameX = pm.number("nameX", baseX - baseNX);
  const nameY = pm.number("nameY", baseY - baseNY);
  const nameFont = clamp(pm.number("nameFontSize", 20), 1, 72);
  const nameSpace = clamp(pm.number("nameSpace", 1), -1024, 1024);
  const nameCols = clamp(pm.number("nameLengthMax", 5), 0, 4096);
  const nameAlign = pm.number("nameCenterFlag", 1);
  const nameLayouts = layouts.map((_, i) => ({
    x: i === 0 ? nameX : pm.number(`nameXByFontSizeType${i}`, nameX),
    y: i === 0 ? nameY : pm.number(`nameYByFontSizeType${i}`, nameY),
    font: nameFont,
    space: i === 0 ? (layouts.length > 1 ? 1 : nameSpace) : clamp(pm.number(`nameSpaceByFontSizeType${i}`, nameSpace), -1024, 1024),
    columns: nameCols,
    alignment: nameAlign,
    cellWidth: singleByte ? Math.floor(nameFont / 2) : nameFont,
  }));

  const colorCfg = (prefix, r, g, b) =>
    `rgb(${clamp(pm.number(`${prefix}R`, r), 0, 255)},${clamp(pm.number(`${prefix}G`, g), 0, 255)},${clamp(pm.number(`${prefix}B`, b), 0, 255)})`;
  const customColor = pm.number("colorCustomFlag", 0) !== 0;
  const bodyColor = colorCfg("color", 255, 255, 255);
  const defaultNameColor = customColor ? colorCfg("nameColor", 255, 255, 255) : "#ffffff";
  const readBodyColor = colorCfg("readMessageColor", 255, 255, 255);
  const readNameColor = colorCfg("readNameColor", 255, 255, 255);

  const cw = Math.max(1, shared.screenWidth || 800);
  const ch = Math.max(1, shared.screenHeight || 600);
  return {
    singleByte,
    rubyEnabled: game.number("rubiFlag", 0) !== 0,
    rubyPercent: clamp(game.number("rubiPercent", 40), 0, 200),
    rubyOffsetY: clamp(game.number("rubiDeltaY", 0), -256, 256),
    rubyColor: `rgb(${clamp(game.number("rubiColorR", 255), 0, 255)},${clamp(game.number("rubiColorG", 255), 0, 255)},${clamp(game.number("rubiColorB", 255), 0, 255)})`,
    counts,
    idxOf,
    windows,
    nameWindows,
    windowX: clamp(mw.number("printX", 0), 0, cw),
    windowY: clamp(mw.number("printY", Math.floor(ch * 0.65)), 0, ch),
    windowWidth: clamp(mw.number("sizeX", cw), 1, cw),
    windowHeight: clamp(mw.number("sizeY", Math.floor(ch * 0.3)), 1, ch),
    nameX: clamp(mw.number("namePrintX", 0), 0, cw),
    nameY: clamp(mw.number("namePrintY", Math.floor(ch * 0.55)), 0, ch),
    nameWidth: clamp(mw.number("nameSizeX", cw), 1, cw),
    nameHeight: clamp(mw.number("nameSizeY", 60), 1, ch),
    windowLayers: mw.number("notTransWindowUse", 0),
    nameWindowLayers: mw.number("notTransNameWindowUse", 0),
    nameWindowEnabled,
    printName: pm.number("nameFlag", 1) !== 0,
    autoNameWindow: pm.number("autoNameWindowFlag", 0) !== 0,
    nameTableEnabled: useNameTable,
    names,
    layouts,
    longLayouts,
    nameLayouts,
    bodyColor,
    defaultNameColor,
    readBodyColor: pm.has("readMessageColorR") ? readBodyColor : bodyColor,
    readNameColor: pm.has("readNameColorR") ? readNameColor : defaultNameColor,
    speakerColor(name) {
      if (!this.nameTableEnabled) return this.defaultNameColor;
      return this.names.get(name) || "#ffffff";
    },
    splitMessage(text, isPrint) {
      if (!isPrint) return {name: "", body: text, nameWindow: false};
      const nl = text.indexOf("\n");
      const first = (nl < 0 ? text : text.slice(0, nl)).replace(/\r$/, "");
      const recognized = this.autoNameWindow && this.names.has(first);
      if (!this.printName || (this.autoNameWindow && !recognized)) {
        return {name: "", body: text, nameWindow: recognized};
      }
      return {name: first, body: nl < 0 ? "" : text.slice(nl + 1), nameWindow: recognized};
    },
  };
}

export function windowBands(width, height, layers, opacity) {
  if (width <= 0 || height <= 0) return [];
  const op = clamp(opacity, 0, 100);
  const out = [];
  if ((layers & 2) !== 0) out.push({srcY: height * ((layers & 1) !== 0 ? 2 : 1), w: width, h: height, alpha: 1});
  if (op > 0) out.push({srcY: 0, w: width, h: height, alpha: op >= 100 ? 1 : op / 100});
  if ((layers & 1) !== 0) out.push({srcY: height, w: width, h: height, alpha: 1});
  return out;
}

export class GameUiAssets {
  constructor(vfs, decoder, decodeSprite, sharedArr) {
    this.vfs = vfs;
    this.decoder = decoder;
    this.decodeSprite = decodeSprite;
    this.cache = new Map();
    this.cachedPixels = 0;
    this.maxCachedPixels = 48 * 1024 * 1024;

    this.shared = {
      screenWidth: sharedArr[0] || 800,
      screenHeight: sharedArr[1] || 600,
      defaultFrameMs: Math.max(1, sharedArr[2] || 20),
      codeByte: sharedArr[3] || 2,
      trial: sharedArr[4] !== 0,
      systemSaveVersion: sharedArr[5] || 2,
      windowMessageNumber: sharedArr[10] || 4,
      fullMessageNumber: sharedArr[11] || 4,
      messageFontSize: sharedArr[12] || 24,
      printX: sharedArr[13] ?? 100,
      printY: sharedArr[14] ?? 100,
      nextX: sharedArr[15] ?? 0,
      nextY: sharedArr[16] ?? 30,
      lprintX: sharedArr[17] ?? 100,
      lprintY: sharedArr[18] ?? 100,
      lnextX: sharedArr[19] ?? 0,
      lnextY: sharedArr[20] ?? 30,
      windowOpacityPercent: sharedArr[23] ?? 100,
      titleBgmNumber: sharedArr[25] ?? 1,
    };

    const rd = name => readUiConfig(vfs, name, decoder);
    this.system = rd("systemmenu");
    this.config = rd("config");
    this.save = rd("save");
    this.load = rd("load");
    this.backlog = rd("backlog");
    this.messageWindow = rd("messageWindow");
    this.game = rd("game");
    this.printMessage = rd("printmessage");
    this.dataFile = rd("dataFile");
    this.notice = rd("notice");
    this.messageCursor = rd("messageCursor");
    this.selection = rd("selectmessage");
    this.gameMouse = rd("gameMouse");
    this.selectPlace = rd("selectPlace");
    this.selectPlace2 = rd("selectPlace2");
    this.title = rd("title");
    this.omake = rd("omake");
    this.selectCg = rd("selectcg");
    this.selectScene = rd("selectscene");
    this.listenBgm = rd("listenBGM");
    this.printCg = rd("printcg");
    this.nothing = rd("nothing");
    this.logo = rd("logo");
    this.opening = rd("opening");
    this.printMovie = rd("printMovie");

    this.storyButtons = new Map();
    for (const name of STORY_CONTROL_NAMES) {
      this.storyButtons.set(name, rd(name));
    }
    this.dialogueStyle = loadDialogueStyle(vfs, decoder, this);
    this.storyControlsModel = buildStoryControlsModel(this);
  }

  // Lazy + bounded sprite decoder cache so we NEVER stall startup or exhaust memory!
  image(name, useColorKey = false) {
    if (!name) return null;
    const key = systemImageKey(name);
    if (!key) return null;
    const cacheKey = useColorKey ? `k:${key}` : key;
    if (this.cache.has(cacheKey)) {
      const hit = this.cache.get(cacheKey);
      this.cache.delete(cacheKey);
      this.cache.set(cacheKey, hit);
      return hit;
    }
    const decoded = this.decodeSprite(key, useColorKey);
    const surface = decoded ? new SpriteSurface(decoded.width, decoded.height, decoded.rgba) : null;
    const pixels = surface ? surface.width * surface.height : 0;
    while (this.cachedPixels + pixels > this.maxCachedPixels && this.cache.size > 0) {
      const oldestK = this.cache.keys().next().value;
      const oldestV = this.cache.get(oldestK);
      this.cache.delete(oldestK);
      if (oldestV) this.cachedPixels -= oldestV.width * oldestV.height;
    }
    this.cache.set(cacheKey, surface);
    this.cachedPixels += pixels;
    return surface;
  }

  readModeConfig(name) {
    return readUiConfig(this.vfs, name, this.decoder);
  }

  readTextList(dir, filename) {
    let entry = this.vfs.findEntry(dir, filename);
    let encrypted = false;
    if (!entry && filename.endsWith(".xtx")) {
      entry = this.vfs.findEntry(dir, filename.replace(/\.xtx$/i, ".fxf"));
      encrypted = Boolean(entry);
    }
    if (!entry) return [];
    let raw = this.vfs.readEntryBytes(entry, 2 * 1024 * 1024);
    if (encrypted) raw = raw.map(b => b ^ 0xff);
    return this.decoder
      .decode(raw)
      .replace(/^\ufeff/, "")
      .split(/\r\n|\n|\r/)
      .map(l => l.trim())
      .filter(Boolean);
  }
}

export function loadBgmCatalog(assets) {
  const list = assets.readTextList("spt", "bgmlist.xtx");
  const tracks = [];
  for (let i = 0; i < list.length; i += 1) {
    const parts = list[i].split(",").map(s => s.trim());
    const name = parts[0] || "";
    if (!name || name.startsWith("//")) continue;
    const title = parts[1] || name;
    tracks.push({index: i + 1, name, title});
  }
  return tracks;
}

export function loadCgCatalog(assets) {
  const cgs = [];
  for (let g = 1; g <= 16; g += 1) {
    const num = g < 10 ? `0${g}` : String(g);
    const rows = assets.readTextList("spt", `cglist${num}.xtx`);
    if (!rows.length) {
      if (g > 1) break;
      continue;
    }
    for (let i = 0; i < rows.length; i += 1) {
      const tokens = rows[i].split(/[,\s]+/).filter(Boolean);
      const rawName = tokens[0];
      if (!rawName || rawName.startsWith("//") || rawName.startsWith("@")) continue;
      let path = imageKey(rawName);
      if (path.length >= 2 && !path.includes("/")) path = `${path.slice(0, 2)}/${path}`;
      cgs.push({group: g - 1, index: i, name: rawName, path});
    }
  }
  return cgs;
}

export function loadMovieList(assets) {
  const list = assets.readTextList("spt", "movielist.xtx");
  const movies = [];
  for (const row of list) {
    const parts = row.split(/\s+/);
    if (parts.length >= 1) movies.push({name: parts[0], title: parts.slice(1).join(" ") || parts[0]});
  }
  return movies;
}
