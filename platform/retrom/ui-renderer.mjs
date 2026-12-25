// Retrom SystemNNN self-drawn Canvas2D UI renderer & screen controller (GPL-2.0-only).
// Renders Title, Story (Dialogue + Choices + StoryControls), SystemMenu, Save/Load Slots,
// Backlog, Settings, Gallery (Omake/CG/BGM), Place/Script Modals, and self-drawn
// confirmation popups directly onto OffscreenCanvas inside the game Worker at 60 FPS.

import {
  buttonHitTest,
  ButtonSetup,
  clamp,
  loadBgmCatalog,
  loadCgCatalog,
  makeButtonSpec,
  makeSetupSpec,
  offsetForGlyphs,
  parseDialogueMarkup,
  readMenuModeButtons,
  SpriteAnimation,
  windowBands,
} from "./ui-assets.mjs";
import {DEFAULT_FONT_FAMILY, PINNED_REGULAR_WEIGHT} from "./font-probe.mjs";

function drawRoundRect(ctx, x, y, w, h, r) {
  const rad = Math.min(r, w / 2, h / 2);
  ctx.beginPath();
  ctx.moveTo(x + rad, y);
  ctx.arcTo(x + w, y, x + w, y + h, rad);
  ctx.arcTo(x + w, y + h, x, y + h, rad);
  ctx.arcTo(x, y + h, x, y, rad);
  ctx.arcTo(x, y, x + w, y, rad);
  ctx.closePath();
}

function drawFallbackButton(ctx, btn, hovered, pressed, enabled, fontFamily = DEFAULT_FONT_FAMILY) {
  ctx.save();
  ctx.globalAlpha = enabled ? 1 : 0.45;
  drawRoundRect(ctx, btn.x, btn.y, btn.w, btn.h, 6);
  ctx.fillStyle = !enabled
    ? "rgba(32, 38, 52, 0.82)"
    : pressed
      ? "rgba(58, 108, 212, 0.94)"
      : hovered
        ? "rgba(52, 74, 122, 0.92)"
        : "rgba(22, 28, 42, 0.86)";
  ctx.fill();
  ctx.lineWidth = hovered ? 2 : 1;
  ctx.strokeStyle = hovered ? "#9bc0ff" : "rgba(148, 170, 210, 0.55)";
  ctx.stroke();

  ctx.fillStyle = enabled ? "#f3f6ff" : "#9aa4b8";
  const fontSize = clamp(Math.floor(Math.min(btn.h * 0.48, 22)), 12, 24);
  ctx.font = `600 ${fontSize}px ${fontFamily}`;
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  ctx.fillText(btn.label || "", btn.x + btn.w / 2, btn.y + btn.h / 2 + 1, Math.max(8, btn.w - 12));
  ctx.restore();
}

function drawGameButton(ctx, btn, hovered, pressed, enabled, elapsedTicks, fontFamily = DEFAULT_FONT_FAMILY) {
  const stateIdx = !enabled ? 3 : pressed ? 2 : hovered ? 1 : 0;
  if (btn.sprite && btn.spec) {
    const anim = btn.spec.states[stateIdx];
    const drawn = anim && anim.draw(ctx, btn.sprite, btn.x, btn.y, btn.w, btn.h, elapsedTicks, 1);
    if (!drawn && btn.spec.states[0]) {
      const ok = btn.spec.states[0].draw(ctx, btn.sprite, btn.x, btn.y, btn.w, btn.h, 0, enabled ? 1 : 0.42);
      if (ok) return;
    } else if (drawn) {
      return;
    }
  }
  drawFallbackButton(ctx, btn, hovered, pressed, enabled, fontFamily);
}

function drawTextShadowed(ctx, text, x, y, fillStyle, shadowColor = "rgba(0,0,0,0.9)") {
  ctx.fillStyle = shadowColor;
  ctx.fillText(text, x + 1, y + 1);
  ctx.fillStyle = fillStyle;
  ctx.fillText(text, x, y);
}

function wrapLines(ctx, text, maxWidth) {
  const lines = [];
  for (const para of String(text || "").split(/\r\n|\n|\r/)) {
    if (!para) {
      lines.push("");
      continue;
    }
    let cur = "";
    for (const ch of para) {
      const next = cur + ch;
      if (cur && ctx.measureText(next).width > maxWidth) {
        lines.push(cur);
        cur = ch;
      } else {
        cur = next;
      }
    }
    if (cur) lines.push(cur);
  }
  return lines;
}

export class SystemNnnRenderer {
  constructor(canvas, assets, callbacks, options = {}) {
    this.canvas = canvas;
    this.ctx = canvas.getContext("2d", {alpha: false});
    this.assets = assets;
    this.cb = callbacks;
    this.fontFamily = options.fontFamily || DEFAULT_FONT_FAMILY;
    this.bodyFontWeight = clamp(
      assets?.game?.number?.("fontWeight", PINNED_REGULAR_WEIGHT) ?? PINNED_REGULAR_WEIGHT,
      PINNED_REGULAR_WEIGHT,
      700,
    );
    this.width = assets.shared.screenWidth || 800;
    this.height = assets.shared.screenHeight || 600;
    this.canvas.width = this.width;
    this.canvas.height = this.height;

    this.sceneCanvas = new OffscreenCanvas(this.width, this.height);
    this.sceneCtx = this.sceneCanvas.getContext("2d", {alpha: false});
    this.sceneImageData = this.sceneCtx.createImageData(this.width, this.height);
    this.lastSceneSeq = -1;

    this.cursorX = -1;
    this.cursorY = -1;
    this.pointerDown = false;
    this.focusedId = null;

    // Active overlay stack / screen state
    this.screen = "TITLE"; // TITLE | STORY | MENU | SAVE | LOAD | BACKLOG | SETTINGS | GALLERY | CG_VIEW | MODAL
    this.confirmModal = null; // {title, message, onConfirm, onCancel, art?, okBtn?, cancelBtn?}
    this.toast = null; // {text, untilMs}
    this.uiHidden = false;

    // Interactive button list rebuilt per layout state (used for hit-testing & rendering)
    this.buttons = [];
    this.sliders = [];
    this.activeSlider = null;

    // Screen-specific state
    this.titleItems = [];
    this.slotsPage = 0;
    this.backlogScroll = 0;
    this.backlogRows = [];
    this.settingsPage = 1;
    this.galleryTab = "HUB"; // HUB | CG | BGM
    this.galleryPage = 0;
    this.galleryCg = null;
    this.bgmTracks = [];
    this.cgEntries = [];
    this.playingBgm = -1;
    this.choiceFocus = -1;
    this.choicePage = 0;
    this.frameMs = assets.shared.defaultFrameMs || 20;

    // Animated waiting cursor setup
    this.cursorClips = [];
    this.cursorImages = [];
    this.cursorPos = [];
    this.initMessageCursor();
  }

  initMessageCursor() {
    const cfg = this.assets.messageCursor;
    this.cursorEnabled = this.assets.game.number("messageCursorCreateFlag", 1) !== 0;
    for (let i = 0; i < 4; i += 1) {
      const n = i + 1;
      const w = clamp(cfg.number(`sizeX${n}`, cfg.number("sizeX1", 32)), 1, 512);
      const h = clamp(cfg.number(`sizeY${n}`, cfg.number("sizeY1", 32)), 1, 512);
      const pat = cfg.number(`animePattern${n}`, cfg.number("animePattern1", 1));
      const spd = cfg.number(`animeSpeed${n}`, cfg.number("animeSpeed1", 1));
      const rev = cfg.number(`animeReverse${n}`, cfg.number("animeReverse1", 0)) !== 0 ? 3 : 1;
      this.cursorClips.push(new SpriteAnimation(0, 0, w, h, rev, pat, spd, true));
      this.cursorPos.push({
        x: cfg.number(`printX${n}`, i === 0 || i === 2 ? 0 : this.cursorPos[i - 1]?.x || 0),
        y: cfg.number(`printY${n}`, i === 0 || i === 2 ? 0 : this.cursorPos[i - 1]?.y || 0),
      });
      const baseName = cfg.value(`filenameCursor${n}`, cfg.value("filenameCursor1", "mes_cur"));
      this.cursorImages.push(this.assets.image(baseName));
    }
  }

  resize(width, height) {
    if (!width || !height || (width === this.width && height === this.height)) return;
    this.width = width;
    this.height = height;
    this.canvas.width = width;
    this.canvas.height = height;
    this.sceneCanvas.width = width;
    this.sceneCanvas.height = height;
    this.sceneImageData = this.sceneCtx.createImageData(width, height);
    this.lastSceneSeq = -1;
  }

  uploadScene(rgbaView, width, height, seq) {
    if (!rgbaView || !width || !height) return;
    if (width !== this.width || height !== this.height) this.resize(width, height);
    if (seq === this.lastSceneSeq) return;
    this.sceneImageData.data.set(rgbaView);
    this.sceneCtx.putImageData(this.sceneImageData, 0, 0);
    this.lastSceneSeq = seq;
  }

  showToast(text, durationMs = 2000) {
    this.toast = {text, untilMs: performance.now() + durationMs};
  }

  openConfirm({title, message, spriteName, onConfirm, onCancel, cfg}) {
    const w = 440;
    const h = 190;
    const x = Math.round((this.width - w) / 2);
    const y = Math.round((this.height - h) / 2);
    const art = spriteName ? this.assets.image(spriteName) : null;
    this.confirmModal = {
      title,
      message,
      art,
      x,
      y,
      w,
      h,
      cfg: cfg || null,
      onConfirm,
      onCancel: onCancel || (() => {
        this.confirmModal = null;
      }),
    };
  }

  buildTitleItems(hasAnySave, hasLastSave, readVar) {
    const cfg = this.assets.title;
    const basicActions = [
      {action: "START", label: "新游戏"},
      {action: "LOAD", label: "读取存档"},
      {action: "SETTINGS", label: "环境设定"},
      {action: "EXTRAS", label: "鉴赏模式"},
      {action: "EXIT", label: "退出游戏"},
    ];
    const hasExtras = Boolean(
      this.assets.vfs.findEntry("init", "omake.xtx") || this.assets.vfs.findEntry("init2", "omake.fxf"),
    );
    const basicCount = clamp(cfg.number("basicButtonNumber", basicActions.length), 0, 64);
    const rawButtons = readMenuModeButtons(cfg, readVar, basicCount, basicActions.length, true);
    const skinned =
      cfg.has("menu1Button1FileName") ||
      cfg.has("menu1Button1PrintX") ||
      cfg.has("menu1Button1PrintY") ||
      rawButtons.some(b => Boolean(b.setup.art.image));

    const items = [];
    for (const b of rawButtons) {
      const base = b.index < basicActions.length ? basicActions[b.index] : null;
      const action = base ? base.action : b.scenario !== 0 ? "SCENARIO" : "MODE";
      if (!skinned && (action === "MODE" || (action === "EXTRAS" && !hasExtras))) continue;
      let enabled = b.enabled && (action !== "EXTRAS" || hasExtras);
      if (action === "LOAD" && cfg.number("noSaveDataToMaskMenu", 0) !== 0 && !hasAnySave) enabled = false;
      const spec = skinned ? makeSetupSpec(b.setup) : null;
      const sprite = spec ? this.assets.image(spec.image) : null;
      items.push({
        id: `title_${items.length}`,
        action,
        label: b.label || base?.label || action,
        x: b.x,
        y: b.y,
        w: b.setup.width || 220,
        h: b.setup.height || 48,
        mode: b.mode,
        scenario: b.scenario,
        enabled,
        spec,
        sprite,
      });
    }

    if (skinned && cfg.number("EnableLastLoadButton", 0) > 0) {
      const lx = cfg.number("LastLoadPrintX", -1);
      const ly = cfg.number("LastLoadPrintY", -1);
      const lw = cfg.number("LastLoadSizeX", cfg.number("menu1Button1SizeX", 216));
      const lh = cfg.number("LastLoadSizeY", cfg.number("menu1Button1SizeY", 52));
      if (lx >= 0 && ly >= 0 && lw > 0 && lh > 0) {
        const spec = makeButtonSpec(cfg, "LastLoad", "menu1Button1", lw, lh);
        items.push({
          id: "title_lastload",
          action: "LAST_LOAD",
          label: "继续游戏",
          x: lx,
          y: ly,
          w: lw,
          h: lh,
          enabled: hasLastSave,
          spec,
          sprite: this.assets.image(spec.image),
        });
      }
    }

    if (!skinned || items.length === 0) {
      // Unskinned fallback layout centered near bottom-right / center.
      const fallback = items.length
        ? items
        : [
            {id: "t0", action: "START", label: "新游戏", enabled: true},
            {id: "t1", action: "LOAD", label: "读取存档", enabled: hasAnySave},
            {id: "t2", action: "SETTINGS", label: "环境设定", enabled: true},
            ...(hasExtras ? [{id: "t3", action: "EXTRAS", label: "鉴赏模式", enabled: true}] : []),
            {id: "t4", action: "EXIT", label: "退出游戏", enabled: true},
          ];
      const bw = 220;
      const bh = 44;
      const gap = 12;
      const startY = Math.round(this.height * 0.45);
      const startX = Math.round((this.width - bw) / 2);
      this.titleItems = fallback.map((item, idx) => ({
        ...item,
        x: startX,
        y: startY + idx * (bh + gap),
        w: bw,
        h: bh,
        spec: null,
        sprite: null,
      }));
    } else {
      this.titleItems = items;
    }
    this.focusedId = this.titleItems.find(it => it.enabled)?.id || null;
  }

  // ---- Render entry point (called at most once per 16.6ms animation frame) ----
  render(state, nowMs) {
    const ctx = this.ctx;
    ctx.drawImage(this.sceneCanvas, 0, 0, this.width, this.height);

    this.buttons = [];
    this.sliders = [];

    if (this.screen === "TITLE") {
      this.renderTitle(ctx, nowMs);
    } else if (this.screen === "STORY") {
      this.renderStory(ctx, state, nowMs);
    } else if (this.screen === "MENU") {
      this.renderSystemMenu(ctx, state, nowMs);
    } else if (this.screen === "SAVE" || this.screen === "LOAD") {
      this.renderSlots(ctx, state, this.screen === "SAVE", nowMs);
    } else if (this.screen === "BACKLOG") {
      this.renderBacklog(ctx, state, nowMs);
    } else if (this.screen === "SETTINGS") {
      this.renderSettings(ctx, state, nowMs);
    } else if (this.screen === "GALLERY" || this.screen === "CG_VIEW") {
      this.renderGallery(ctx, state, nowMs);
    } else if (this.screen === "MODAL") {
      this.renderScriptModal(ctx, state, nowMs);
    }

    if (this.confirmModal) {
      this.renderConfirmModal(ctx, nowMs);
    }

    if (this.toast && nowMs < this.toast.untilMs) {
      this.renderToast(ctx, this.toast.text);
    } else if (this.toast) {
      this.toast = null;
    }
  }

  renderTitle(ctx, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    for (const item of this.titleItems) {
      const btn = {
        ...item,
        onClick: () => this.cb.onTitleAction(item),
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn);
      drawGameButton(ctx, btn, hovered, hovered && this.pointerDown, btn.enabled, elapsed, this.fontFamily);
    }
  }

  renderStory(ctx, state, nowMs) {
    if (this.uiHidden) return;
    const elapsed = Math.floor(nowMs / this.frameMs);
    const frame = state.frame;
    if (!frame) return;

    // 1. Place selection overlay (Wait::Place = 8)
    if (frame.wait === 8 && frame.placeMode > 0 && frame.places?.length) {
      this.renderPlacePanel(ctx, frame, nowMs);
      this.renderStoryControls(ctx, frame, state, elapsed);
      return;
    }

    // 2. Dialogue portraits below window (depth === 1)
    this.drawPortraits(ctx, frame.visuals, 1, elapsed);

    // 3. Message window + speaker + dialogue body
    const showsDialogue =
      frame.wait === 3 || frame.drawMessage === 1 || frame.drawMessage === 2;
    if (showsDialogue) {
      this.renderDialogueBox(ctx, frame, state, nowMs);
    }

    // 4. Dialogue portraits above window (depth === 2)
    this.drawPortraits(ctx, frame.visuals, 2, elapsed);

    // 5. Choice selection panel (Wait::Choice = 4)
    if (frame.wait === 4 && frame.choices?.length) {
      this.renderChoices(ctx, frame, state, elapsed);
    }

    // 6. Story Controls (game-defined toolbar / optionButton / quickSave / quickLoad / etc.)
    this.renderStoryControls(ctx, frame, state, elapsed);

    // 7. Auto / Skip subtle status badge (top-left if active during interactive play)
    if (state.skipActive || (state.autoMode && frame.optionsAllowed)) {
      const tag = state.skipActive ? "SKIP" : "AUTO";
      ctx.save();
      drawRoundRect(ctx, 12, 12, 66, 24, 5);
      ctx.fillStyle = "rgba(18, 24, 38, 0.78)";
      ctx.fill();
      ctx.strokeStyle = state.skipActive ? "#ff9944" : "#66b2ff";
      ctx.lineWidth = 1;
      ctx.stroke();
      ctx.fillStyle = "#fff";
      ctx.font = `600 13px ${this.fontFamily}`;
      ctx.textAlign = "center";
      ctx.textBaseline = "middle";
      ctx.fillText(tag, 45, 24);
      ctx.restore();
    }
  }

  drawPortraits(ctx, visuals, depth, elapsed) {
    if (!visuals || visuals.portraitDepth !== depth || !visuals.portraits?.length) return;
    for (const p of visuals.portraits) {
      const spr = this.assets.image(p.image);
      if (!spr) continue;
      const anim = new SpriteAnimation(0, 0, p.w || spr.width, p.h || spr.height, p.type || 1, p.frames || 1, p.speed || 1, true);
      anim.draw(ctx, spr, p.x, p.y, anim.w, anim.h, elapsed, 1);
    }
  }

  renderDialogueBox(ctx, frame, state, nowMs) {
    const style = this.assets.dialogueStyle;
    const isLong = frame.layoutCommand === 0x22220002;
    const winIdx = style.idxOf(frame.windowType || 0, state.messageWindowIndex || 0, frame.fontType || 0);
    const winImg = style.windows[winIdx] || style.windows[0];
    const nameImg = style.nameWindows[winIdx] || style.nameWindows[0];
    const layout = (isLong ? style.longLayouts : style.layouts)[
      clamp(frame.fontType || 0, 0, style.layouts.length - 1)
    ];
    const opacity = clamp(state.windowOpacity ?? this.assets.shared.windowOpacityPercent ?? 100, 0, 100);

    // Cut-in dialogue mode
    if (frame.visuals?.cutin) {
      const rows = frame.bodyText.split(/\r\n|\n|\r/);
      const revealedText = frame.bodyText.slice(0, offsetForGlyphs(frame.bodyText, state.visibleGlyphs));
      const revRows = revealedText.split(/\r\n|\n|\r/);
      for (let i = 0; i < revRows.length; i += 1) {
        const geom = frame.visuals.rows?.[i];
        const rx = geom?.positioned ? geom.x : layout.x + i * layout.nextX;
        const ry = geom?.positioned ? geom.y : layout.y + i * layout.nextY;
        const fontSize = clamp(layout.font + (geom?.positioned ? geom.fontDelta : 0), 10, 72);
        if (geom && geom.windowType > 0) {
          ctx.save();
          ctx.fillStyle = `rgba(0,0,0,${(opacity / 100) * 0.7})`;
          ctx.fillRect(geom.windowX, geom.windowY, Math.max(120, geom.windowType), fontSize + geom.padY * 2 + 8);
          ctx.restore();
        }
        ctx.font = `${this.bodyFontWeight} ${fontSize}px ${this.fontFamily}`;
        ctx.textAlign = "left";
        ctx.textBaseline = "top";
        drawTextShadowed(ctx, revRows[i], rx, ry, style.bodyColor);
      }
      return;
    }

    // Standard message window
    if (frame.windowVisible && !isLong) {
      if (winImg?.canvas) {
        const bands = windowBands(style.windowWidth, style.windowHeight, style.windowLayers, opacity);
        for (const band of bands) {
          const bw = Math.min(band.w, winImg.width);
          const bh = Math.min(band.h, winImg.height - band.srcY);
          if (bw <= 0 || bh <= 0) continue;
          ctx.save();
          ctx.globalAlpha = band.alpha;
          ctx.drawImage(winImg.canvas, 0, band.srcY, bw, bh, style.windowX, style.windowY, bw, bh);
          ctx.restore();
        }
      } else {
        ctx.save();
        ctx.fillStyle = `rgba(10, 14, 24, ${(opacity / 100) * 0.82})`;
        drawRoundRect(ctx, style.windowX, style.windowY, style.windowWidth, style.windowHeight, 8);
        ctx.fill();
        ctx.strokeStyle = "rgba(180, 200, 235, 0.35)";
        ctx.lineWidth = 1;
        ctx.stroke();
        ctx.restore();
      }
    }

    // Name window + speaker
    const hasSpeaker = Boolean(frame.speakerText) && !isLong;
    if (hasSpeaker && frame.windowVisible && style.nameWindowEnabled) {
      if (nameImg?.canvas) {
        const bands = windowBands(style.nameWidth, style.nameHeight, style.nameWindowLayers, opacity);
        for (const band of bands) {
          const bw = Math.min(band.w, nameImg.width);
          const bh = Math.min(band.h, nameImg.height - band.srcY);
          if (bw <= 0 || bh <= 0) continue;
          ctx.save();
          ctx.globalAlpha = band.alpha;
          ctx.drawImage(nameImg.canvas, 0, band.srcY, bw, bh, style.nameX, style.nameY, bw, bh);
          ctx.restore();
        }
      }
    }

    const useReadColor = Boolean(frame.alreadyRead && state.changeReadColor);
    if (hasSpeaker) {
      const nl = style.nameLayouts[clamp(frame.fontType || 0, 0, style.nameLayouts.length - 1)];
      const speakerColor = useReadColor
        ? style.readNameColor
        : style.speakerColor(frame.rawSpeakerText || frame.speakerText);
      const spMarkup = parseDialogueMarkup(frame.speakerText, style.singleByte, false);
      ctx.save();
      ctx.font = `700 ${nl.font}px ${this.fontFamily}`;
      ctx.textAlign = "left";
      ctx.textBaseline = "top";
      let nx = nl.x;
      if (nl.alignment > 0) {
        const len = [...spMarkup.text].length;
        const shift = Math.floor((Math.max(0, nl.columns - len) * (nl.cellWidth + nl.space)) / (nl.alignment === 1 ? 2 : 1));
        nx += shift;
      }
      drawTextShadowed(ctx, spMarkup.text, nx, nl.y, speakerColor);
      ctx.restore();
    }

    // Dialogue body text with typewriter reveal, color runs, and ruby annotations
    if (frame.bodyMarkup) {
      const markup = frame.bodyMarkup;
      const revealEnd = offsetForGlyphs(markup.text, state.visibleGlyphs);
      const shown = markup.text.slice(0, revealEnd);
      const bodyColor = useReadColor ? style.readBodyColor : style.bodyColor;
      const maxRight = Math.max(layout.x + 120, this.width - 36);
      const lineStepY = Math.max(layout.font + 4, layout.nextY || layout.font + 6);

      ctx.save();
      ctx.font = `${this.bodyFontWeight} ${layout.font}px ${this.fontFamily}`;
      ctx.textAlign = "left";
      ctx.textBaseline = "top";

      const rawLines = shown.split(/\r\n|\n|\r/);
      let charOffset = 0;
      let visualRow = 0;
      for (let li = 0; li < rawLines.length; li += 1) {
        const lineStr = rawLines[li];
        const lineX = clamp(layout.x + visualRow * layout.nextX, 0, this.width - 32);
        const maxW = Math.max(80, maxRight - lineX);
        const subLines = ctx.measureText(lineStr).width > maxW ? wrapLines(ctx, lineStr, maxW) : [lineStr];
        let subOffset = charOffset;
        for (const sub of subLines) {
          const ly = layout.y + visualRow * lineStepY;
          if (ly < this.height - 4) {
            // Apply color runs if present, else fast single fillText
            if (markup.colors.length === 0) {
              drawTextShadowed(ctx, sub, lineX, ly, bodyColor);
            } else {
              let cx = lineX;
              for (let ci = 0; ci < sub.length;) {
                const cp = sub.codePointAt(ci);
                const ch = String.fromCodePoint(cp);
                const absPos = subOffset + ci;
                let col = bodyColor;
                for (const run of markup.colors) {
                  if (absPos >= run.start && absPos < run.end) {
                    col = run.color;
                    break;
                  }
                }
                drawTextShadowed(ctx, ch, cx, ly, col);
                cx += ctx.measureText(ch).width;
                ci += ch.length;
              }
            }
          }
          subOffset += sub.length;
          visualRow += 1;
        }
        charOffset += lineStr.length + 1;
      }

      // Draw ruby annotations if enabled
      if (style.rubyEnabled && markup.annotations.length > 0 && revealEnd > 0) {
        const rubyFont = clamp(Math.round((layout.font * style.rubyPercent) / 100), 8, 24);
        ctx.font = `500 ${rubyFont}px ${this.fontFamily}`;
        ctx.textAlign = "center";
        for (const ann of markup.annotations) {
          if (ann.start >= revealEnd) continue;
          const prefix = markup.text.slice(0, ann.start);
          const rowIdx = (prefix.match(/\n/g) || []).length;
          const rowStart = prefix.lastIndexOf("\n") + 1;
          ctx.font = `${this.bodyFontWeight} ${layout.font}px ${this.fontFamily}`;
          const beforeW = ctx.measureText(markup.text.slice(rowStart, ann.start)).width;
          const baseW = ctx.measureText(markup.text.slice(ann.start, Math.min(ann.end, revealEnd))).width;
          ctx.font = `500 ${rubyFont}px ${this.fontFamily}`;
          const rx = layout.x + rowIdx * layout.nextX + beforeW + baseW / 2;
          const ry = layout.y + rowIdx * lineStepY - rubyFont + style.rubyOffsetY;
          drawTextShadowed(ctx, ann.label, rx, ry, style.rubyColor);
        }
      }
      ctx.restore();
    }

    // Animated waiting cursor when dialogue line is complete
    if (frame.wait === 3 && state.textComplete && this.cursorEnabled) {
      const modeIdx = (state.autoMode ? 1 : 0) + (isLong ? 2 : 0);
      const spr = this.cursorImages[modeIdx] || this.cursorImages[0];
      const clip = this.cursorClips[modeIdx] || this.cursorClips[0];
      const pos = this.cursorPos[modeIdx] || {x: this.width - 48, y: this.height - 40};
      if (spr && clip) {
        const tick = Math.floor(nowMs / this.frameMs);
        clip.draw(ctx, spr, pos.x, pos.y, clip.w, clip.h, tick, 1);
      }
    }
  }

  renderChoices(ctx, frame, state, elapsed) {
    const cfg = this.assets.selection;
    const special = (frame.choiceInfo?.[2] || 0) > 0 && frame.choices.length <= cfg.number("useSpecialNumber", 0);
    const cursorW = clamp(cfg.number(special ? "specialCursorSizeX" : "cursorSizeX", 469), 64, this.width);
    const cursorH = clamp(cfg.number(special ? "specialCursorSizeY" : "cursorSizeY", 36), 24, 256);
    const dx = cfg.number(special ? "specialCursorDeltaX" : "cursorDeltaX", -8);
    const dy = cfg.number(special ? "specialCursorDeltaY" : "cursorDeltaY", -2);
    const font = clamp(cfg.number(special ? "specialFontSize" : "fontSize", 24), 12, 64);
    const center = cfg.number(special ? "centeringFlag" : "newCenteringFlag", 0) !== 0;
    const cursorArtName = special ? cfg.value("filenameSpecialCursor", cfg.value("cursorFileName", "ta_select01")) : cfg.value("cursorFileName", "ta_select01");
    const cursorSprite = this.assets.image(cursorArtName);
    const patterns = cfg.number(special ? "specialAnimePatternNumber" : "animePatternNumber", special ? 1 : 8);
    const period = cfg.number(special ? "specialAnimeFrame" : "animeFrame", 1);
    const cursorAnim = new SpriteAnimation(0, 0, cursorW, cursorH, 1, patterns, period, false);

    if (!special) {
      const winFlag = cfg.number("windowPrintFlag", 1);
      const winFile = cfg.value("windowFileName", "ta_win_select");
      const winSpr = winFlag ? this.assets.image(winFile) : null;
      const wx = cfg.number("windowPrintX", 0);
      const wy = cfg.number("windowPrintY", Math.round(this.height * 0.25));
      const ww = clamp(cfg.number("windowSizeX", this.width), 1, this.width);
      const wh = clamp(cfg.number("windowSizeY", 220), 1, this.height);
      if (winSpr?.canvas) {
        ctx.drawImage(winSpr.canvas, 0, 0, Math.min(ww, winSpr.width), Math.min(wh, winSpr.height), wx, wy, ww, wh);
      } else if (winFlag) {
        ctx.save();
        ctx.fillStyle = "rgba(12, 16, 28, 0.86)";
        drawRoundRect(ctx, Math.max(40, wx), wy, Math.min(this.width - 80, ww), Math.max(wh, frame.choices.length * 46 + 48), 10);
        ctx.fill();
        ctx.strokeStyle = "rgba(160, 185, 230, 0.45)";
        ctx.stroke();
        ctx.restore();
      }
    }

    const count = clamp(frame.choices.length, 1, 8);
    const bx = cfg.number("messagePrintX", Math.round((this.width - cursorW) / 2));
    const by = cfg.number(`newMessagePrintY${count}`, cfg.number("messagePrintY", Math.round(this.height * 0.3)));
    const nextX = cfg.number("messageNextX", 0);
    const nextY = cfg.number(`newMessageNextY${count}`, cfg.number("messageNextY", Math.max(font + 12, 36)));

    // Optional prompt messages above choices
    const msgs = frame.choiceMessages || [];
    ctx.save();
    ctx.font = `${this.bodyFontWeight} ${font}px ${this.fontFamily}`;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    for (let i = 0; i < msgs.length; i += 1) {
      drawTextShadowed(ctx, msgs[i], bx + i * nextX, by + i * nextY, "#e6eeff");
    }
    ctx.restore();

    const visitedMask = frame.choiceInfo?.[3] || 0;
    for (let i = 0; i < frame.choices.length; i += 1) {
      const rowIdx = i + msgs.length;
      let mx = bx + rowIdx * nextX;
      let my = by + rowIdx * nextY;
      if (special) {
        const wx = cfg.number(`specialWindow${frame.choices.length}printX${i + 1}`, mx);
        const wy = cfg.number(`specialWindow${frame.choices.length}printY${i + 1}`, my);
        const spWin = this.assets.image(cfg.value("filenameSpecialWindow", ""));
        if (spWin?.canvas) ctx.drawImage(spWin.canvas, wx, wy);
        mx = wx + cfg.number("specialMessagePrintX", 0);
        my = wy + cfg.number("specialMessagePrintY", 0);
      }
      const rx = clamp(mx + dx, 8, Math.max(8, this.width - cursorW - 8));
      const ry = clamp(my + dy, 8, Math.max(8, this.height - cursorH - 8));
      const btn = {
        id: `choice_${i}`,
        x: rx,
        y: ry,
        w: cursorW,
        h: cursorH,
        enabled: true,
        label: frame.choices[i],
        onClick: () => this.cb.onChoose(i + 1),
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn) || this.choiceFocus === i;
      if (hovered) {
        if (cursorSprite?.canvas) {
          cursorAnim.draw(ctx, cursorSprite, rx, ry, cursorW, cursorH, elapsed, 1);
        } else {
          ctx.save();
          drawRoundRect(ctx, rx, ry, cursorW, cursorH, 6);
          ctx.fillStyle = "rgba(74, 128, 240, 0.72)";
          ctx.fill();
          ctx.strokeStyle = "#c0d9ff";
          ctx.lineWidth = 1.5;
          ctx.stroke();
          ctx.restore();
        }
      } else if (!cursorSprite) {
        ctx.save();
        drawRoundRect(ctx, rx, ry, cursorW, cursorH, 6);
        ctx.fillStyle = "rgba(24, 30, 48, 0.82)";
        ctx.fill();
        ctx.strokeStyle = "rgba(150, 175, 220, 0.45)";
        ctx.lineWidth = 1;
        ctx.stroke();
        ctx.restore();
      }
      const visited = Boolean(state.changeSelectColor && i < 32 && (visitedMask & (1 << i)) !== 0);
      const parsed = parseDialogueMarkup(frame.choices[i], this.assets.dialogueStyle.singleByte, false);
      ctx.save();
      ctx.font = `${this.bodyFontWeight} ${font}px ${this.fontFamily}`;
      ctx.textBaseline = "middle";
      ctx.textAlign = center ? "center" : "left";
      const tx = center ? rx + cursorW / 2 : rx + Math.max(10, -dx);
      drawTextShadowed(ctx, parsed.text, tx, ry + cursorH / 2, visited ? "#ff9898" : "#ffffff");
      ctx.restore();
    }

    // Timed choice progress bar
    const limitMs = frame.choiceInfo?.[0] || 0;
    const remMs = frame.choiceInfo?.[4] || 0;
    if (limitMs > 0) {
      const frac = clamp(remMs / limitMs, 0, 1);
      const barW = Math.min(400, this.width - 80);
      const barX = Math.round((this.width - barW) / 2);
      const barY = Math.max(18, by - 30);
      ctx.save();
      ctx.fillStyle = "rgba(0,0,0,0.65)";
      ctx.fillRect(barX, barY, barW, 12);
      ctx.fillStyle = frac > 0.3 ? "#4ade80" : "#f87171";
      ctx.fillRect(barX + 1, barY + 1, Math.round((barW - 2) * frac), 10);
      ctx.restore();
    }
  }

  renderStoryControls(ctx, frame, state, elapsed) {
    const model = this.assets.storyControlsModel;
    const isChoice = frame.wait === 4;
    const visible =
      frame.filmSkip ||
      (frame.optionsAllowed &&
        (frame.wait === 3 ||
          frame.wait === 4 ||
          ((frame.wait === 1 || frame.wait === 2) && model.original && model.drawDuringTransitions)));
    if (!visible) return;

    const defs = model.buttons.length > 0
      ? model.buttons
      : [
          {action: "QUICK_SAVE", label: "快存", w: 54, h: 24},
          {action: "QUICK_LOAD", label: "快读", w: 54, h: 24},
          {action: "SAVE", label: "存档", w: 54, h: 24},
          {action: "LOAD", label: "读档", w: 54, h: 24},
          {action: "BACKLOG", label: "历史", w: 54, h: 24},
          {action: "AUTO", label: "自动", w: 54, h: 24},
          {action: "SKIP", label: "快进", w: 54, h: 24},
          {action: "MENU", label: "菜单", w: 54, h: 24},
        ].map((item, idx, arr) => ({
          ...item,
          x: this.width - (arr.length - idx) * 60 - 8,
          y: this.height - 30,
          sprite: null,
          spec: null,
        }));

    for (const def of defs) {
      if (def.action === "FILM_SKIP" && (!frame.filmSkip || isChoice)) continue;
      if (isChoice && def.action !== "MENU" && def.action !== "QUICK_SAVE" && def.action !== "QUICK_LOAD") continue;
      const enabled = def.action === "QUICK_LOAD" ? Boolean(state.hasQuickSave) : true;
      const btn = {
        id: `story_${def.action}`,
        ...def,
        enabled,
        onClick: () => {
          if (def.spec) this.cb.onPlaySe(def.spec.sound, def.spec.voice);
          this.cb.onStoryAction(def.action);
        },
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn);
      drawGameButton(ctx, btn, hovered, hovered && this.pointerDown, enabled, elapsed, this.fontFamily);
    }
  }

  renderSystemMenu(ctx, state, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    const cfg = this.assets.system;
    // Dim captured scene backdrop
    ctx.save();
    ctx.fillStyle = "rgba(8, 10, 18, 0.58)";
    ctx.fillRect(0, 0, this.width, this.height);
    ctx.restore();

    const bgName = cfg.value("backScreenFileName", "");
    if (cfg.number("backScreenType", 2) === 1 && bgName) {
      const bg = this.assets.image(bgName);
      if (bg?.canvas) ctx.drawImage(bg.canvas, 0, 0, this.width, this.height);
    }
    const baseName = cfg.value("filenameMenuBase", "");
    const baseImg = baseName ? this.assets.image(baseName) : null;
    if (baseImg?.canvas) {
      ctx.drawImage(baseImg.canvas, cfg.number("basePrintX", 0), cfg.number("basePrintY", 0));
    }

    const keys = [
      "saveButton",
      "loadButton",
      "configButton",
      "windowButton",
      "messageSkipButton",
      "backlogButton",
      "autoModeButton",
      "cancelButton",
      "exitButton",
    ];
    const labels = ["保存进度", "读取存档", "环境设定", "隐藏界面", "快进", "历史记录", "自动播放", "继续游戏", "返回标题"];
    const actions = ["SAVE", "LOAD", "CONFIG", "HIDE", "SKIP", "BACKLOG", "AUTO", "RESUME", "TITLE"];

    const hasSkinnedButtons =
      cfg.has("Menu1Button1FileName") || cfg.has("Menu1Button1PrintX") || cfg.has("optionPrintX");
    const slotNums = keys.map((k, i) => cfg.number(k, i + 1));
    const maxSlot = Math.max(9, ...slotNums.filter(n => n > 0));
    const slotLayouts = new Map();
    if (hasSkinnedButtons) {
      const nextX = cfg.number("menuNextX", cfg.number("optionPrintNextX", 0));
      const baseW = clamp(cfg.number("Menu1Button1SizeX", cfg.number("optionSizeX", 220)), 24, this.width);
      const baseH = clamp(cfg.number("Menu1Button1SizeY", cfg.number("optionSizeY", 44)), 20, this.height);
      const nextY = cfg.number("menuNextY", cfg.number("optionPrintNextY", baseH));
      const startX = cfg.number("Menu1Button1PrintX", cfg.number("optionPrintX", Math.round((this.width - baseW) / 2)));
      const startY = cfg.number("Menu1Button1PrintY", cfg.number("optionPrintY", 67));
      let curX = startX;
      let curY = startY;
      let prevSetup = null;
      for (let slot = 1; slot <= maxSlot; slot += 1) {
        const tag = `Menu1Button${slot}`;
        curX = cfg.number(`${tag}PrintX`, slot === 1 ? startX : curX + nextX);
        curY = cfg.number(`${tag}PrintY`, slot === 1 ? startY : curY + nextY);
        const setup = new ButtonSetup(cfg, tag, prevSetup, false);
        prevSetup = setup;
        const w = clamp(cfg.number(`${tag}SizeX`, setup.width || baseW), 24, this.width);
        const h = clamp(cfg.number(`${tag}SizeY`, setup.height || baseH), 20, this.height);
        const spec = makeSetupSpec({...setup, width: w, height: h});
        slotLayouts.set(slot, {x: curX, y: curY, w, h, spec});
      }
    }

    for (let i = 0; i < keys.length; i += 1) {
      const n = slotNums[i];
      if (n <= 0) continue;
      const layout = slotLayouts.get(n);
      const w = layout ? layout.w : 220;
      const h = layout ? layout.h : 44;
      const x = layout ? layout.x : Math.round((this.width - w) / 2);
      const y = layout ? layout.y : 70 + i * 52;
      const spec = layout ? layout.spec : null;
      const sprite = spec ? this.assets.image(spec.image) : null;
      const act = actions[i];
      const enabled = !state.replaying || (act !== "SAVE" && act !== "LOAD");
      const btn = {
        id: `menu_${act}`,
        x,
        y,
        w,
        h,
        label: labels[i],
        enabled,
        spec,
        sprite,
        onClick: () => {
          if (spec) this.cb.onPlaySe(spec.sound, spec.voice);
          this.cb.onMenuAction(act);
        },
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn);
      drawGameButton(ctx, btn, hovered, hovered && this.pointerDown, enabled, elapsed, this.fontFamily);
    }
  }

  renderSlots(ctx, state, saving, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    const cfg = saving ? this.assets.save : this.assets.load;
    const data = this.assets.dataFile;
    const bgName = cfg.value("filenameBG", saving ? "ta_savebg01" : "ta_loadbg01");
    const bg = this.assets.image(bgName);
    if (bg?.canvas) {
      ctx.drawImage(bg.canvas, 0, 0, this.width, this.height);
    } else {
      ctx.fillStyle = "#121622";
      ctx.fillRect(0, 0, this.width, this.height);
    }

    const layout = state.slotLayout;
    const cardW = clamp(data.number("areaSizeX", 156), 60, 400);
    const cardH = clamp(data.number("areaSizeY", 104), 48, 300);
    const baseX = cfg.number("printX", Math.round((this.width - layout.columns * (cardW + 14)) / 2));
    const baseY = cfg.number("printY", 90);
    const dx = cfg.number("nextX", cardW + 14);
    const dy = cfg.number("nextY", cardH + 14);
    const picX = data.number("picPrintX", 4);
    const picY = data.number("picPrintY", 4);
    const picW = clamp(data.number("picSizeX", Math.max(40, cardW - 8)), 16, cardW);
    const picH = clamp(data.number("picSizeY", Math.max(30, cardH - 28)), 16, cardH);

    // Header label when unskinned
    if (!bg) {
      ctx.save();
      ctx.fillStyle = "#eef2ff";
      ctx.font = `700 22px ${this.fontFamily}`;
      ctx.textAlign = "left";
      ctx.textBaseline = "top";
      ctx.fillText(`${saving ? "保存进度" : "读取存档"}  (${this.slotsPage + 1}/${layout.pages})`, 28, 22);
      ctx.restore();
    }

    for (let i = 0; i < layout.perPage; i += 1) {
      const slotIndex = this.slotsPage * layout.perPage + i;
      const sx = baseX + (i % layout.columns) * dx;
      const sy = baseY + Math.floor(i / layout.columns) * dy;
      const entry = state.slotEntries.get(slotIndex) || null;
      const isQuick = slotIndex === layout.quickPosition;
      const enabled = saving ? true : Boolean(entry && entry.exists && !entry.corrupt);

      const btn = {
        id: `slot_${slotIndex}`,
        x: sx,
        y: sy,
        w: cardW,
        h: cardH,
        enabled,
        label: `No.${slotIndex + 1}`,
        onClick: () => {
          if (saving && entry?.exists && cfg.number("warningPrintFlag", 1) !== 0) {
            this.openConfirm({
              title: "覆盖存档",
              message: `确认覆盖 存档 ${slotIndex + 1} 吗？`,
              spriteName: cfg.value("filenameDialog", "ta_dialog_save"),
              cfg,
              onConfirm: () => {
                this.confirmModal = null;
                this.cb.onSlotSelect(saving, slotIndex);
              },
            });
          } else {
            this.cb.onSlotSelect(saving, slotIndex);
          }
        },
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn);

      // Draw card base
      ctx.save();
      drawRoundRect(ctx, sx, sy, cardW, cardH, 6);
      ctx.fillStyle = hovered && enabled ? "rgba(56, 86, 148, 0.85)" : "rgba(20, 26, 40, 0.82)";
      ctx.fill();
      ctx.lineWidth = hovered && enabled ? 2 : 1;
      ctx.strokeStyle = hovered && enabled ? "#9ec5ff" : entry?.exists ? "#6379a6" : "rgba(120,135,165,0.35)";
      ctx.stroke();

      if (entry?.thumbCanvas) {
        ctx.drawImage(entry.thumbCanvas, sx + picX, sy + picY, Math.min(picW, cardW - 6), Math.min(picH, cardH - 22));
      }

      // Slot number + timestamp + summary overlay
      ctx.fillStyle = "rgba(0, 0, 0, 0.62)";
      ctx.fillRect(sx + 1, sy + cardH - 24, cardW - 2, 23);
      ctx.fillStyle = entry?.exists ? "#ffffff" : "#8e9ab2";
      ctx.font = `600 12px ${this.fontFamily}`;
      ctx.textAlign = "left";
      ctx.textBaseline = "middle";
      const badge = isQuick ? `Q${slotIndex + 1}` : `#${String(slotIndex + 1).padStart(2, "0")}`;
      const info = entry?.exists ? entry.timeText || entry.summary || "已保存" : "空槽位";
      ctx.fillText(`${badge} ${info}`, sx + 6, sy + cardH - 12, cardW - 12);
      ctx.restore();
    }

    // Page controls (Prev / Next)
    if (layout.pages > 1) {
      const prevBtn = {
        id: "slots_prev",
        x: 24,
        y: this.height - 56,
        w: 96,
        h: 38,
        label: "上一页",
        enabled: this.slotsPage > 0,
        onClick: () => {
          this.slotsPage = Math.max(0, this.slotsPage - 1);
        },
      };
      const nextBtn = {
        id: "slots_next",
        x: 132,
        y: this.height - 56,
        w: 96,
        h: 38,
        label: "下一页",
        enabled: this.slotsPage + 1 < layout.pages,
        onClick: () => {
          this.slotsPage = Math.min(layout.pages - 1, this.slotsPage + 1);
        },
      };
      this.buttons.push(prevBtn, nextBtn);
      drawFallbackButton(ctx, prevBtn, this.isHovered(prevBtn), this.isHovered(prevBtn) && this.pointerDown, prevBtn.enabled, this.fontFamily);
      drawFallbackButton(ctx, nextBtn, this.isHovered(nextBtn), this.isHovered(nextBtn) && this.pointerDown, nextBtn.enabled, this.fontFamily);
    }

    // Quick Save / Quick Load shortcut button right on Slots screen for easy access
    if (saving || state.hasQuickSave) {
      const qBtn = {
        id: "slots_quick",
        x: Math.round(this.width / 2 - 75),
        y: this.height - 56,
        w: 150,
        h: 38,
        label: saving ? "快速存档" : "读取快速存档",
        enabled: saving || Boolean(state.hasQuickSave),
        onClick: () => this.cb.onStoryAction(saving ? "QUICK_SAVE" : "QUICK_LOAD"),
      };
      this.buttons.push(qBtn);
      drawFallbackButton(ctx, qBtn, this.isHovered(qBtn), this.isHovered(qBtn) && this.pointerDown, qBtn.enabled, this.fontFamily);
    }

    this.addBackButton(ctx, cfg, elapsed, () => this.cb.onCloseOverlay());
  }

  renderBacklog(ctx, state, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    const cfg = this.assets.backlog;
    const bgName = cfg.value("backlogBGFileName", "bg_backlog");
    const bg = this.assets.image(bgName);
    if (bg?.canvas) {
      ctx.drawImage(bg.canvas, 0, 0, this.width, this.height);
    } else {
      ctx.fillStyle = "rgba(10, 14, 24, 0.9)";
      ctx.fillRect(0, 0, this.width, this.height);
    }

    const font = clamp(cfg.number("fontSize", 20), 14, 32);
    const step = Math.max(font + 10, 32);
    const padX = clamp(cfg.number("printX", 76), 44, 160);
    const topY = 58;
    const bottomY = this.height - 64;
    const visible = Math.max(1, Math.floor((bottomY - topY) / step));

    ctx.save();
    ctx.fillStyle = "#dce7ff";
    ctx.font = `700 20px ${this.fontFamily}`;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("历史记录", 28, 18);

    // Flatten backlog entries into display rows
    ctx.font = `${this.bodyFontWeight} ${font}px ${this.fontFamily}`;
    const maxW = Math.max(160, this.width - padX - 48);
    const rows = [];
    for (const entry of state.backlog || []) {
      if (entry.speaker) {
        rows.push({
          text: `【${entry.speaker}】`,
          color: this.assets.dialogueStyle.speakerColor(entry.rawSpeaker || entry.speaker),
          voices: entry.voices,
          jumpId: entry.jumpId,
        });
      }
      const parsed = parseDialogueMarkup(entry.body, this.assets.dialogueStyle.singleByte, false, true);
      const wrapped = wrapLines(ctx, parsed.text, maxW);
      for (let i = 0; i < wrapped.length; i += 1) {
        rows.push({
          text: wrapped[i],
          color: entry.color >= 0 ? `#${entry.color.toString(16).padStart(6, "0")}` : "#f4f6fc",
          voices: !entry.speaker && i === 0 ? entry.voices : [],
          jumpId: !entry.speaker && i === 0 ? entry.jumpId : 0,
        });
      }
      rows.push({text: "", color: "#fff", voices: [], jumpId: 0});
    }
    const maxScroll = Math.max(0, rows.length - visible);
    this.backlogScroll = clamp(this.backlogScroll, 0, maxScroll);
    this.backlogMaxScroll = maxScroll;

    for (let i = 0; i < visible && this.backlogScroll + i < rows.length; i += 1) {
      const row = rows[this.backlogScroll + i];
      const ry = topY + i * step;
      if (row.voices?.length) {
        const vb = {
          id: `bl_v_${i}`,
          x: 16,
          y: ry,
          w: 28,
          h: 26,
          label: "♪",
          enabled: true,
          onClick: () => this.cb.onReplayVoice(row.voices[0]),
        };
        this.buttons.push(vb);
        drawFallbackButton(ctx, vb, this.isHovered(vb), this.isHovered(vb) && this.pointerDown, true, this.fontFamily);
      }
      if (row.jumpId > 0) {
        const jb = {
          id: `bl_j_${i}`,
          x: 46,
          y: ry,
          w: 26,
          h: 26,
          label: "⇒",
          enabled: true,
          onClick: () => this.cb.onBacklogJump(row.jumpId),
        };
        this.buttons.push(jb);
        drawFallbackButton(ctx, jb, this.isHovered(jb), this.isHovered(jb) && this.pointerDown, true, this.fontFamily);
      }
      if (row.text) {
        ctx.font = `${this.bodyFontWeight} ${font}px ${this.fontFamily}`;
        ctx.textAlign = "left";
        ctx.textBaseline = "top";
        drawTextShadowed(ctx, row.text, padX, ry + 2, row.color);
      }
    }
    ctx.restore();

    const upBtn = {
      id: "bl_up",
      x: 24,
      y: this.height - 54,
      w: 88,
      h: 36,
      label: "▲ 上翻",
      enabled: this.backlogScroll > 0,
      onClick: () => {
        this.backlogScroll = Math.max(0, this.backlogScroll - Math.max(1, Math.floor(visible / 2)));
      },
    };
    const dnBtn = {
      id: "bl_dn",
      x: 122,
      y: this.height - 54,
      w: 88,
      h: 36,
      label: "▼ 下翻",
      enabled: this.backlogScroll < maxScroll,
      onClick: () => {
        this.backlogScroll = Math.min(maxScroll, this.backlogScroll + Math.max(1, Math.floor(visible / 2)));
      },
    };
    this.buttons.push(upBtn, dnBtn);
    drawFallbackButton(ctx, upBtn, this.isHovered(upBtn), this.isHovered(upBtn) && this.pointerDown, upBtn.enabled, this.fontFamily);
    drawFallbackButton(ctx, dnBtn, this.isHovered(dnBtn), this.isHovered(dnBtn) && this.pointerDown, dnBtn.enabled, this.fontFamily);

    this.addBackButton(ctx, cfg.has("BackFileName") ? cfg : this.assets.load, elapsed, () => this.cb.onCloseOverlay());
  }

  renderSettings(ctx, state, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    const cfg = this.assets.config;
    const bgName = cfg.value("filenameBG1", cfg.value("filenameBG", "ta_cnf_bg01"));
    const bg = this.assets.image(bgName);
    if (bg?.canvas) {
      ctx.save();
      ctx.globalAlpha = 0.35;
      ctx.drawImage(bg.canvas, 0, 0, this.width, this.height);
      ctx.restore();
      ctx.fillStyle = "rgba(10, 14, 24, 0.72)";
      ctx.fillRect(0, 0, this.width, this.height);
    } else {
      ctx.fillStyle = "rgba(12, 16, 28, 0.92)";
      ctx.fillRect(0, 0, this.width, this.height);
    }

    ctx.save();
    ctx.fillStyle = "#eef2ff";
    ctx.font = `700 22px ${this.fontFamily}`;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("环境设定", 32, 22);

    const sliderDefs = [
      {id: 108, label: "主音量", min: 0, max: 100, val: state.params.get(108) ?? 90},
      {id: 100, label: "BGM 音量", min: 0, max: 100, val: state.params.get(100) ?? 90},
      {id: 101, label: "音效音量", min: 0, max: 100, val: state.params.get(101) ?? 90},
      {id: 102, label: "语音音量", min: 0, max: 100, val: state.params.get(102) ?? 90},
      {id: 105, label: "文字速度", min: 0, max: 4, val: state.params.get(105) ?? 2},
      {id: 107, label: "自动速度", min: 0, max: 4, val: state.params.get(107) ?? 2},
      {id: 106, label: "窗口透明度", min: 0, max: 100, val: state.params.get(106) ?? 0},
    ];

    const sx = 200;
    const sw = Math.min(440, this.width - 280);
    for (let i = 0; i < sliderDefs.length; i += 1) {
      const def = sliderDefs[i];
      const ry = 76 + i * 48;
      ctx.fillStyle = "#dbe4f8";
      ctx.font = `600 16px ${this.fontFamily}`;
      ctx.textAlign = "right";
      ctx.textBaseline = "middle";
      ctx.fillText(def.label, sx - 20, ry + 12);

      // Track
      drawRoundRect(ctx, sx, ry + 5, sw, 14, 7);
      ctx.fillStyle = "rgba(40, 50, 76, 0.95)";
      ctx.fill();
      const frac = clamp((def.val - def.min) / Math.max(1, def.max - def.min), 0, 1);
      drawRoundRect(ctx, sx, ry + 5, Math.max(8, Math.round(sw * frac)), 14, 7);
      ctx.fillStyle = "#528bff";
      ctx.fill();

      // Thumb
      const tx = sx + Math.round(sw * frac);
      ctx.beginPath();
      ctx.arc(tx, ry + 12, 9, 0, Math.PI * 2);
      ctx.fillStyle = "#ffffff";
      ctx.fill();

      ctx.fillStyle = "#c8d6f0";
      ctx.textAlign = "left";
      ctx.fillText(String(def.val), sx + sw + 16, ry + 12);

      this.sliders.push({
        id: def.id,
        x: sx - 8,
        y: ry - 4,
        w: sw + 16,
        h: 32,
        trackX: sx,
        trackW: sw,
        min: def.min,
        max: def.max,
        onChange: nextVal => this.cb.onSetParam(def.id, nextVal),
      });
    }

    // Boolean switches row
    const switches = [
      {id: 2, label: "快进全部文本", on: (state.params.get(2) ?? 0) !== 0},
      {id: 212, label: "已读文本变色", on: (state.params.get(212) ?? 0) !== 0},
      {id: 214, label: "翻页保留语音", on: (state.params.get(214) ?? 0) !== 0},
      {id: 210, label: "选项后继续自动", on: (state.params.get(210) ?? 0) !== 0},
    ];
    const toggleY = 76 + sliderDefs.length * 48 + 14;
    const tw = Math.floor((this.width - 80 - 30) / 4);
    for (let i = 0; i < switches.length; i += 1) {
      const swDef = switches[i];
      const btn = {
        id: `cfg_sw_${swDef.id}`,
        x: 40 + i * (tw + 10),
        y: toggleY,
        w: tw,
        h: 40,
        label: `${swDef.on ? "✓ " : ""}${swDef.label}`,
        enabled: true,
        onClick: () => this.cb.onSetParam(swDef.id, swDef.on ? 0 : 1),
      };
      this.buttons.push(btn);
      drawFallbackButton(ctx, btn, this.isHovered(btn), this.isHovered(btn) && this.pointerDown, true, this.fontFamily);
    }
    ctx.restore();

    this.addBackButton(ctx, cfg, elapsed, () => this.cb.onCloseOverlay());
  }

  renderGallery(ctx, state, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    if (this.bgmTracks.length === 0) this.bgmTracks = loadBgmCatalog(this.assets);
    if (this.cgEntries.length === 0) this.cgEntries = loadCgCatalog(this.assets);

    if (this.screen === "CG_VIEW" && this.galleryCg) {
      ctx.fillStyle = "#000000";
      ctx.fillRect(0, 0, this.width, this.height);
      const spr = this.assets.image(this.galleryCg.path);
      if (spr?.canvas) {
        const scale = Math.min(this.width / spr.width, this.height / spr.height);
        const dw = Math.round(spr.width * scale);
        const dh = Math.round(spr.height * scale);
        ctx.drawImage(spr.canvas, Math.round((this.width - dw) / 2), Math.round((this.height - dh) / 2), dw, dh);
      }
      const closeBtn = {
        id: "cg_close",
        x: this.width - 110,
        y: this.height - 52,
        w: 92,
        h: 36,
        label: "返回",
        enabled: true,
        onClick: () => {
          this.screen = "GALLERY";
          this.galleryCg = null;
        },
      };
      this.buttons.push(closeBtn);
      drawFallbackButton(ctx, closeBtn, this.isHovered(closeBtn), this.isHovered(closeBtn) && this.pointerDown, true, this.fontFamily);
      return;
    }

    ctx.fillStyle = "rgba(12, 16, 28, 0.94)";
    ctx.fillRect(0, 0, this.width, this.height);
    ctx.save();
    ctx.fillStyle = "#eef2ff";
    ctx.font = `700 22px ${this.fontFamily}`;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText("鉴赏模式", 28, 20);
    ctx.restore();

    // Tabs: CG / BGM
    const tabs = [
      {id: "gal_cg", key: "CG", label: `CG 鉴赏 (${this.cgEntries.length})`},
      {id: "gal_bgm", key: "BGM", label: `音乐鉴赏 (${this.bgmTracks.length})`},
    ];
    for (let i = 0; i < tabs.length; i += 1) {
      const t = tabs[i];
      const active = this.galleryTab === t.key || (this.galleryTab === "HUB" && i === 0);
      if (this.galleryTab === "HUB" && i === 0) this.galleryTab = "CG";
      const btn = {
        id: t.id,
        x: 160 + i * 170,
        y: 16,
        w: 158,
        h: 36,
        label: t.label,
        enabled: true,
        onClick: () => {
          this.galleryTab = t.key;
          this.galleryPage = 0;
        },
      };
      this.buttons.push(btn);
      drawFallbackButton(ctx, btn, active || this.isHovered(btn), this.isHovered(btn) && this.pointerDown, true, this.fontFamily);
    }

    if (this.galleryTab === "CG") {
      const cols = 4;
      const rows = 3;
      const perPage = cols * rows;
      const pages = Math.max(1, Math.ceil(this.cgEntries.length / perPage));
      this.galleryPage = clamp(this.galleryPage, 0, pages - 1);
      const cw = Math.floor((this.width - 80 - (cols - 1) * 14) / cols);
      const ch = Math.floor((this.height - 150 - (rows - 1) * 14) / rows);
      for (let i = 0; i < perPage; i += 1) {
        const idx = this.galleryPage * perPage + i;
        if (idx >= this.cgEntries.length) break;
        const entry = this.cgEntries[idx];
        const x = 40 + (i % cols) * (cw + 14);
        const y = 72 + Math.floor(i / cols) * (ch + 14);
        const btn = {
          id: `cg_${idx}`,
          x,
          y,
          w: cw,
          h: ch,
          label: `CG ${idx + 1}`,
          enabled: true,
          onClick: () => {
            this.galleryCg = entry;
            this.screen = "CG_VIEW";
          },
        };
        this.buttons.push(btn);
        drawFallbackButton(ctx, btn, this.isHovered(btn), this.isHovered(btn) && this.pointerDown, true, this.fontFamily);
      }
      if (pages > 1) {
        const pBtn = {id: "g_prev", x: 40, y: this.height - 54, w: 92, h: 36, label: "上一页", enabled: this.galleryPage > 0, onClick: () => { this.galleryPage -= 1; }};
        const nBtn = {id: "g_next", x: 144, y: this.height - 54, w: 92, h: 36, label: "下一页", enabled: this.galleryPage + 1 < pages, onClick: () => { this.galleryPage += 1; }};
        this.buttons.push(pBtn, nBtn);
        drawFallbackButton(ctx, pBtn, this.isHovered(pBtn), false, pBtn.enabled, this.fontFamily);
        drawFallbackButton(ctx, nBtn, this.isHovered(nBtn), false, nBtn.enabled, this.fontFamily);
      }
    } else {
      const perPage = 10;
      const pages = Math.max(1, Math.ceil(this.bgmTracks.length / perPage));
      this.galleryPage = clamp(this.galleryPage, 0, pages - 1);
      for (let i = 0; i < perPage; i += 1) {
        const idx = this.galleryPage * perPage + i;
        if (idx >= this.bgmTracks.length) break;
        const tr = this.bgmTracks[idx];
        const btn = {
          id: `bgm_${idx}`,
          x: 40,
          y: 72 + i * 42,
          w: this.width - 80,
          h: 36,
          label: `${this.playingBgm === tr.index ? "▶ " : ""}${String(tr.index).padStart(2, "0")}. ${tr.title}`,
          enabled: true,
          onClick: () => {
            this.playingBgm = tr.index;
            this.cb.onPlayBgm(tr.name, tr.index);
          },
        };
        this.buttons.push(btn);
        drawFallbackButton(ctx, btn, this.playingBgm === tr.index || this.isHovered(btn), false, true, this.fontFamily);
      }
      const stopBtn = {
        id: "bgm_stop",
        x: 260,
        y: this.height - 54,
        w: 110,
        h: 36,
        label: "停止播放",
        enabled: this.playingBgm >= 0,
        onClick: () => {
          const prevTrack = this.playingBgm;
          this.playingBgm = -1;
          this.cb.onStopBgm(prevTrack);
        },
      };
      this.buttons.push(stopBtn);
      drawFallbackButton(ctx, stopBtn, this.isHovered(stopBtn), false, stopBtn.enabled, this.fontFamily);
      if (pages > 1) {
        const pBtn = {id: "b_prev", x: 40, y: this.height - 54, w: 92, h: 36, label: "上一页", enabled: this.galleryPage > 0, onClick: () => { this.galleryPage -= 1; }};
        const nBtn = {id: "b_next", x: 144, y: this.height - 54, w: 92, h: 36, label: "下一页", enabled: this.galleryPage + 1 < pages, onClick: () => { this.galleryPage += 1; }};
        this.buttons.push(pBtn, nBtn);
        drawFallbackButton(ctx, pBtn, this.isHovered(pBtn), false, pBtn.enabled, this.fontFamily);
        drawFallbackButton(ctx, nBtn, this.isHovered(nBtn), false, nBtn.enabled, this.fontFamily);
      }
    }

    this.addBackButton(ctx, this.assets.omake, elapsed, () => {
      if (this.playingBgm >= 0) {
        const prevTrack = this.playingBgm;
        this.playingBgm = -1;
        this.cb.onStopBgm(prevTrack);
      }
      this.cb.onCloseOverlay();
    });
  }

  renderPlacePanel(ctx, frame, nowMs) {
    const elapsed = Math.floor(nowMs / this.frameMs);
    const cfg = frame.placeMode === 35 ? this.assets.selectPlace2 : this.assets.selectPlace;
    const count = frame.places.length;
    const bw = 180;
    const bh = 42;
    let visibleIdx = 0;
    for (let i = 0; i < count; i += 1) {
      const st = frame.places[i];
      if (st <= 0) continue;
      const key = `place${i + 1}`;
      const px = cfg.number(`${key}PrintX`, 40 + (visibleIdx % 3) * (bw + 16));
      const py = cfg.number(`${key}PrintY`, 80 + Math.floor(visibleIdx / 3) * (bh + 14));
      const pw = clamp(cfg.number(`${key}SizeX`, bw), 24, this.width);
      const ph = clamp(cfg.number(`${key}SizeY`, bh), 24, this.height);
      const spec = cfg.has(`${key}FileName`) ? makeButtonSpec(cfg, key, null, pw, ph) : null;
      const sprite = spec ? this.assets.image(spec.image) : null;
      const btn = {
        id: `place_${i}`,
        x: px,
        y: py,
        w: pw,
        h: ph,
        label: `地点 ${i + 1}`,
        enabled: st === 2,
        spec,
        sprite,
        onClick: () => this.cb.onChoose(i + 1),
      };
      this.buttons.push(btn);
      const hovered = this.isHovered(btn);
      drawGameButton(ctx, btn, hovered, hovered && this.pointerDown, btn.enabled, elapsed, this.fontFamily);
      visibleIdx += 1;
    }
  }

  renderScriptModal(ctx, state, nowMs) {
    const modal = state.frame?.modal;
    if (!modal) return;
    ctx.fillStyle = "rgba(10, 14, 24, 0.88)";
    ctx.fillRect(0, 0, this.width, this.height);
    ctx.save();
    ctx.fillStyle = "#eef2ff";
    ctx.font = `700 20px ${this.fontFamily}`;
    ctx.textAlign = "left";
    ctx.textBaseline = "top";
    ctx.fillText(`模式 ${modal.mode}  (${modal.page + 1}/${Math.max(1, modal.pages)})`, 28, 20);
    ctx.restore();

    const rows = modal.rows || [];
    const maxVisible = Math.min(rows.length, 10);
    for (let i = 0; i < maxVisible; i += 1) {
      const row = rows[i];
      const enabled = (row.flags & 1) !== 0;
      const btn = {
        id: `modal_r_${i}`,
        x: 40,
        y: 68 + i * 44,
        w: this.width - 80,
        h: 38,
        label: row.label || `项目 ${row.id}`,
        enabled,
        onClick: () => this.cb.onModalAction(modal.request, 1, row.id),
      };
      this.buttons.push(btn);
      drawFallbackButton(ctx, btn, this.isHovered(btn), this.isHovered(btn) && this.pointerDown, enabled, this.fontFamily);
    }
    const backBtn = {
      id: "modal_back",
      x: this.width - 130,
      y: this.height - 54,
      w: 100,
      h: 38,
      label: "返回",
      enabled: true,
      onClick: () => this.cb.onModalAction(modal.request, 0, 0),
    };
    this.buttons.push(backBtn);
    drawFallbackButton(ctx, backBtn, this.isHovered(backBtn), false, true, this.fontFamily);
  }

  renderConfirmModal(ctx, nowMs) {
    const m = this.confirmModal;
    // Clear underlying buttons so clicks go ONLY to the self-drawn confirmation modal!
    this.buttons = [];
    this.sliders = [];
    ctx.save();
    ctx.fillStyle = "rgba(5, 7, 14, 0.72)";
    ctx.fillRect(0, 0, this.width, this.height);

    drawRoundRect(ctx, m.x, m.y, m.w, m.h, 10);
    ctx.fillStyle = "#1a2030";
    ctx.fill();
    ctx.lineWidth = 1.5;
    ctx.strokeStyle = "#6c87c4";
    ctx.stroke();

    ctx.fillStyle = "#f2f6ff";
    ctx.font = `700 20px ${this.fontFamily}`;
    ctx.textAlign = "center";
    ctx.textBaseline = "top";
    ctx.fillText(m.title || "确认", m.x + m.w / 2, m.y + 22);

    ctx.fillStyle = "#cfd9ef";
    ctx.font = `500 16px ${this.fontFamily}`;
    ctx.fillText(m.message || "", m.x + m.w / 2, m.y + 66, m.w - 36);
    ctx.restore();

    const okBtn = {
      id: "confirm_ok",
      x: m.x + Math.round(m.w / 2) - 130,
      y: m.y + m.h - 60,
      w: 116,
      h: 40,
      label: "确认",
      enabled: true,
      onClick: m.onConfirm,
    };
    const cancelBtn = {
      id: "confirm_cancel",
      x: m.x + Math.round(m.w / 2) + 14,
      y: m.y + m.h - 60,
      w: 116,
      h: 40,
      label: "取消",
      enabled: true,
      onClick: m.onCancel,
    };
    this.buttons.push(okBtn, cancelBtn);
    drawFallbackButton(ctx, okBtn, this.isHovered(okBtn), this.isHovered(okBtn) && this.pointerDown, true, this.fontFamily);
    drawFallbackButton(ctx, cancelBtn, this.isHovered(cancelBtn), this.isHovered(cancelBtn) && this.pointerDown, true, this.fontFamily);
  }

  renderToast(ctx, text) {
    ctx.save();
    ctx.font = `600 15px ${this.fontFamily}`;
    const tw = Math.min(this.width - 40, ctx.measureText(text).width + 36);
    const tx = Math.round((this.width - tw) / 2);
    const ty = 18;
    drawRoundRect(ctx, tx, ty, tw, 34, 8);
    ctx.fillStyle = "rgba(18, 28, 48, 0.92)";
    ctx.fill();
    ctx.strokeStyle = "#76a6ff";
    ctx.lineWidth = 1;
    ctx.stroke();
    ctx.fillStyle = "#ffffff";
    ctx.textAlign = "center";
    ctx.textBaseline = "middle";
    ctx.fillText(text, this.width / 2, ty + 17);
    ctx.restore();
  }

  addBackButton(ctx, cfg, elapsed, onBack) {
    const hasSkin = cfg?.has("BackFileName");
    const w = hasSkin ? clamp(cfg.number("BackSizeX", 120), 24, 400) : 104;
    const h = hasSkin ? clamp(cfg.number("BackSizeY", 40), 20, 200) : 38;
    const x = hasSkin ? cfg.number("BackPrintX", this.width - w - 24) : this.width - w - 24;
    const y = hasSkin ? cfg.number("BackPrintY", this.height - h - 18) : this.height - h - 18;
    const spec = hasSkin ? makeButtonSpec(cfg, "Back", null, w, h) : null;
    const sprite = spec ? this.assets.image(spec.image) : null;
    const btn = {
      id: "overlay_back",
      x,
      y,
      w,
      h,
      label: "返回",
      enabled: true,
      spec,
      sprite,
      onClick: () => {
        if (spec) this.cb.onPlaySe(spec.sound, spec.voice);
        onBack();
      },
    };
    this.buttons.push(btn);
    const hovered = this.isHovered(btn);
    drawGameButton(ctx, btn, hovered, hovered && this.pointerDown, true, elapsed, this.fontFamily);
  }

  isHovered(btn) {
    if (this.cursorX >= 0 && this.cursorY >= 0 && buttonHitTest(btn, this.cursorX, this.cursorY)) {
      return true;
    }
    return this.focusedId !== null && this.focusedId === btn.id;
  }

  hitButton(x, y) {
    // Iterate top-most first so overlapping controls (e.g. alpha-masked quickSave/quickLoad) hit cleanly.
    for (let i = this.buttons.length - 1; i >= 0; i -= 1) {
      const btn = this.buttons[i];
      if (buttonHitTest(btn, x, y)) return btn;
    }
    return null;
  }

  hitSlider(x, y) {
    for (const s of this.sliders) {
      if (x >= s.x && x <= s.x + s.w && y >= s.y && y <= s.y + s.h) return s;
    }
    return null;
  }

  applySliderAt(slider, x) {
    const frac = clamp((x - slider.trackX) / Math.max(1, slider.trackW), 0, 1);
    const val = Math.round(slider.min + frac * (slider.max - slider.min));
    slider.onChange(val);
  }

  onPointerMove(x, y) {
    this.cursorX = x;
    this.cursorY = y;
    const hit = this.hitButton(x, y);
    if (hit) this.focusedId = hit.id;
    if (this.activeSlider && this.pointerDown) {
      this.applySliderAt(this.activeSlider, x);
    }
  }

  onPointerDown(button, x, y) {
    this.cursorX = x;
    this.cursorY = y;
    if (button === 2) {
      this.cb.onRightClick();
      return true;
    }
    if (button !== 0) return false;
    this.pointerDown = true;
    const slider = this.hitSlider(x, y);
    if (slider) {
      this.activeSlider = slider;
      this.applySliderAt(slider, x);
      return true;
    }
    const hit = this.hitButton(x, y);
    if (hit) {
      this.focusedId = hit.id;
      return true;
    }
    return false;
  }

  onPointerUp(button, x, y) {
    this.cursorX = x;
    this.cursorY = y;
    const wasDown = this.pointerDown;
    this.pointerDown = false;
    if (this.activeSlider) {
      this.activeSlider = null;
      return true;
    }
    if (button !== 0 || !wasDown) return false;
    const hit = this.hitButton(x, y);
    if (hit) {
      if (hit.enabled) hit.onClick();
      return true;
    }
    return false;
  }

  moveFocus(delta) {
    const enabled = this.buttons.filter(b => b.enabled);
    if (enabled.length === 0) return;
    const cur = enabled.findIndex(b => b.id === this.focusedId);
    const next = cur < 0 ? 0 : (cur + delta + enabled.length) % enabled.length;
    this.focusedId = enabled[next].id;
    this.cursorX = -1;
    this.cursorY = -1;
  }

  activateFocused() {
    const btn = this.buttons.find(b => b.id === this.focusedId && b.enabled);
    if (btn) {
      btn.onClick();
      return true;
    }
    return false;
  }
}
