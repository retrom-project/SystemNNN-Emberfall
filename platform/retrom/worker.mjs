// Retrom SystemNNN Worker runtime & GameRunner state machine (GPL-2.0-only).
// Runs SystemNNN-Emberfall WASM + ContentIoVfs + self-drawn OffscreenCanvas 2D UI
// completely off the main thread with bounded range reads and coalesced 60 FPS stepping.

import createSystemNnnWasm from "../../build/wasm/systemnnn_wasm.mjs";
import {ContentIoVfs} from "./vfs.mjs";
import {
  base64ToBytes,
  encodeCp932Filename,
  fullWidthName,
  GameTextDecoder,
  latin1ToBytes,
} from "./text-decoder.mjs";
import {formatPcSaveTime, SaveStore} from "./save-store.mjs";
import {buildSaveLayout, clamp, GameUiAssets, parseDialogueMarkup} from "./ui-assets.mjs";
import {SystemNnnRenderer} from "./ui-renderer.mjs";
import {SystemNnnTextHook} from "./text-hook.mjs";
import {
  discoverBundledFontEntries,
  GAME_FONT_FAMILY,
  HOST_FONT_FAMILY,
  probeSfntFont,
  resolveFontStack,
} from "./font-probe.mjs";

const WAIT_RUNNING = 0;
const WAIT_DRAW = 1;
const WAIT_OVERLAP = 2;
const WAIT_DIALOGUE = 3;
const WAIT_CHOICE = 4;
const WAIT_ENDED = 5;
const WAIT_ERROR = 6;
const WAIT_MOVIE = 7;
const WAIT_PLACE = 8;
const WAIT_MODAL = 9;
const WAIT_NATIVE_PANEL = 10;

const MODAL_NAME_INPUT = 29;
const MODAL_KANJI_INPUT = 46;

const NNNPARAM_SKIPMODE = 2;
const NNNPARAM_AUTOMODE = 6;
const NNNPARAM_MESSAGESPEED = 105;
const NNNPARAM_WINDOWPERCENT = 106;
const NNNPARAM_CHANGEREADMESSAGECOLORSWITCH = 212;
const NNNPARAM_CHANGESELECTMESSAGECOLORSWITCH = 213;

const FRAME_INTERVAL_MS = 1000 / 60;
const MAX_STEP_DT_MS = 250;
const MAX_UI_SPRITE_PIXELS = 4 * 1024 * 1024;
const utf8Decoder = new TextDecoder("utf-8", {fatal: false});
const utf8Encoder = new TextEncoder();

const post = value => globalThis.postMessage(value);

let wasm = null;
let vfs = null;
let store = null;
let decoder = null;
let textHook = null;
let assets = null;
let renderer = null;
let canvas = null;
let stateBuf = null;
let dataBuf = null;

let handle = 0;
let contextToken = 0;
let sampleRate = 48000;
let metaPtr = 0;
let auxPtr = 0;
let sharedPtr = 0;
let audioBufPtr = 0;
let audioBufCap = 0;
let rootPathPtr = 0;

let stopped = false;
let paused = false;
let onTitle = false;
let replaying = false;
let frames = 0;
let timer = 0;
let nextFrameDeadline = 0;
let lastStepNow = 0;
let lastPublishedWidth = 0;
let lastPublishedHeight = 0;

// Cached runtime / UI state
let currentFrame = null;
let lastFrameKey = "";
let visibleGlyphs = 0;
let textComplete = false;
let autoMode = false;
let skipActive = false;
let ctrlSkipHeld = false;
let pointerHeld = false;
let pendingAdvance = false;
let pendingChoice = 0;
let activeInputDialogRequest = 0;
let overlayReturnScreen = "STORY";
let lastGalleryRev = 0;
let lastSlotMeta = null;

const paramsMap = new Map();
let auxState = new Int32Array(36);
let saveLayout = null;
let loadLayout = null;
const slotCache = new Map(); // slotIndex -> {exists, corrupt, timeText, summary, thumbCanvas}
let cachedBacklog = [];
let lastStatusPostAt = 0;

// ---- Synchronous bounded Range reader over SharedArrayBuffer ----
function readAtSync(fileId, offset, out) {
  for (let copied = 0; copied < out.length;) {
    if (Atomics.load(stateBuf, 0) === -2) throw new Error("SYSTEMNNN_READ_ABORTED");
    const length = Math.min(out.length - copied, dataBuf.length);
    Atomics.store(stateBuf, 0, 1);
    post({type: "read", file: fileId, offset: offset + copied, length});
    while (Atomics.load(stateBuf, 0) === 1) {
      Atomics.wait(stateBuf, 0, 1);
    }
    if (Atomics.load(stateBuf, 0) !== 2 || Atomics.load(stateBuf, 1) !== length) {
      throw new Error("SYSTEMNNN_READ_FAILED");
    }
    out.set(dataBuf.subarray(0, length), copied);
    copied += length;
  }
  return out.length;
}

// ---- WASM memory helpers ----
function allocBytes(bytes) {
  const ptr = wasm._malloc(Math.max(1, bytes.length));
  if (!ptr) throw new Error("SYSTEMNNN_WASM_OOM");
  if (bytes.length > 0) wasm.HEAPU8.set(bytes, ptr);
  return ptr;
}

function allocCString(str) {
  const bytes = utf8Encoder.encode(str);
  const ptr = wasm._malloc(bytes.length + 1);
  if (!ptr) throw new Error("SYSTEMNNN_WASM_OOM");
  wasm.HEAPU8.set(bytes, ptr);
  wasm.HEAPU8[ptr + bytes.length] = 0;
  return ptr;
}

function readBufBytes() {
  const len = wasm._nnn_buf_len();
  if (len <= 0) return new Uint8Array(0);
  const ptr = wasm._nnn_buf_ptr();
  return wasm.HEAPU8.slice(ptr, ptr + len);
}

function readBufString() {
  return utf8Decoder.decode(readBufBytes());
}

function readLastError() {
  const ptr = wasm._nnn_last_error();
  return ptr ? wasm.UTF8ToString(ptr) : "";
}

function readMeta() {
  const base = metaPtr >> 2;
  return {
    wait: wasm.HEAP32[base + 0],
    word: wasm.HEAP32[base + 1],
    dialogueSeq: wasm.HEAP32[base + 2],
    width: wasm.HEAP32[base + 3],
    height: wasm.HEAP32[base + 4],
    frameMs: Math.max(1, wasm.HEAP32[base + 5] || 20),
    remaining: wasm.HEAP32[base + 6],
    surfaceSeq: wasm.HEAP32[base + 7],
    scriptCursor: wasm.HEAP32[base + 8],
    drawMessage: wasm.HEAP32[base + 9],
    titleEnded: wasm.HEAP32[base + 10] !== 0,
    filmSkip: wasm.HEAP32[base + 11] !== 0,
    scriptMouse: wasm.HEAP32[base + 12],
    nativePanelMode: wasm.HEAP32[base + 13],
    nativePanelSavable: wasm.HEAP32[base + 14] !== 0,
    exited: wasm.HEAP32[base + 15] !== 0,
    movie: wasm.HEAP32[base + 16],
    placeMode: wasm.HEAP32[base + 17],
    optionsAllowed: wasm.HEAP32[base + 18] !== 0,
    configMask: wasm.HEAP32[base + 19],
  };
}

function decodeUiSprite(nameKey, useColorKey = false) {
  if (!handle || !nameKey) return null;
  const nameBytes = latin1ToBytes(nameKey);
  const nPtr = allocBytes(nameBytes);
  const whPtr = wasm._malloc(8);
  try {
    const byteLen = wasm._nnn_ui_sprite(
      handle,
      nPtr,
      nameBytes.length,
      MAX_UI_SPRITE_PIXELS,
      useColorKey ? 1 : 0,
      whPtr,
    );
    if (byteLen <= 0) return null;
    const width = wasm.HEAP32[whPtr >> 2];
    const height = wasm.HEAP32[(whPtr >> 2) + 1];
    if (width <= 0 || height <= 0) return null;
    const rgba = readBufBytes();
    if (rgba.length !== width * height * 4) return null;
    return {width, height, rgba};
  } finally {
    wasm._free(nPtr);
    wasm._free(whPtr);
  }
}

function readNamedVar(name) {
  if (!handle || !name) return 0;
  const bytes = latin1ToBytes(name);
  const ptr = allocBytes(bytes);
  try {
    return wasm._nnn_menu_variable(handle, ptr, bytes.length);
  } finally {
    wasm._free(ptr);
  }
}

function setStoryVar(name, value) {
  if (!handle || !name) return false;
  const bytes = latin1ToBytes(name);
  const ptr = allocBytes(bytes);
  try {
    return wasm._nnn_set_story_variable(handle, ptr, bytes.length, value) !== 0;
  } finally {
    wasm._free(ptr);
  }
}

// ---- Save / Load & Progress persistence ----
function slotFileName(slotIndex) {
  const layout = saveLayout || loadLayout;
  if (layout && slotIndex === layout.quickPosition) return "quick.sav";
  const prefix = assets?.shared?.trial ? "tdata" : "data";
  return `${prefix}${String(slotIndex + 1).padStart(3, "0")}.sav`;
}

function hasAnySaveFile() {
  if (!store) return false;
  for (const key of store.list()) {
    if (/(?:^|\/)(?:t?data\d+|quick)\.sav$/u.test(key)) {
      const bytes = store.get(key);
      if (bytes && bytes.length > 32) return true;
    }
  }
  return false;
}

function hasQuickSave() {
  const bytes = store?.get("quick.sav");
  return Boolean(bytes && bytes.length > 32);
}

function findLastSavePath() {
  if (lastSlotMeta?.path && store?.get(lastSlotMeta.path)?.length > 32) {
    return lastSlotMeta.path;
  }
  if (hasQuickSave()) return "quick.sav";
  if (!store) return null;
  for (const key of store.list()) {
    if (/(?:^|\/)t?data\d+\.sav$/u.test(key) && store.get(key)?.length > 32) {
      return key;
    }
  }
  return null;
}

function inspectSaveBytes(bytes) {
  if (!bytes || bytes.length < 32) return null;
  const ptr = allocBytes(bytes);
  try {
    const len = wasm._nnn_inspect_pc_save_json(ptr, bytes.length, 256 * 256);
    if (len <= 0) return {exists: true, corrupt: true, timeText: "损坏", summary: "", thumbCanvas: null};
    const info = JSON.parse(readBufString());
    const timeText = formatPcSaveTime(info.time);
    let summary = "";
    if (info.summaryB64) {
      try {
        summary = decoder.decode(base64ToBytes(info.summaryB64)).trim();
        if (textHook?.hasTextRules && summary) {
          summary = textHook.resolveText(summary, {singleByte: assets?.dialogueStyle?.singleByte ?? false}) ?? summary;
        }
      } catch {}
    }
    let thumbCanvas = null;
    if (info.rgbaB64 && info.width > 0 && info.height > 0) {
      const rgba = base64ToBytes(info.rgbaB64);
      if (rgba.length === info.width * info.height * 4) {
        thumbCanvas = new OffscreenCanvas(info.width, info.height);
        const tctx = thumbCanvas.getContext("2d", {alpha: false});
        if (tctx) {
          tctx.putImageData(new ImageData(new Uint8ClampedArray(rgba.buffer, rgba.byteOffset, rgba.byteLength), info.width, info.height), 0, 0);
        }
      }
    }
    return {exists: true, corrupt: false, timeText, summary, thumbCanvas};
  } catch {
    return {exists: true, corrupt: true, timeText: "损坏", summary: "", thumbCanvas: null};
  } finally {
    wasm._free(ptr);
  }
}

function refreshVisibleSlotPage(saving) {
  const layout = saving ? saveLayout : loadLayout;
  if (!layout || !renderer) return;
  const start = renderer.slotsPage * layout.perPage;
  for (let i = 0; i < layout.perPage; i += 1) {
    const idx = start + i;
    if (slotCache.has(idx)) continue;
    const file = slotFileName(idx);
    const bytes = store.get(file);
    if (bytes && bytes.length > 32) {
      slotCache.set(idx, inspectSaveBytes(bytes));
    } else {
      slotCache.set(idx, {exists: false, corrupt: false, timeText: "", summary: "", thumbCanvas: null});
    }
  }
}

function postStatus(force = false) {
  const now = performance.now();
  if (!force && now - lastStatusPostAt < 250) return;
  lastStatusPostAt = now;
  post({type: "status", ...store.status(), frames});
}

function persistProgress(forceStatus = false) {
  if (!handle || !store) return;
  try {
    const len = wasm._nnn_export_progress_json(handle);
    if (len > 0) {
      const raw = JSON.parse(readBufString());
      raw.lastSlot = lastSlotMeta;
      lastGalleryRev = raw.galleryRev || lastGalleryRev;
      store.write("progress.json", utf8Encoder.encode(JSON.stringify(raw)));
      if (forceStatus) postStatus(true);
    }
  } catch {}
}

function persistSettings() {
  if (!handle || !store) return;
  try {
    const pairs = [];
    for (const [k, v] of paramsMap) pairs.push(k, v);
    const payload = {params: pairs, aux: Array.from(auxState)};
    store.write("settings.json", utf8Encoder.encode(JSON.stringify(payload)));
  } catch {}
}

function restorePersistedState(targetHandle) {
  if (!store || !targetHandle) return;
  const sBytes = store.get("settings.json");
  if (sBytes) {
    try {
      const parsed = JSON.parse(utf8Decoder.decode(sBytes));
      if (Array.isArray(parsed.params) && parsed.params.length >= 2) {
        const ptr = wasm._malloc(parsed.params.length * 4);
        if (ptr) {
          try {
            wasm.HEAP32.set(parsed.params, ptr >> 2);
            wasm._nnn_set_parameters(targetHandle, ptr, parsed.params.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(parsed.aux) && parsed.aux.length >= 2) {
        const pairs = [];
        for (let i = 0; i < Math.min(34, parsed.aux.length); i += 1) {
          pairs.push(i, parsed.aux[i] | 0);
        }
        const ptr = wasm._malloc(pairs.length * 4);
        if (ptr) {
          try {
            wasm.HEAP32.set(pairs, ptr >> 2);
            wasm._nnn_set_auxiliary_state(targetHandle, ptr, pairs.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
    } catch {}
  }

  const pBytes = store.get("progress.json");
  if (pBytes) {
    try {
      const prog = JSON.parse(utf8Decoder.decode(pBytes));
      lastSlotMeta = prog.lastSlot || null;
      if (Array.isArray(prog.read) && prog.read.length) {
        const ptr = wasm._malloc(prog.read.length * 4);
        if (ptr) {
          try {
            wasm.HEAPU32.set(prog.read, ptr >> 2);
            wasm._nnn_restore_read_state(targetHandle, ptr, prog.read.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(prog.gallery) && prog.gallery.length) {
        const ptr = wasm._malloc(prog.gallery.length * 4);
        if (ptr) {
          try {
            wasm.HEAPU32.set(prog.gallery, ptr >> 2);
            wasm._nnn_merge_gallery(targetHandle, ptr, prog.gallery.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(prog.sysvars) && prog.sysvars.length) {
        const ptr = wasm._malloc(prog.sysvars.length * 4);
        if (ptr) {
          try {
            wasm.HEAP32.set(prog.sysvars, ptr >> 2);
            wasm._nnn_set_system_variables(targetHandle, ptr, prog.sysvars.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(prog.scriptProgress) && prog.scriptProgress.length) {
        const ptr = wasm._malloc(prog.scriptProgress.length * 4);
        if (ptr) {
          try {
            wasm.HEAP32.set(prog.scriptProgress, ptr >> 2);
            wasm._nnn_set_script_progress(targetHandle, ptr, prog.scriptProgress.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(prog.runtimeText)) {
        for (let i = 0; i < prog.runtimeText.length; i += 1) {
          const b = base64ToBytes(prog.runtimeText[i]);
          const ptr = allocBytes(b);
          try {
            wasm._nnn_restore_runtime_text_field(targetHandle, i, ptr, b.length);
          } finally {
            wasm._free(ptr);
          }
        }
      }
      if (Array.isArray(prog.optTerms) && Array.isArray(prog.optVoice) && Array.isArray(prog.optVoiceRole)) {
        const tPtr = wasm._malloc(Math.max(1, prog.optTerms.length) * 4);
        const vPtr = wasm._malloc(Math.max(1, prog.optVoice.length) * 4);
        const rPtr = wasm._malloc(Math.max(1, prog.optVoiceRole.length) * 4);
        try {
          if (prog.optTerms.length) wasm.HEAPU32.set(prog.optTerms, tPtr >> 2);
          if (prog.optVoice.length) wasm.HEAPU32.set(prog.optVoice, vPtr >> 2);
          if (prog.optVoiceRole.length) wasm.HEAPU32.set(prog.optVoiceRole, rPtr >> 2);
          wasm._nnn_restore_optional_progress(
            targetHandle,
            tPtr,
            prog.optTerms.length,
            vPtr,
            prog.optVoice.length,
            rPtr,
            prog.optVoiceRole.length,
          );
        } finally {
          wasm._free(tPtr);
          wasm._free(vPtr);
          wasm._free(rPtr);
        }
      }
      lastGalleryRev = wasm._nnn_gallery_revision(targetHandle);
    } catch {}
  }
}

function syncParametersFromNative() {
  if (!handle) return;
  const len = wasm._nnn_display_parameters_json(handle);
  if (len > 0) {
    try {
      const flat = JSON.parse(readBufString());
      paramsMap.clear();
      for (let i = 0; i + 1 < flat.length; i += 2) {
        paramsMap.set(flat[i], flat[i + 1]);
      }
    } catch {}
  }
  const n = wasm._nnn_auxiliary_state(handle, auxPtr);
  if (n > 0) {
    auxState.set(wasm.HEAP32.subarray(auxPtr >> 2, (auxPtr >> 2) + Math.min(36, n)));
  }
}

function updateNativeParam(id, value) {
  if (!handle) return;
  const ptr = wasm._malloc(8);
  try {
    wasm.HEAP32[ptr >> 2] = id | 0;
    wasm.HEAP32[(ptr >> 2) + 1] = value | 0;
    wasm._nnn_set_parameters(handle, ptr, 2);
  } finally {
    wasm._free(ptr);
  }
  syncParametersFromNative();
  persistSettings();
  postStatus(true);
}

function saveToFile(filePath, cacheIndex = -1, toastLabel = "保存成功") {
  if (!handle || onTitle || replaying) return false;
  if (
    currentFrame &&
    currentFrame.wait !== WAIT_DIALOGUE &&
    currentFrame.wait !== WAIT_CHOICE &&
    currentFrame.wait !== WAIT_PLACE &&
    !currentFrame.nativePanelSavable
  ) {
    renderer?.showToast("当前场景暂不可存档");
    return false;
  }
  const len = wasm._nnn_export_pc_save(handle, 0, 0, 0);
  if (len <= 0) {
    renderer?.showToast("保存失败");
    return false;
  }
  const bytes = readBufBytes();
  store.write(filePath, bytes);
  lastSlotMeta = {path: filePath, slotIndex: cacheIndex};
  if (cacheIndex >= 0) {
    slotCache.set(cacheIndex, inspectSaveBytes(bytes));
  } else if (saveLayout && saveLayout.quickPosition >= 0 && filePath === "quick.sav") {
    slotCache.set(saveLayout.quickPosition, inspectSaveBytes(bytes));
  }
  persistProgress(false);
  postStatus(true);
  renderer?.showToast(toastLabel);
  return true;
}

function openFreshHandle(analyzeExe = false) {
  const cand = wasm._nnn_open(rootPathPtr, sampleRate, contextToken, analyzeExe ? 1 : 0);
  if (!cand) {
    throw new Error(`SYSTEMNNN_OPEN_FAILED:${readLastError()}`);
  }
  const chartDirPtr = allocCString("/save/chart");
  try {
    wasm._nnn_set_chart_storage(cand, chartDirPtr);
  } finally {
    wasm._free(chartDirPtr);
  }
  return cand;
}

function loadFromFile(filePath, toastLabel = "读取成功") {
  const bytes = store?.get(filePath);
  if (!bytes || bytes.length < 32) {
    renderer?.showToast("存档不存在");
    return false;
  }
  let cand = 0;
  const bPtr = allocBytes(bytes);
  try {
    cand = openFreshHandle(false);
    // Only pass previous_handle when transitioning from an active story session;
    // Title / UI-background handles (backspt) are not story sessions and would be rejected.
    const prevStory = !onTitle && !replaying ? handle : 0;
    const ok = wasm._nnn_restore_pc_save(cand, bPtr, bytes.length, prevStory, metaPtr);
    if (!ok) {
      wasm._nnn_close(cand);
      cand = 0;
      renderer?.showToast("存档读取失败");
      return false;
    }
    const old = handle;
    handle = cand;
    cand = 0;
    if (old) wasm._nnn_close(old);

    onTitle = false;
    replaying = false;
    lastFrameKey = "";
    currentFrame = null;
    pendingAdvance = false;
    pendingChoice = 0;
    activeInputDialogRequest = 0;
    renderer.confirmModal = null;
    renderer.uiHidden = false;
    renderer.screen = "STORY";

    syncParametersFromNative();
    refreshSurfaceAndFrame(readMeta(), true);
    wasm._nnn_reset_frame_pacing(handle);
    renderer.showToast(toastLabel);
    return true;
  } catch (error) {
    if (cand) wasm._nnn_close(cand);
    renderer?.showToast("存档读取失败");
    return false;
  } finally {
    wasm._free(bPtr);
  }
}

// ---- Session mode transitions ----
function enterTitleScreen(reuseExistingHandle = false) {
  if (!reuseExistingHandle) {
    const prev = handle;
    const cand = openFreshHandle(false);
    if (prev) {
      persistProgress(false);
      wasm._nnn_inherit_menu_music(cand, prev);
      wasm._nnn_close(prev);
    }
    handle = cand;
  }
  onTitle = true;
  replaying = false;
  autoMode = false;
  skipActive = false;
  pendingAdvance = false;
  pendingChoice = 0;
  currentFrame = null;
  lastFrameKey = "";
  activeInputDialogRequest = 0;

  const tcfg = assets.title;
  const scripted = tcfg.number("backScriptFlag", 0) !== 0;
  const scriptName = scripted ? tcfg.value("backScriptName", "") : "";
  const bgName = scripted ? "" : tcfg.value("filenameBG", "title_bg");
  const repeat = tcfg.number("backScriptLoopFlag", 0) !== 0 ? 1 : 0;

  const sBytes = latin1ToBytes(scriptName);
  const bgKey = bgName ? (bgName.includes("/") ? bgName.toLowerCase() : `sys/${bgName.toLowerCase()}`).replace(/\.dwq$/i, "") : "";
  const bBytes = latin1ToBytes(bgKey);
  const sPtr = sBytes.length ? allocBytes(sBytes) : 0;
  const bPtr = bBytes.length ? allocBytes(bBytes) : 0;
  try {
    wasm._nnn_configure_menu_background(handle, 4, sPtr, sBytes.length, bPtr, bBytes.length, repeat);
  } finally {
    if (sPtr) wasm._free(sPtr);
    if (bPtr) wasm._free(bPtr);
  }

  // Play title BGM if configured
  const bgmNum = assets.shared.titleBgmNumber ?? tcfg.number("bgmNumber", 1);
  if (bgmNum > 0) {
    wasm._nnn_menu_music(
      handle,
      bgmNum,
      tcfg.number("bgmLoop", 0),
      tcfg.number("bgmVolume", 0),
      tcfg.number("bgmFadeInTime", -1),
      tcfg.number("bgmRestartFlag", 1) !== 0 ? 1 : 0,
    );
  }

  syncParametersFromNative();
  renderer.screen = "TITLE";
  renderer.confirmModal = null;
  renderer.uiHidden = false;
  renderer.buildTitleItems(hasAnySaveFile(), Boolean(findLastSavePath()), readNamedVar);
  uploadSurfaceFromHandle();
}

function startNewStory(scenarioValue = 0) {
  const prev = handle;
  const cand = openFreshHandle(false);
  if (prev) wasm._nnn_close(prev);
  handle = cand;
  onTitle = false;
  replaying = false;
  autoMode = false;
  skipActive = false;
  pendingAdvance = false;
  pendingChoice = 0;
  currentFrame = null;
  lastFrameKey = "";
  activeInputDialogRequest = 0;

  // Apply scenario extension variable if launched via a scenario title button
  if (scenarioValue !== 0) {
    const varName = assets.title.value("extModeReturnVarName", "");
    if (varName) setStoryVar(varName, scenarioValue);
  }

  renderer.screen = "STORY";
  renderer.confirmModal = null;
  renderer.uiHidden = false;
  wasm._nnn_set_skip(handle, 0);
  syncParametersFromNative();

  // Execute initial step so the first scene/dialogue appears right away
  if (!wasm._nnn_tick(handle, 0, -1, -1, 0, 0, 0, metaPtr)) {
    throw new Error(`SYSTEMNNN_TICK_FAILED:${readLastError()}`);
  }
  refreshSurfaceAndFrame(readMeta(), true);
  wasm._nnn_reset_frame_pacing(handle);
}

// ---- Frame state decoding & synchronization ----
function uploadSurfaceFromHandle() {
  if (!handle || !renderer) return;
  const w = wasm._nnn_surface_width(handle);
  const h = wasm._nnn_surface_height(handle);
  const seq = wasm._nnn_surface_seq(handle);
  const ptr = wasm._nnn_surface_rgba_ptr(handle);
  if (!ptr || w <= 0 || h <= 0) return;
  if (w !== lastPublishedWidth || h !== lastPublishedHeight) {
    lastPublishedWidth = w;
    lastPublishedHeight = h;
    post({type: "size", width: w, height: h});
  }
  const rgba = wasm.HEAPU8.subarray(ptr, ptr + w * h * 4);
  renderer.uploadScene(rgba, w, h, seq);
}

function decodeB64Text(b64) {
  if (!b64) return "";
  return decoder.decode(base64ToBytes(b64));
}

function translateUiText(text) {
  if (!textHook?.hasTextRules || !text) return text;
  const singleByte = assets?.dialogueStyle?.singleByte ?? false;
  return textHook.resolveText(text, {singleByte}) ?? text;
}

function refreshSurfaceAndFrame(meta, forceDetails = false) {
  uploadSurfaceFromHandle();
  if (onTitle) return;

  const key = `${meta.wait}:${meta.word}:${meta.dialogueSeq}:${meta.scriptCursor}:${meta.drawMessage}:${meta.movie}:${meta.placeMode}:${meta.nativePanelMode}:${meta.filmSkip}:${meta.optionsAllowed}`;
  if (!forceDetails && key === lastFrameKey && currentFrame) {
    // Update fast-changing fields only (timed choice remaining, etc.)
    if (currentFrame.choiceInfo && meta.wait === WAIT_CHOICE) {
      currentFrame.choiceInfo[4] = meta.remaining;
    }
    return;
  }
  lastFrameKey = key;

  const len = wasm._nnn_frame_details_json(handle);
  if (len <= 0) return;
  const raw = JSON.parse(readBufString());

  const singleByte = assets.dialogueStyle.singleByte;
  const scriptName = decodeB64Text(raw.scriptB64);
  const speakerText = decodeB64Text(raw.speakerB64);
  let bodyText = decodeB64Text(raw.bodyB64);
  const displayText = decodeB64Text(raw.displayB64);
  const appendPrefixText = decodeB64Text(raw.appendPrefixB64);
  let finalSpeaker = speakerText;
  if (!finalSpeaker && bodyText && raw.command === 0x22220001) {
    const split = assets.dialogueStyle.splitMessage(bodyText, true);
    if (split.name) {
      finalSpeaker = split.name;
      bodyText = split.body;
    }
  }
  let rawSpeakerText = finalSpeaker;
  if (textHook?.hasTextRules) {
    const resolved = textHook.resolveDialogue({
      script: scriptName || null,
      tableIndex: raw.tableIndex ?? null,
      messageId: raw.messageId ?? null,
      speaker: finalSpeaker,
      body: bodyText,
      display: displayText,
      appendPrefix: appendPrefixText,
      singleByte,
    });
    finalSpeaker = resolved.speaker;
    rawSpeakerText = resolved.rawSpeaker;
    bodyText = resolved.body;
  }
  const bodyMarkup = parseDialogueMarkup(bodyText, singleByte, assets.dialogueStyle.rubyEnabled, false);

  const choices = (raw.choices || []).map(c => translateUiText(decodeB64Text(c)));
  const choiceMessages = (raw.choiceMessages || []).map(m => translateUiText(decodeB64Text(m)));
  const visuals = raw.visuals
    ? {
        portraitDepth: raw.visuals.portraitDepth,
        cutin: raw.visuals.cutin,
        portraits: (raw.visuals.portraits || []).map(p => ({
          ...p,
          image: decodeB64Text(p.imageB64),
        })),
        rows: (raw.visuals.rows || []).map(r => ({
          ...r,
          windowImage: decodeB64Text(r.windowImageB64),
        })),
      }
    : null;

  const modal = raw.modal
    ? {
        ...raw.modal,
        text: (raw.modal.textB64 || []).map(decodeB64Text),
        rows: (raw.modal.rows || []).map(r => ({
          id: r.id,
          flags: r.flags,
          label: translateUiText(decodeB64Text(r.labelB64)),
          asset: decodeB64Text(r.assetB64),
          detail: translateUiText(decodeB64Text(r.detailB64)),
        })),
      }
    : null;

  const prevSeq = currentFrame?.dialogueSeq ?? -1;
  currentFrame = {
    wait: meta.wait,
    word: meta.word,
    dialogueSeq: meta.dialogueSeq,
    frameMs: meta.frameMs,
    drawMessage: raw.drawMessage,
    optionsAllowed: raw.optionsAllowed,
    filmSkip: meta.filmSkip,
    windowType: raw.windowType,
    fontType: raw.fontType,
    windowVisible: raw.windowVisible,
    command: raw.command,
    layoutCommand: raw.layoutCommand,
    alreadyRead: raw.alreadyRead,
    messageId: raw.messageId,
    speakerText: finalSpeaker,
    rawSpeakerText,
    bodyText,
    bodyMarkup,
    choices,
    choiceMessages,
    choiceInfo: raw.choiceInfo,
    placeMode: raw.placeMode,
    places: raw.places || [],
    placeCharacters: raw.placeCharacters || [],
    visuals,
    modal,
    movie: raw.movie,
    nativePanelMode: meta.nativePanelMode,
    nativePanelSavable: meta.nativePanelSavable,
    skipEffective: Boolean(raw.skipEffective),
  };

  autoMode = Boolean(raw.autoMode);
  skipActive = Boolean(raw.skipActive);

  // Sync typewriter character count with Emberfall session
  // Note: nnn_text_characters(handle, dt) returns the *delta* revealed in this step, not the total!
  const glyphCount = bodyMarkup.glyphCount;
  if (meta.wait === WAIT_DIALOGUE && (meta.dialogueSeq !== prevSeq || forceDetails)) {
    wasm._nnn_set_text_length(handle, glyphCount, -1);
    const speed = paramsMap.get(NNNPARAM_MESSAGESPEED) ?? 2;
    if (speed >= 4 || skipActive || ctrlSkipHeld || currentFrame.skipEffective) {
      visibleGlyphs = glyphCount;
      textComplete = true;
      wasm._nnn_text_characters(handle, 1_000_000);
    } else {
      const initial = Math.max(0, raw.visibleText || 0);
      const delta = wasm._nnn_text_characters(handle, 0);
      visibleGlyphs = Math.min(glyphCount, initial + delta);
      textComplete = visibleGlyphs >= glyphCount;
    }
    if (raw.messageId > 0) {
      wasm._nnn_mark_read(handle, raw.messageId >>> 0);
    }
    if (meta.scriptCursor >= 0) {
      wasm._nnn_capture_backlog_jump(handle, meta.scriptCursor);
    }
    renderer.choiceFocus = -1;
  } else if (meta.wait === WAIT_CHOICE) {
    visibleGlyphs = glyphCount;
    textComplete = true;
    if (renderer.choiceFocus < 0 && choices.length > 0) renderer.choiceFocus = 0;
  } else if (meta.wait !== WAIT_DIALOGUE) {
    visibleGlyphs = glyphCount;
    textComplete = true;
  }

  // Handle Wait::Modal
  if (meta.wait === WAIT_MODAL && modal) {
    if (modal.mode === MODAL_NAME_INPUT || modal.mode === MODAL_KANJI_INPUT) {
      if (activeInputDialogRequest !== modal.request) {
        activeInputDialogRequest = modal.request;
        const fields =
          modal.mode === MODAL_NAME_INPUT
            ? [
                {label: "姓", value: modal.text[0] || "", maxChars: Math.max(1, Math.floor((modal.limits[0] || 12) / 2))},
                {label: "名", value: modal.text[1] || "", maxChars: Math.max(1, Math.floor((modal.limits[1] || 12) / 2))},
              ]
            : [{label: "输入", value: modal.text[0] || "", maxChars: Math.max(1, Math.floor((modal.limits[0] || 16) / 2))}];
        post({
          type: "inputDialog",
          dialog: {
            request: modal.request,
            title: modal.mode === MODAL_NAME_INPUT ? "角色姓名输入" : "文字输入",
            hint: "请输入内容后点击确定",
            fields,
            allowCancel: true,
          },
        });
      }
    } else if (renderer.screen === "STORY") {
      renderer.screen = "MODAL";
    }
  } else if (renderer.screen === "MODAL" && meta.wait !== WAIT_MODAL) {
    renderer.screen = "STORY";
  }

  // Persist progress if script requested system save or gallery unlocked new items
  const galRev = wasm._nnn_gallery_revision(handle);
  if (raw.systemSaveRequested || galRev !== lastGalleryRev) {
    lastGalleryRev = galRev;
    persistProgress(false);
  }
}

function loadBacklogFromNative() {
  if (!handle) {
    cachedBacklog = [];
    return;
  }
  const len = wasm._nnn_backlog_json(handle);
  if (len <= 0) {
    cachedBacklog = [];
    return;
  }
  try {
    const raw = JSON.parse(readBufString());
    const singleByte = assets?.dialogueStyle?.singleByte ?? false;
    cachedBacklog = raw.map(row => {
      const rawSpeaker = decodeB64Text(row.speakerB64);
      const rawBody = decodeB64Text(row.bodyB64);
      const resolved = textHook?.hasTextRules
        ? textHook.resolveDialogue({
            speaker: rawSpeaker,
            body: rawBody,
            display: rawSpeaker ? `${rawSpeaker}\n${rawBody}` : rawBody,
            singleByte,
          })
        : {speaker: rawSpeaker, rawSpeaker, body: rawBody};
      return {
        speaker: resolved.speaker,
        rawSpeaker: resolved.rawSpeaker,
        body: resolved.body,
        color: row.color ?? -1,
        jumpId: row.jumpId || 0,
        voices: (row.voices || []).map(v => base64ToBytes(v)),
      };
    });
  } catch {
    cachedBacklog = [];
  }
}

function openOverlay(screenName, fromScreen = null) {
  if (fromScreen) overlayReturnScreen = fromScreen;
  if (screenName === "SAVE" || screenName === "LOAD") {
    slotCache.clear();
    refreshVisibleSlotPage(screenName === "SAVE");
  } else if (screenName === "BACKLOG") {
    loadBacklogFromNative();
    renderer.backlogScroll = Number.MAX_SAFE_INTEGER; // Snap to most recent line
  } else if (screenName === "SETTINGS") {
    syncParametersFromNative();
  }
  renderer.screen = screenName;
  renderer.focusedId = null;
  renderer.confirmModal = null;
}

function closeOverlay() {
  if (renderer.confirmModal) {
    renderer.confirmModal = null;
    return;
  }
  if (renderer.screen === "CG_VIEW") {
    renderer.screen = "GALLERY";
    renderer.galleryCg = null;
    return;
  }
  if (renderer.screen === "GALLERY" && renderer.playingBgm >= 0) {
    const prevTrack = renderer.playingBgm;
    renderer.playingBgm = -1;
    wasm._nnn_stop_gallery_music(handle);
    wasm._nnn_set_listen_bgm_param(handle, 0, prevTrack);
  }
  if (
    renderer.screen === "SAVE" ||
    renderer.screen === "LOAD" ||
    renderer.screen === "BACKLOG" ||
    renderer.screen === "SETTINGS" ||
    renderer.screen === "GALLERY"
  ) {
    if (overlayReturnScreen === "TITLE") {
      renderer.screen = "TITLE";
      renderer.buildTitleItems(hasAnySaveFile(), Boolean(findLastSavePath()), readNamedVar);
    } else if (overlayReturnScreen === "MENU") {
      renderer.screen = "MENU";
      overlayReturnScreen = "STORY";
    } else {
      renderer.screen = "STORY";
      wasm._nnn_reset_frame_pacing(handle);
    }
    renderer.focusedId = null;
    return;
  }
  if (renderer.screen === "MENU") {
    renderer.screen = "STORY";
    renderer.focusedId = null;
    wasm._nnn_reset_frame_pacing(handle);
  }
}

// ---- UI Renderer callbacks ----
const rendererCallbacks = {
  onTitleAction(item) {
    if (!item || !item.enabled) return;
    if (item.action === "START" || item.action === "SCENARIO") {
      startNewStory(item.scenario || 0);
    } else if (item.action === "LOAD") {
      openOverlay("LOAD", "TITLE");
    } else if (item.action === "LAST_LOAD" || item.action === "CONTINUE") {
      const last = findLastSavePath();
      if (last) loadFromFile(last, "继续上次进度");
      else renderer.showToast("没有可读取的存档");
    } else if (item.action === "SETTINGS") {
      openOverlay("SETTINGS", "TITLE");
    } else if (item.action === "EXTRAS") {
      openOverlay("GALLERY", "TITLE");
    } else if (item.action === "EXIT") {
      renderer.openConfirm({
        title: "退出游戏",
        message: "确认退出当前游戏吗？",
        onConfirm: () => {
          renderer.confirmModal = null;
          persistProgress(true);
          stopped = true;
          clearTimeout(timer);
          post({type: "exit"});
        },
      });
    } else if (item.action === "MODE" && item.mode > 0) {
      if (wasm._nnn_open_modal(handle, item.mode, 4)) {
        refreshSurfaceAndFrame(readMeta(), true);
      }
    }
  },

  onStoryAction(action) {
    if (onTitle) return;
    if (action === "MENU") {
      openOverlay("MENU", "STORY");
    } else if (action === "SAVE") {
      openOverlay("SAVE", "STORY");
    } else if (action === "LOAD") {
      openOverlay("LOAD", "STORY");
    } else if (action === "CONFIG") {
      openOverlay("SETTINGS", "STORY");
    } else if (action === "BACKLOG") {
      openOverlay("BACKLOG", "STORY");
    } else if (action === "HIDE") {
      renderer.uiHidden = !renderer.uiHidden;
    } else if (action === "AUTO") {
      autoMode = !autoMode;
      updateNativeParam(NNNPARAM_AUTOMODE, autoMode ? 1 : 0);
      renderer.showToast(autoMode ? "自动播放：开" : "自动播放：关", 1200);
    } else if (action === "SKIP") {
      skipActive = !skipActive;
      wasm._nnn_set_skip(handle, skipActive ? 1 : 0);
      renderer.showToast(skipActive ? "快进：开" : "快进：关", 1200);
    } else if (action === "QUICK_SAVE") {
      saveToFile("quick.sav", -1, "快速存档已保存");
    } else if (action === "QUICK_LOAD") {
      if (hasQuickSave()) {
        loadFromFile("quick.sav", "快速存档已读取");
      } else {
        renderer.showToast("暂无快速存档");
      }
    } else if (action === "FILM_SKIP") {
      wasm._nnn_request_film_skip(handle);
    }
  },

  onMenuAction(action) {
    if (action === "RESUME") {
      closeOverlay();
    } else if (action === "SAVE") {
      openOverlay("SAVE", "MENU");
    } else if (action === "LOAD") {
      openOverlay("LOAD", "MENU");
    } else if (action === "CONFIG") {
      openOverlay("SETTINGS", "MENU");
    } else if (action === "BACKLOG") {
      openOverlay("BACKLOG", "MENU");
    } else if (action === "HIDE") {
      renderer.screen = "STORY";
      renderer.uiHidden = true;
    } else if (action === "AUTO") {
      renderer.screen = "STORY";
      autoMode = !autoMode;
      updateNativeParam(NNNPARAM_AUTOMODE, autoMode ? 1 : 0);
    } else if (action === "SKIP") {
      renderer.screen = "STORY";
      skipActive = !skipActive;
      wasm._nnn_set_skip(handle, skipActive ? 1 : 0);
    } else if (action === "TITLE") {
      renderer.openConfirm({
        title: "返回标题",
        message: "确认返回标题画面吗？未保存的进度将会丢失。",
        onConfirm: () => {
          renderer.confirmModal = null;
          enterTitleScreen(false);
        },
      });
    }
  },

  onSlotSelect(saving, slotIndex) {
    const file = slotFileName(slotIndex);
    if (saving) {
      saveToFile(file, slotIndex, `已保存至 存档 ${slotIndex + 1}`);
    } else {
      loadFromFile(file, `已读取 存档 ${slotIndex + 1}`);
    }
  },

  onChoose(oneBasedIndex) {
    pendingChoice = oneBasedIndex;
  },

  onSetParam(id, value) {
    updateNativeParam(id, value);
  },

  onPlaySe(soundId, voiceId) {
    if (!handle) return;
    if (soundId >= 0) wasm._nnn_play_system_se(handle, soundId);
    if (voiceId >= 0) wasm._nnn_play_button_voice(handle, voiceId);
  },

  onReplayVoice(rawBytes) {
    if (!handle || !rawBytes || !rawBytes.length) return;
    const ptr = allocBytes(rawBytes);
    try {
      wasm._nnn_replay_backlog_voice(handle, ptr, rawBytes.length);
    } finally {
      wasm._free(ptr);
    }
  },

  onBacklogJump(jumpId) {
    if (!handle || !jumpId) return;
    const lo = jumpId >>> 0;
    const hi = Math.floor(jumpId / 0x100000000) >>> 0;
    if (wasm._nnn_restore_backlog_jump(handle, lo, hi, metaPtr)) {
      renderer.screen = "STORY";
      refreshSurfaceAndFrame(readMeta(), true);
      renderer.showToast("已跳转至历史节点");
    }
  },

  onPlayBgm(name, index = 0) {
    if (!handle || !name) return;
    const bytes = latin1ToBytes(name);
    const ptr = allocBytes(bytes);
    try {
      wasm._nnn_play_gallery_music(handle, ptr, bytes.length, 0, 100);
      wasm._nnn_set_listen_bgm_param(handle, 1, index > 0 ? index : 0);
    } finally {
      wasm._free(ptr);
    }
  },

  onStopBgm(index = 0) {
    if (!handle) return;
    wasm._nnn_stop_gallery_music(handle);
    wasm._nnn_set_listen_bgm_param(handle, 0, index > 0 ? index : 0);
  },

  onModalAction(request, action, value) {
    if (!handle) return;
    const res = wasm._nnn_act_modal(handle, request, action, value);
    if (res === 4 || res === 5) {
      if (res === 5) onTitle = false;
      renderer.screen = onTitle ? "TITLE" : "STORY";
    }
    refreshSurfaceAndFrame(readMeta(), true);
  },

  onCloseOverlay() {
    closeOverlay();
  },

  onRightClick() {
    if (renderer.confirmModal) {
      renderer.confirmModal = null;
      return;
    }
    if (renderer.screen === "STORY") {
      if (renderer.uiHidden) {
        renderer.uiHidden = false;
      } else {
        openOverlay("MENU", "STORY");
      }
    } else if (renderer.screen !== "TITLE") {
      closeOverlay();
    }
  },
};

// ---- Input handling (coalesced onto 60 Hz frame ticks) ----
function requestStoryAdvance() {
  if (onTitle || renderer.screen !== "STORY") return;
  if (renderer.uiHidden) {
    renderer.uiHidden = false;
    return;
  }
  if (autoMode) {
    autoMode = false;
    updateNativeParam(NNNPARAM_AUTOMODE, 0);
  }
  if (skipActive) {
    skipActive = false;
    wasm._nnn_set_skip(handle, 0);
  }
  if (currentFrame?.wait === WAIT_DRAW || currentFrame?.wait === WAIT_OVERLAP) {
    if (!wasm._nnn_request_advance(handle)) return;
  }
  if (currentFrame?.wait === WAIT_DIALOGUE && !textComplete) {
    // Instantly complete typewriter reveal on first click without stalling WASM
    const total = currentFrame.bodyMarkup.glyphCount;
    wasm._nnn_request_advance(handle);
    visibleGlyphs = total;
    textComplete = true;
    return;
  }
  if (currentFrame?.wait === WAIT_DIALOGUE) {
    if (!wasm._nnn_request_advance(handle)) return;
  }
  if (currentFrame?.wait === WAIT_CHOICE) {
    if (renderer.choiceFocus >= 0 && renderer.choiceFocus < currentFrame.choices.length) {
      pendingChoice = renderer.choiceFocus + 1;
    }
    return;
  }
  // Coalesce rapid clicks: setting boolean avoids piling up multiple synchronous WASM steps per frame.
  pendingAdvance = true;
}

function applyInput(input) {
  if (stopped || !renderer || !handle) return;

  if (input.kind === "cursor") {
    renderer.onPointerMove(input.x, input.y);
    return;
  }

  if (input.kind === "pointer") {
    if (input.pressed) {
      if (input.button === 0) pointerHeld = true;
      const handled = renderer.onPointerDown(input.button, input.x, input.y);
      if (!handled && input.button === 0 && renderer.screen === "STORY") {
        if (currentFrame?.wait === WAIT_NATIVE_PANEL) {
          wasm._nnn_native_panel_input(handle, input.x, input.y, 1, 0);
        } else {
          requestStoryAdvance();
        }
      }
    } else {
      if (input.button === 0) pointerHeld = false;
      renderer.onPointerUp(input.button, input.x, input.y);
    }
    return;
  }

  if (input.kind === "wheel") {
    if (renderer.confirmModal) return;
    if (renderer.screen === "BACKLOG") {
      const step = input.deltaY > 0 ? 3 : -3;
      renderer.backlogScroll = clamp(renderer.backlogScroll + step, 0, renderer.backlogMaxScroll || 0);
    } else if (renderer.screen === "STORY") {
      if (input.deltaY < 0) openOverlay("BACKLOG", "STORY");
      else if (input.deltaY > 0) requestStoryAdvance();
    }
    return;
  }

  if (input.kind === "release") {
    pointerHeld = false;
    renderer.pointerDown = false;
    renderer.activeSlider = null;
    if (ctrlSkipHeld) {
      ctrlSkipHeld = false;
      wasm._nnn_set_ctrl_skip(handle, 0);
    }
    return;
  }

  if (input.kind === "key") {
    const {code, pressed, repeat} = input;
    if (code === "ControlLeft" || code === "ControlRight") {
      if (ctrlSkipHeld !== pressed) {
        ctrlSkipHeld = pressed;
        wasm._nnn_set_ctrl_skip(handle, pressed ? 1 : 0);
      }
      return;
    }
    if (!pressed) return;

    if (code === "Escape") {
      rendererCallbacks.onRightClick();
      return;
    }

    if (renderer.confirmModal) {
      if (code === "Backspace") {
        renderer.confirmModal.onCancel();
      } else if (code === "ArrowLeft" || code === "ArrowRight" || code === "Tab") {
        renderer.moveFocus(1);
      } else if (code === "Enter" || code === "Space") {
        if (!renderer.activateFocused()) {
          renderer.confirmModal.onConfirm();
        }
      }
      return;
    }

    if (renderer.screen === "BACKLOG") {
      if (code === "ArrowUp" || code === "PageUp") {
        renderer.backlogScroll = Math.max(0, renderer.backlogScroll - (code === "PageUp" ? 8 : 2));
      } else if (code === "ArrowDown" || code === "PageDown") {
        renderer.backlogScroll = Math.min(renderer.backlogMaxScroll || 0, renderer.backlogScroll + (code === "PageDown" ? 8 : 2));
      } else if (code === "KeyB" || code === "Backspace") {
        closeOverlay();
      }
      return;
    }

    if (renderer.screen === "STORY") {
      if (code === "Space" || code === "Enter") {
        if (!repeat || textComplete) requestStoryAdvance();
      } else if (code === "ArrowUp" || code === "ArrowDown") {
        if (currentFrame?.wait === WAIT_CHOICE && currentFrame.choices.length > 0) {
          const d = code === "ArrowUp" ? -1 : 1;
          renderer.choiceFocus =
            (renderer.choiceFocus < 0 ? 0 : renderer.choiceFocus + d + currentFrame.choices.length) %
            currentFrame.choices.length;
        }
      } else if (code === "KeyA" && !repeat) {
        rendererCallbacks.onStoryAction("AUTO");
      } else if (code === "KeyM" && !repeat) {
        rendererCallbacks.onStoryAction("MENU");
      } else if (code === "KeyS" && !repeat) {
        rendererCallbacks.onStoryAction("SAVE");
      } else if (code === "KeyL" && !repeat) {
        rendererCallbacks.onStoryAction("LOAD");
      } else if (code === "F5" && !repeat) {
        rendererCallbacks.onStoryAction("QUICK_SAVE");
      } else if (code === "F9" && !repeat) {
        rendererCallbacks.onStoryAction("QUICK_LOAD");
      } else if ((code === "KeyB" || code === "PageUp") && !repeat) {
        rendererCallbacks.onStoryAction("BACKLOG");
      } else if (code === "KeyH" && !repeat) {
        rendererCallbacks.onStoryAction("HIDE");
      }
      return;
    }

    // Menu / Title / Slots / Settings / Gallery / Modal navigation
    if (code === "Backspace" || (code === "KeyM" && renderer.screen === "MENU")) {
      if (renderer.screen !== "TITLE") closeOverlay();
      return;
    }
    if (code === "ArrowUp" || code === "ArrowLeft") {
      renderer.moveFocus(-1);
    } else if (code === "ArrowDown" || code === "ArrowRight" || code === "Tab") {
      renderer.moveFocus(1);
    } else if (code === "Enter" || code === "Space") {
      renderer.activateFocused();
    } else if (code === "F9" && !repeat && renderer.screen === "TITLE") {
      if (hasQuickSave()) loadFromFile("quick.sav", "快速存档已读取");
    }
  }
}

// ---- Main 60 Hz frame step & render loop ----
function scheduleNextFrame() {
  if (stopped || paused) return;
  const now = performance.now();
  if (nextFrameDeadline <= 0) {
    nextFrameDeadline = now + FRAME_INTERVAL_MS;
  } else {
    nextFrameDeadline += FRAME_INTERVAL_MS;
    if (nextFrameDeadline < now - FRAME_INTERVAL_MS) {
      nextFrameDeadline = now;
    }
  }
  const delay = Math.max(0, Math.round(nextFrameDeadline - now));
  timer = setTimeout(() => stepFrame(performance.now()), delay);
}

function buildRenderState() {
  if (renderer.screen === "SAVE" || renderer.screen === "LOAD") {
    refreshVisibleSlotPage(renderer.screen === "SAVE");
  }
  return {
    frame: currentFrame,
    visibleGlyphs,
    textComplete,
    autoMode,
    skipActive: skipActive || ctrlSkipHeld,
    replaying,
    hasQuickSave: hasQuickSave(),
    windowOpacity: clamp(100 - (paramsMap.get(NNNPARAM_WINDOWPERCENT) ?? 0), 0, 100),
    changeReadColor: (paramsMap.get(NNNPARAM_CHANGEREADMESSAGECOLORSWITCH) ?? 0) !== 0,
    changeSelectColor: (paramsMap.get(NNNPARAM_CHANGESELECTMESSAGECOLORSWITCH) ?? 0) !== 0,
    messageWindowIndex: auxState[1] || 0,
    params: paramsMap,
    slotLayout: renderer.screen === "SAVE" ? saveLayout : loadLayout,
    slotEntries: slotCache,
    backlog: cachedBacklog,
  };
}

function stepFrame(now) {
  if (stopped || paused) return;
  try {
    const dt = lastStepNow > 0 ? clamp(Math.round(now - lastStepNow), 0, MAX_STEP_DT_MS) : 16;
    lastStepNow = now;

    if (onTitle) {
      if (renderer.screen === "TITLE") {
        if (!wasm._nnn_tick(handle, dt, renderer.cursorX, renderer.cursorY, 0, 0, 0, metaPtr)) {
          throw new Error(`SYSTEMNNN_TITLE_TICK_FAILED:${readLastError()}`);
        }
        const meta = readMeta();
        uploadSurfaceFromHandle();
        if (meta.titleEnded) {
          wasm._nnn_restart_title(handle);
        }
      }
    } else if (renderer.screen === "STORY" || renderer.screen === "MODAL") {
      // Advance typewriter text during dialogue (nnn_text_characters returns delta revealed this tick)
      if (currentFrame?.wait === WAIT_DIALOGUE && !textComplete) {
        const total = currentFrame.bodyMarkup.glyphCount;
        const delta = wasm._nnn_text_characters(handle, dt);
        visibleGlyphs = Math.min(total, visibleGlyphs + delta);
        textComplete = visibleGlyphs >= total;
      }

      let advance = pendingAdvance ? 1 : 0;
      const choice = pendingChoice;
      pendingAdvance = false;
      pendingChoice = 0;

      // Auto-mode / skip progression (matches upstream GameRunner.java:2077-2079)
      const skipAll = (paramsMap.get(NNNPARAM_SKIPMODE) ?? 0) !== 0;
      const skipping =
        Boolean(currentFrame?.skipEffective) ||
        ((skipActive || ctrlSkipHeld) && (Boolean(currentFrame?.alreadyRead) || skipAll));
      if (!advance && currentFrame) {
        if (currentFrame.wait === WAIT_DIALOGUE) {
          if (skipping && textComplete) {
            advance = 1;
          } else if (autoMode && textComplete && wasm._nnn_auto_ready(handle, dt, 1)) {
            advance = 1;
          }
        } else if (skipping && (currentFrame.wait === WAIT_DRAW || currentFrame.wait === WAIT_OVERLAP)) {
          advance = 1;
        }
      }

      // Gracefully continue past unplayable PC movie commands (AVI/MPG/WMV) so story never hangs
      if (currentFrame?.wait === WAIT_MOVIE) {
        advance = 1;
      }

      if (currentFrame?.wait === WAIT_MODAL && currentFrame.modal) {
        wasm._nnn_advance_modal(handle, currentFrame.modal.request, 1);
      }

      const shouldTick =
        advance !== 0 ||
        choice !== 0 ||
        currentFrame === null ||
        currentFrame.wait === WAIT_RUNNING ||
        currentFrame.wait === WAIT_DRAW ||
        currentFrame.wait === WAIT_OVERLAP ||
        currentFrame.wait === WAIT_MOVIE ||
        currentFrame.wait === WAIT_NATIVE_PANEL ||
        (currentFrame.wait === WAIT_CHOICE && (currentFrame.choiceInfo?.[0] || 0) > 0) ||
        skipActive ||
        ctrlSkipHeld;

      if (shouldTick) {
        const ok = wasm._nnn_tick(
          handle,
          dt,
          renderer.cursorX,
          renderer.cursorY,
          advance,
          choice,
          pointerHeld ? 1 : 0,
          metaPtr,
        );
        if (!ok) {
          throw new Error(`SYSTEMNNN_STORY_TICK_FAILED:${readLastError()}`);
        }
        const meta = readMeta();
        if (meta.wait === WAIT_ENDED) {
          if (meta.exited) {
            persistProgress(true);
            stopped = true;
            post({type: "exit"});
            return;
          }
          enterTitleScreen(false);
        } else {
          refreshSurfaceAndFrame(meta, false);
        }
      }
    }

    renderer.render(buildRenderState(), now);
    frames += 1;
    postStatus(false);
  } catch (error) {
    fail(error);
    return;
  }
  if (!stopped && !paused) {
    scheduleNextFrame();
  }
}

function fail(error) {
  stopped = true;
  clearTimeout(timer);
  post({type: "failure", error: String(error?.stack || error)});
}

async function captureScreenshot() {
  if (!renderer || !canvas) {
    throw new Error("SYSTEMNNN_SCREENSHOT_UNAVAILABLE");
  }
  const width = canvas.width;
  const height = canvas.height;
  const img = renderer.ctx.getImageData(0, 0, width, height);
  const copy = new Uint8ClampedArray(img.data);
  return {kind: "rgba", width, height, buffer: copy.buffer};
}

async function registerHostFont(fontBuffer) {
  if (!fontBuffer || typeof FontFace !== "function" || !self.fonts) {
    return false;
  }
  try {
    const hostFontBytes = new Uint8Array(fontBuffer);
    const hostProbe = probeSfntFont(hostFontBytes);
    const face = new FontFace(HOST_FONT_FAMILY, hostFontBytes, hostProbe.fontFaceDescriptors);
    await face.load();
    self.fonts.add(face);
    return true;
  } catch {
    return false;
  }
}

async function start(message) {
  stateBuf = new Int32Array(message.shared, 0, 4);
  dataBuf = new Uint8Array(message.shared, 16);
  sampleRate = Math.max(8000, message.sampleRate || 48000);
  canvas = message.canvas;

  textHook = message.textHook ? SystemNnnTextHook.parse(message.textHook) : null;

  // Register bundled host CJK font inside the Worker with variable `wght` axis descriptors
  // so regular text pins to wght=400.0 instead of Thin default (100.0) or faux-bold.
  await registerHostFont(message.font);

  globalThis.nnnEncodeFilenameCp932 = encodeCp932Filename;

  wasm = await createSystemNnnWasm({
    locateFile: path => (path.endsWith(".wasm") ? message.wasmURL : path),
    printErr: () => {},
  });

  vfs = new ContentIoVfs(message.files, readAtSync);
  vfs.mount(wasm.FS, "/game");
  try { wasm.FS.mkdir("/save"); } catch {}
  try { wasm.FS.mkdir("/save/chart"); } catch {}

  store = new SaveStore(message.identity, message.restore);
  decoder = GameTextDecoder.fromVfs(vfs, message.textEncoding || "auto");

  // Allocate small reusable WASM scratch buffers
  metaPtr = wasm._malloc(20 * 4);
  auxPtr = wasm._malloc(36 * 4);
  sharedPtr = wasm._malloc(28 * 4);
  rootPathPtr = allocCString("/game");

  // Open initial session (analyzes .exe if emberfall-system.cfg missing)
  handle = openFreshHandle(true);
  restorePersistedState(handle);
  contextToken = wasm._nnn_retain_context(handle);

  const sharedArr = new Int32Array(28);
  const scCount = wasm._nnn_shared_config(handle, sharedPtr);
  if (scCount > 0) {
    sharedArr.set(wasm.HEAP32.subarray(sharedPtr >> 2, (sharedPtr >> 2) + Math.min(28, scCount)));
  }

  assets = new GameUiAssets(vfs, decoder, decodeUiSprite, sharedArr);
  saveLayout = buildSaveLayout(assets.save, assets.game, assets.dataFile, true);
  loadLayout = buildSaveLayout(assets.load, assets.game, assets.dataFile, false);

  // Discover & probe any game-bundled TTF/OTF/TTC font against SC_COVERAGE_PROBE.
  let hasGameFont = false;
  let gameFontCoversSc = false;
  if (typeof FontFace === "function" && self.fonts) {
    const candidates = discoverBundledFontEntries(vfs, [assets.game, assets.printMessage]);
    for (const entry of candidates) {
      try {
        const fontBytes = vfs.readEntryBytes(entry, 64 * 1024 * 1024);
        if (!fontBytes || fontBytes.length === 0) continue;
        const probe = probeSfntFont(fontBytes);
        if (!probe.valid) continue;
        const gameFace = new FontFace(GAME_FONT_FAMILY, fontBytes, probe.fontFaceDescriptors);
        await gameFace.load();
        self.fonts.add(gameFace);
        hasGameFont = true;
        gameFontCoversSc = probe.coversSc;
        break;
      } catch {}
    }
  }
  const fontStack = resolveFontStack({
    hasGameFont,
    gameFontCoversSc,
    fontPriority: Boolean(textHook?.fontPriority),
  });
  renderer = new SystemNnnRenderer(canvas, assets, rendererCallbacks, {fontFamily: fontStack.fontFamily});

  // Audio pull channel (zero malloc per quantum)
  if (message.audioPort) {
    message.audioPort.onmessage = event => {
      if (stopped || !handle) return;
      try {
        const frameCount = Math.max(1, event.data | 0);
        const samples = frameCount * 2;
        if (samples > audioBufCap) {
          if (audioBufPtr) wasm._free(audioBufPtr);
          audioBufPtr = wasm._malloc(samples * 4);
          audioBufCap = samples;
        }
        const out = new Float32Array(samples);
        if (!paused && audioBufPtr) {
          wasm._nnn_pull_audio_f32(handle, audioBufPtr, frameCount);
          out.set(wasm.HEAPF32.subarray(audioBufPtr >> 2, (audioBufPtr >> 2) + samples));
        }
        message.audioPort.postMessage(out, [out.buffer]);
      } catch (error) {
        fail(error);
      }
    };
  }

  enterTitleScreen(true);
  renderer.render(buildRenderState(), performance.now());
  frames = 1;

  post({type: "started", ...store.status(), frames});
  lastStepNow = performance.now();
  nextFrameDeadline = lastStepNow;
  scheduleNextFrame();
}

globalThis.onmessage = async event => {
  const message = event.data;
  if (message.type === "start") {
    try {
      await start(message);
    } catch (error) {
      fail(error);
    }
    return;
  }
  if (message.type === "hostFont") {
    if (await registerHostFont(message.font) && renderer && !stopped) {
      renderer.render(buildRenderState(), performance.now());
    }
    return;
  }
  if (message.type === "input") {
    applyInput(message.input);
    return;
  }
  if (message.type === "acknowledge") {
    store?.acknowledge(message.revision);
    post({type: "status", ...store.status(), frames});
    return;
  }
  if (message.type === "pause") {
    paused = true;
    clearTimeout(timer);
    post({type: "result", id: message.id, value: true});
    return;
  }
  if (message.type === "resume") {
    if (paused && !stopped) {
      paused = false;
      if (handle) wasm._nnn_reset_frame_pacing(handle);
      lastStepNow = performance.now();
      nextFrameDeadline = lastStepNow;
      scheduleNextFrame();
    }
    post({type: "result", id: message.id, value: true});
    return;
  }
  if (message.type === "export") {
    try {
      persistProgress(false);
      post({type: "result", id: message.id, value: store.export()});
    } catch (error) {
      post({type: "result", id: message.id, error: String(error?.message || error)});
    }
    return;
  }
  if (message.type === "screenshot") {
    try {
      const value = await captureScreenshot();
      const transfers = value && value.kind === "rgba" ? [value.buffer] : [];
      globalThis.postMessage({type: "result", id: message.id, value}, transfers);
    } catch (error) {
      post({type: "result", id: message.id, error: String(error?.message || error)});
    }
    return;
  }
  if (message.type === "inputDialogResult") {
    try {
      activeInputDialogRequest = 0;
      const modal = currentFrame?.modal;
      if (handle && modal && modal.request === message.request) {
        const vals = Array.isArray(message.values) ? message.values : [];
        const isName = modal.mode === MODAL_NAME_INPUT;
        const enc0 = decoder.encodeInput(isName ? fullWidthName(vals[0] || "") : vals[0] || "");
        const enc1 = vals.length > 1 ? decoder.encodeInput(isName ? fullWidthName(vals[1] || "") : vals[1] || "") : new Uint8Array(0);
        const p0 = allocBytes(enc0);
        const p1 = allocBytes(enc1);
        try {
          wasm._nnn_complete_modal(
            handle,
            message.request,
            message.accepted ? 1 : 0,
            100,
            p0,
            enc0.length,
            p1,
            enc1.length,
            vals.length,
          );
        } finally {
          wasm._free(p0);
          wasm._free(p1);
        }
        refreshSurfaceAndFrame(readMeta(), true);
      }
      post({type: "result", id: message.id, value: true});
    } catch (error) {
      post({type: "result", id: message.id, error: String(error?.message || error)});
    }
  }
};
