// Retrom SystemNNN custom self-drawn HTML dialog (GPL-2.0-only).
// Used ONLY for IME/CJK text input modals (NAME_INPUT / KANJI_INPUT).
// NEVER uses browser native alert/confirm/prompt.

export async function showInputDialog(spec, command) {
  const overlay = document.createElement("div");
  overlay.setAttribute("role", "dialog");
  overlay.setAttribute("aria-modal", "true");
  overlay.style.cssText =
    "position:fixed;inset:0;z-index:2147483640;display:flex;align-items:center;justify-content:center;" +
    "background:rgba(10,12,18,0.72);font-family:system-ui,-apple-system,sans-serif;";

  const box = document.createElement("div");
  box.style.cssText =
    "width:min(92vw,420px);background:#1b1f2c;color:#f3f5fa;border:1px solid #4d5a7a;" +
    "border-radius:10px;padding:20px 22px;box-shadow:0 16px 40px rgba(0,0,0,0.55);";

  const title = document.createElement("div");
  title.textContent = spec.title || "文字输入";
  title.style.cssText = "font-size:17px;font-weight:600;margin-bottom:10px;";
  box.append(title);

  if (spec.hint) {
    const hint = document.createElement("div");
    hint.textContent = spec.hint;
    hint.style.cssText = "font-size:13px;color:#b8c3dc;margin-bottom:12px;";
    box.append(hint);
  }

  const inputs = [];
  const fields = Array.isArray(spec.fields) && spec.fields.length ? spec.fields : [{label: "输入", value: "", maxBytes: 16}];
  for (const fieldSpec of fields) {
    const row = document.createElement("div");
    row.style.cssText = "margin-bottom:10px;";
    const label = document.createElement("label");
    label.textContent = fieldSpec.label || "";
    label.style.cssText = "display:block;font-size:13px;color:#d6def0;margin-bottom:4px;";
    const input = document.createElement("input");
    input.type = "text";
    input.value = fieldSpec.value || "";
    input.maxLength = Math.max(1, Math.min(256, fieldSpec.maxChars || 64));
    input.style.cssText =
      "width:100%;box-sizing:border-box;padding:8px 10px;border-radius:6px;border:1px solid #59698f;" +
      "background:#0f121a;color:#fff;font-size:15px;outline:none;";
    row.append(label, input);
    box.append(row);
    inputs.push(input);
  }

  const errEl = document.createElement("div");
  errEl.style.cssText = "min-height:18px;font-size:12px;color:#ff8686;margin-bottom:10px;";
  box.append(errEl);

  const actions = document.createElement("div");
  actions.style.cssText = "display:flex;justify-content:flex-end;gap:10px;";

  const okBtn = document.createElement("button");
  okBtn.type = "button";
  okBtn.textContent = "确定";
  okBtn.style.cssText =
    "padding:8px 18px;border-radius:6px;border:none;background:#4478e3;color:#fff;font-size:14px;cursor:pointer;";

  let cancelBtn = null;
  if (spec.allowCancel !== false) {
    cancelBtn = document.createElement("button");
    cancelBtn.type = "button";
    cancelBtn.textContent = "取消";
    cancelBtn.style.cssText =
      "padding:8px 16px;border-radius:6px;border:1px solid #59698f;background:transparent;color:#d6def0;font-size:14px;cursor:pointer;";
    actions.append(cancelBtn);
  }
  actions.append(okBtn);
  box.append(actions);
  overlay.append(box);
  document.body.append(overlay);

  const cleanup = () => {
    overlay.remove();
  };

  try {
    if (inputs[0]) {
      inputs[0].focus();
      inputs[0].select();
    }
    const answer = await new Promise(resolve => {
      const submit = accepted => {
        resolve({accepted, values: inputs.map(i => i.value)});
      };
      okBtn.addEventListener("click", () => submit(true));
      if (cancelBtn) cancelBtn.addEventListener("click", () => submit(false));
      overlay.addEventListener("keydown", event => {
        if (event.key === "Enter") {
          event.preventDefault();
          submit(true);
        } else if (event.key === "Escape" && cancelBtn) {
          event.preventDefault();
          submit(false);
        }
      });
    });
    cleanup();
    await command("inputDialogResult", {
      request: spec.request,
      accepted: answer.accepted,
      values: answer.values,
    });
  } catch (error) {
    cleanup();
    throw error;
  }
}
