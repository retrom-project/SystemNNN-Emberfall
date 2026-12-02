import test from "node:test";
import assert from "node:assert/strict";
import {parseDialogueMarkup, SpriteAnimation, UiConfig, windowBands} from "./ui-assets.mjs";

test("parseDialogueMarkup extracts ruby annotations and color runs", () => {
  const res = parseDialogueMarkup("漢字#\uff3b\uff12かんじ\uff3dと#G緑色#Wです", false, true, false);
  assert.equal(res.text, "漢字と緑色です");
  assert.equal(res.annotations.length, 1);
  assert.equal(res.annotations[0].label, "かんじ");
  assert.equal(res.colors.length >= 1, true);
  assert.equal(res.colors[0].color, "#44ee44");
});

test("SpriteAnimation computes loop and ping-pong patterns cleanly", () => {
  const loop = new SpriteAnimation(0, 0, 100, 40, 1, 3, 2, false);
  assert.equal(loop.cycle(), 3);
  assert.equal(loop.pattern(0), 0);
  assert.equal(loop.pattern(2), 2);

  const ping = new SpriteAnimation(0, 0, 100, 40, 7, 3, 2, false);
  assert.equal(ping.pingPong, true);
  assert.equal(ping.blend, true);
  assert.equal(ping.cycle(), 4);
  assert.equal(ping.pattern(3), 1);
});

test("windowBands and UiConfig handle defaults and layering", () => {
  const cfg = new UiConfig(new Map([["sizex", "800"], ["name", "ta_win"]]));
  assert.equal(cfg.number("sizeX", 0), 800);
  assert.equal(cfg.value("NAME", ""), "ta_win");
  assert.equal(windowBands(800, 200, 3, 50).length, 3);
});
