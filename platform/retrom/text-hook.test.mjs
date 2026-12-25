import test from "node:test";
import assert from "node:assert/strict";
import {
  decodeTextHookBinary,
  encodeTextHookBinary,
  normalizeTextHookBytes,
  splitSystemNnnOuterTags,
  stripSystemNnnRuby,
  SystemNnnTextHook,
  TEXT_HOOK_FLAG_FONT_PRIORITY,
  TEXT_HOOK_MAGIC,
  TEXT_HOOK_VERSION,
} from "./text-hook.mjs";
import {parseDialogueMarkup} from "./ui-assets.mjs";

const ANOMALY_TEXT = "【Retrom实测】鲷鱼烧·邋遢·骤";

test("RTXTTHK1 binary encode/decode round-trips flags, speakers, byId, byText, and anomaly UTF-8", () => {
  const bin = encodeTextHookBinary({
    fontPriority: true,
    speakers: {"メイド": "女仆", "麻耶": "玛雅"},
    byId: {"spt/pr1.spt\x000": `${ANOMALY_TEXT}：序幕`},
    byText: {
      "僕の日常には――、": ANOMALY_TEXT,
      "「……この子、目覚めました」": "「【Retrom实测】鲷鱼烧·邋遢·骤，醒了。」",
    },
  });

  const magic = new TextDecoder().decode(bin.subarray(0, 8));
  assert.equal(magic, TEXT_HOOK_MAGIC);
  const view = new DataView(bin.buffer, bin.byteOffset, bin.byteLength);
  assert.equal(view.getUint32(8, true), TEXT_HOOK_VERSION);
  assert.equal(view.getUint32(12, true), TEXT_HOOK_FLAG_FONT_PRIORITY);

  const decoded = decodeTextHookBinary(bin);
  assert.equal(decoded.version, 1);
  assert.equal(decoded.fontPriority, true);
  assert.equal(decoded.speakers.get("メイド"), "女仆");
  assert.equal(decoded.byId.get("spt/pr1.spt\x000"), `${ANOMALY_TEXT}：序幕`);
  assert.equal(decoded.byText.get("僕の日常には――、"), ANOMALY_TEXT);

  const noPriorityBin = encodeTextHookBinary({fontPriority: false, byText: {"a": "b"}});
  assert.equal(decodeTextHookBinary(noPriorityBin).fontPriority, false);
});

test("normalizeTextHookBytes and decodeTextHookBinary strictly reject malformed payloads", () => {
  assert.equal(normalizeTextHookBytes(null), null);
  assert.equal(normalizeTextHookBytes(undefined), null);
  assert.equal(normalizeTextHookBytes(new Uint8Array(0)), null);
  assert.equal(normalizeTextHookBytes(new ArrayBuffer(0)), null);

  const valid = encodeTextHookBinary({fontPriority: true, byText: {"hi": "你好"}});
  assert.deepEqual(normalizeTextHookBytes(valid), valid);
  assert.deepEqual(normalizeTextHookBytes(valid.buffer), valid);
  // Subarray view slice works cleanly
  const padded = new Uint8Array(valid.length + 8);
  padded.set(valid, 4);
  assert.deepEqual(normalizeTextHookBytes(padded.subarray(4, 4 + valid.length)), valid);

  for (const bad of ["RTXTTHK1", 123, {}, true, []]) {
    assert.throws(() => normalizeTextHookBytes(bad), /SYSTEMNNN_TEXT_HOOK_INVALID/);
  }

  // Bad magic
  const badMagic = valid.slice();
  badMagic[0] = 0x58;
  assert.throws(() => decodeTextHookBinary(badMagic), /SYSTEMNNN_TEXT_HOOK_INVALID/);

  // Bad version
  const badVer = valid.slice();
  new DataView(badVer.buffer).setUint32(8, 2, true);
  assert.throws(() => decodeTextHookBinary(badVer), /SYSTEMNNN_TEXT_HOOK_INVALID/);

  // Truncated
  assert.throws(() => decodeTextHookBinary(valid.subarray(0, 12)), /SYSTEMNNN_TEXT_HOOK_INVALID/);
  assert.throws(() => decodeTextHookBinary(valid.subarray(0, valid.length - 1)), /SYSTEMNNN_TEXT_HOOK_INVALID/);

  // Trailing bytes
  const trailing = new Uint8Array(valid.length + 1);
  trailing.set(valid);
  assert.throws(() => decodeTextHookBinary(trailing), /SYSTEMNNN_TEXT_HOOK_INVALID/);

  // Invalid UTF-8 inside value
  const badUtf8 = valid.slice();
  badUtf8[badUtf8.length - 1] = 0xff;
  assert.throws(() => decodeTextHookBinary(badUtf8), /SYSTEMNNN_TEXT_HOOK_INVALID/);
});

test("SystemNnnTextHook resolves dialogue, speakers, CRLF normalization, unwrapped lines, and anomaly text", () => {
  const hook = SystemNnnTextHook.parse(
    encodeTextHookBinary({
      fontPriority: true,
      speakers: {
        "メイド": "女仆",
        "麻耶": "玛雅",
        "“たろ”": "“太郎”",
      },
      byText: {
        "僕の日常には――、": ANOMALY_TEXT,
        "流れゆく僕という一個の時間を彩色する感情の色彩が、はっきりと欠落しているのを感じる時があります。":
          "有时我会清楚地感到，给流逝的自我时光着色的情感色彩已然缺失。",
        "「……この子、目覚めました」": `「${ANOMALY_TEXT}……这孩子醒了」`,
        "ここはどこなのか？": "这里究竟是哪里？",
        "選択肢A": "选项A：鲷鱼烧",
        "選択肢B": "选项B：邋遢骤雨",
      },
    }),
  );

  // Trailing \r\n preserved while matching trimmed byText
  assert.equal(hook.resolveText("僕の日常には――、\r\n"), `${ANOMALY_TEXT}\r\n`);
  // Trailing fullwidth space + \r\n preserved
  assert.equal(hook.resolveText("ここはどこなのか？\u3000\r\n"), "这里究竟是哪里？\u3000\r\n");

  // Hard-wrapped .spt line matched against unwrapped dictionary key
  assert.equal(
    hook.resolveText("流れゆく僕という一個の時間を彩色する感情の色彩が、\r\nはっきりと欠落しているのを感じる時があります。\r\n"),
    "有时我会清楚地感到，给流逝的自我时光着色的情感色彩已然缺失。\r\n",
  );

  // Speaker + body resolution preserves rawSpeaker for namecol.xtx color lookup
  const dlg = hook.resolveDialogue({
    script: "spt/pro1.spt",
    tableIndex: 9,
    messageId: 0x00030009,
    speaker: "メイド",
    body: "「……この子、目覚めました」\r\n",
    display: "メイド\r\n「……この子、目覚めました」\r\n",
  });
  assert.equal(dlg.speaker, "女仆");
  assert.equal(dlg.rawSpeaker, "メイド");
  assert.equal(dlg.body, `「${ANOMALY_TEXT}……这孩子醒了」\r\n`);

  // Bracketed speaker lookup
  assert.equal(hook.resolveSpeaker("【麻耶】"), "【玛雅】");

  // Choices lookup
  assert.equal(hook.resolveText("選択肢A"), "选项A：鲷鱼烧");
  assert.equal(hook.resolveText("選択肢B"), "选项B：邋遢骤雨");

  // Anti-double-translation guard
  assert.equal(hook.resolveText(ANOMALY_TEXT), null);
  assert.equal(hook.resolveText(`${ANOMALY_TEXT}\r\n`), null);
});

test("SystemNnnTextHook preserves SystemNNN color, ruby, and emphasis markup codes and integrates with parseDialogueMarkup", () => {
  assert.deepEqual(splitSystemNnnOuterTags("#R危険な森#W\r\n"), ["#R", "危険な森", "#W\r\n"]);
  assert.deepEqual(splitSystemNnnOuterTags("#赤危険な森#白\n"), ["#赤", "危険な森", "#白\n"]);
  assert.equal(stripSystemNnnRuby("漢字#\uff3b\uff12かんじ\uff3dです", false), "漢字です");
  assert.equal(stripSystemNnnRuby("重要#\u5f37・・・\uff3dだ", false), "重要だ");
  assert.equal(stripSystemNnnRuby("Kanji#[5kanji]!", true), "Kanji!");

  const hook = SystemNnnTextHook.parse(
    encodeTextHookBinary({
      fontPriority: true,
      byText: {
        "危険な森": ANOMALY_TEXT,
        "漢字です": "这是简体汉字：鲷鱼烧·邋遢·骤",
        "#R赤文字#Wと#G緑文字#W": "#R红字#W与#G绿字（鲷鱼烧）#W",
      },
    }),
  );

  // Outer color tags peeled & restored cleanly
  const colored = hook.resolveText("#R危険な森#W\r\n");
  assert.equal(colored, `#R${ANOMALY_TEXT}#W\r\n`);
  const parsedColored = parseDialogueMarkup(colored, false, true, false);
  assert.equal(parsedColored.text, `${ANOMALY_TEXT}\r\n`);
  assert.equal(parsedColored.colors[0].color, "#ff4444");
  assert.equal(parsedColored.glyphCount, [...ANOMALY_TEXT].length);

  // Fullwidth kanji color tags + inline ruby stripped for lookup, outer tags preserved
  const rubyColored = hook.resolveText("#緑漢字#\uff3b\uff12かんじ\uff3dです#白\r\n");
  assert.equal(rubyColored, "#緑这是简体汉字：鲷鱼烧·邋遢·骤#白\r\n");
  const parsedRuby = parseDialogueMarkup(rubyColored, false, true, false);
  assert.equal(parsedRuby.text, "这是简体汉字：鲷鱼烧·邋遢·骤\r\n");
  assert.equal(parsedRuby.colors[0].color, "#44ee44");

  // Inline tags carried directly inside translated entry
  const inlineTagged = hook.resolveText("#R赤文字#Wと#G緑文字#W\r\n");
  assert.equal(inlineTagged, "#R红字#W与#G绿字（鲷鱼烧）#W\r\n");
  const parsedInline = parseDialogueMarkup(inlineTagged, false, true, false);
  assert.equal(parsedInline.text, "红字与绿字（鲷鱼烧）\r\n");
  assert.equal(parsedInline.colors.length, 4);
  assert.equal(parsedInline.colors[0].color, "#ff4444");
  assert.equal(parsedInline.colors[2].color, "#44ee44");
});

test("SystemNnnTextHook supports scoped byId, APPEND/LPRINT multi-segment split, and combined speaker+body fallback", () => {
  const hook = SystemNnnTextHook.parse(
    encodeTextHookBinary({
      fontPriority: true,
      byId: {
        "spt/pr1.spt\x000": `${ANOMALY_TEXT}（ID定位）`,
        "0": "单文件未限定ID不应误匹配其他脚本",
      },
      byText: {
        "一行目の文章。": "第一行文本。",
        "二行目の追記。": "第二行追加：邋遢·骤。",
        "グモルク\n「無意味だ、やめとけ」": "格莫克\n「毫无意义，住手吧」",
      },
    }),
  );

  // Scoped script\0tableIndex matches exactly
  assert.equal(
    hook.resolveText("僕の日常には――、\r\n", {script: "spt/pr1.spt", tableIndex: 0}),
    `${ANOMALY_TEXT}（ID定位）`,
  );

  // Different script with tableIndex=0 MUST NOT collide with unscoped single-file byId["0"]!
  assert.equal(hook.resolveText("未翻译文本", {script: "spt/pr2.spt", tableIndex: 0}), null);

  // Explicit id option still resolves unscoped byId
  assert.equal(hook.resolveText("任意文本", {id: "0"}), "单文件未限定ID不应误匹配其他脚本");

  // APPEND prefix+tail independent translation
  assert.equal(
    hook.resolveText("一行目の文章。\r\n二行目の追記。\r\n", {
      appendPrefix: "一行目の文章。\r\n",
    }),
    "第一行文本。\r\n第二行追加：邋遢·骤。\r\n",
  );

  // Multi-line LPRINT segment fallback without explicit appendPrefix
  assert.equal(
    hook.resolveText("一行目の文章。\r\n二行目の追記。\r\n"),
    "第一行文本。\r\n第二行追加：邋遢·骤。\r\n",
  );

  // Combined "speaker\r\nbody" fallback in raw .spt dictionary
  const combinedDlg = hook.resolveDialogue({
    script: "spt/pr2.spt",
    tableIndex: 9,
    speaker: "グモルク",
    body: "「無意味だ、やめとけ」\r\n",
    display: "グモルク\r\n「無意味だ、やめとけ」\r\n",
  });
  assert.equal(combinedDlg.speaker, "格莫克");
  assert.equal(combinedDlg.rawSpeaker, "グモルク");
  assert.equal(combinedDlg.body, "「毫无意义，住手吧」\r\n");
});

test("bridge.mjs create() accepts RTXTTHK1 options.textHook, rejects invalid types, and transfers bytes to Worker", async () => {
  const {abi, create} = await import("./bridge.mjs");
  assert.equal(abi, "systemnnn-host-v1");

  const origIso = Object.getOwnPropertyDescriptor(globalThis, "crossOriginIsolated");
  const origWorker = globalThis.Worker;
  const origFetch = globalThis.fetch;
  const origAudioContext = globalThis.AudioContext;
  const origWindow = globalThis.window;

  const posted = [];
  class FakeWorker {
    constructor(url, opts) {
      this.url = url;
      this.opts = opts;
      this.onmessage = null;
      this.onerror = null;
    }
    postMessage(msg, transfer) {
      posted.push({msg, transfer});
      if (msg.type === "start") {
        queueMicrotask(() => {
          this.onmessage?.({
            data: {type: "started", frames: 1, progress: false, revision: "0", changed: false},
          });
        });
      }
    }
    terminate() {}
  }

  const fakeCanvas = {
    style: {},
    width: 800,
    height: 600,
    addEventListener() {},
    removeEventListener() {},
    getBoundingClientRect: () => ({left: 0, top: 0, width: 800, height: 600}),
    transferControlToOffscreen: () => ({fakeOffscreen: true}),
  };

  Object.defineProperty(globalThis, "crossOriginIsolated", {value: true, configurable: true});
  globalThis.Worker = FakeWorker;
  globalThis.fetch = async () => ({ok: true, arrayBuffer: async () => new Uint8Array([1, 2, 3, 4]).buffer});
  globalThis.window = {addEventListener() {}, removeEventListener() {}};
  globalThis.AudioContext = class FakeAudioContext {
    constructor() {
      this.sampleRate = 48000;
      this.state = "running";
      this.destination = {};
      this.audioWorklet = {addModule: async () => {}};
    }
    createGain() {
      return {gain: {value: 1}, connect() {}, disconnect() {}};
    }
    async resume() {}
    async suspend() {}
    async close() {}
  };
  const origAudioWorkletNode = globalThis.AudioWorkletNode;
  globalThis.AudioWorkletNode = class FakeAudioWorkletNode {
    constructor() {
      this.port = {fakePort: true, postMessage() {}};
    }
    connect() {}
    disconnect() {}
  };

  try {
    // Rejects invalid options.textHook type immediately before spawning worker
    await assert.rejects(
      () =>
        create({
          canvas: fakeCanvas,
          files: [],
          readFile: async () => new Uint8Array(0),
          wasmURL: "systemnnn.wasm",
          workerURL: "systemnnn-worker.mjs",
          fontURL: "font.ttf",
          audioWorkletURL: "audio-worklet.mjs",
          textHook: "not-binary",
          onFailure() {},
        }),
      /SYSTEMNNN_TEXT_HOOK_INVALID/,
    );
    assert.equal(posted.length, 0);

    // Valid RTXTTHK1 Uint8Array is copied and transferred to worker start message
    const hookBin = encodeTextHookBinary({fontPriority: true, byText: {"テスト": ANOMALY_TEXT}});
    const game = await create({
      canvas: fakeCanvas,
      files: [],
      readFile: async () => new Uint8Array(0),
      wasmURL: "systemnnn.wasm",
      workerURL: "systemnnn-worker.mjs",
      fontURL: "font.ttf",
      audioWorkletURL: "audio-worklet.mjs",
      textHook: hookBin,
      onFailure() {},
    });
    assert.equal(posted.length, 1);
    assert.equal(posted[0].msg.type, "start");
    assert.ok(posted[0].msg.textHook instanceof ArrayBuffer);
    assert.deepEqual(new Uint8Array(posted[0].msg.textHook), hookBin);
    assert.ok(posted[0].transfer.includes(posted[0].msg.textHook));
    await game.close();

    // Empty Uint8Array normalizes to null (disabled)
    posted.length = 0;
    const gameNoHook = await create({
      canvas: fakeCanvas,
      files: [],
      readFile: async () => new Uint8Array(0),
      wasmURL: "systemnnn.wasm",
      workerURL: "systemnnn-worker.mjs",
      fontURL: "font.ttf",
      audioWorkletURL: "audio-worklet.mjs",
      textHook: new Uint8Array(0),
      onFailure() {},
    });
    assert.equal(posted[0].msg.textHook, null);
    await gameNoHook.close();
  } finally {
    if (origIso) Object.defineProperty(globalThis, "crossOriginIsolated", origIso);
    else delete globalThis.crossOriginIsolated;
    globalThis.Worker = origWorker;
    globalThis.fetch = origFetch;
    globalThis.AudioContext = origAudioContext;
    globalThis.AudioWorkletNode = origAudioWorkletNode;
    globalThis.window = origWindow;
  }
});
