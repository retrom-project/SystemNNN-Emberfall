import test from "node:test";
import assert from "node:assert/strict";
import {encodeCp932Filename, fullWidthName, GameTextDecoder, SjisTunnelDecoder} from "./text-decoder.mjs";

test("GameTextDecoder decodes CP932, GBK auto-detect, UTF-8, and full-width names", () => {
  // CP932 Japanese text: "テスト" = 83 65 83 58 83 67
  const jp = Uint8Array.of(0x83, 0x65, 0x83, 0x58, 0x83, 0x67);
  const decAuto = new GameTextDecoder(null, null, "auto");
  assert.equal(decAuto.decode(jp), "テスト");

  // CP932 Japanese punctuation-only line ("………！" = 81 63 81 63 81 63 81 49) must stay CP932, not GBK!
  const jpEllipsis = Uint8Array.of(0x81, 0x63, 0x81, 0x63, 0x81, 0x63, 0x81, 0x49);
  assert.equal(decAuto.decode(jpEllipsis), "………！");

  // GBK Chinese text: "中文测试" = D6 D0 CE C4 B2 E2 CA D4 (must auto-detect as GBK as well!)
  const zh = Uint8Array.of(0xd6, 0xd0, 0xce, 0xc4, 0xb2, 0xe2, 0xca, 0xd4);
  assert.equal(decAuto.decode(zh), "中文测试");
  const decGbk = new GameTextDecoder(null, null, "gbk");
  assert.equal(decGbk.decode(zh), "中文测试");

  // CP932 filename encoding round-trip
  const enc = encodeCp932Filename("テスト");
  assert.deepEqual(enc, jp);

  assert.equal(fullWidthName("Abc 1"), "\uff21\uff42\uff43\u3000\uff11");
});

test("SjisTunnelDecoder decodes VNTranslationTools tunnel codepoints", () => {
  // First tunnel pair: high=0x81, low=0x01 -> index 0 -> maps to U+4E2D ('中')
  const mapping = Uint8Array.of(0x2d, 0x4e);
  const tunnel = new SjisTunnelDecoder(mapping);
  const decoded = tunnel.decode(Uint8Array.of(0x81, 0x01, 0x41));
  assert.equal(decoded, "中A");
});
