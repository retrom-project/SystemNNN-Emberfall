// Retrom SystemNNN SaveStore (GPL-2.0-only).
// Host owns persistence and user isolation via systemnnn-save-files-v1.
import {bytesToBase64} from "./text-decoder.mjs";

export const maximum = 128 * 1024 * 1024;
export const progressPattern = /(?:^|\/)(?:t?data\d+|quick)\.sav$/u;
export const systemSyncDelayMs = 30_000;

export function savePath(path) {
  if (
    typeof path !== "string" ||
    !path ||
    path.length > 4096 ||
    /[\\:\x00-\x1f]/.test(path) ||
    path.split("/").some(part => !part || part === "." || part === "..")
  ) {
    throw new Error("SYSTEMNNN_SAVE_PATH_INVALID");
  }
  return path.toLowerCase();
}

// GameSession::inspect_pc_save packs PcSavePreview::time (7 elements, weekday omitted) as:
// [year, month, day, hour, minute, second, millisecond].
export function formatPcSaveTime(time) {
  if (!Array.isArray(time) || time.length < 5) return "";
  const [year, month, day, hour, minute] = time;
  if (!Number.isInteger(year) || year <= 0) return "";
  const pad2 = n => String(Math.max(0, Number.isFinite(n) ? Math.trunc(n) : 0)).padStart(2, "0");
  return `${year}/${pad2(month)}/${pad2(day)} ${pad2(hour)}:${pad2(minute)}`;
}

export class SaveStore {
  constructor(scope, snapshot = null) {
    this.scope = scope;
    this.files = new Map();
    this.encoded = new Map();
    this.revision = 0;
    this.acknowledged = 0;
    this.savePoint = 0;
    this.acknowledgedSavePoint = 0;
    this.capturedSavePoint = 0;
    this.changedAt = 0;
    if (!snapshot) return;
    if (
      snapshot.format !== "systemnnn-save-files" ||
      snapshot.version !== 1 ||
      snapshot.scope !== scope ||
      !Array.isArray(snapshot.files) ||
      JSON.stringify(snapshot).length > maximum
    ) {
      throw new Error("SYSTEMNNN_SAVE_INVALID");
    }
    for (const entry of snapshot.files) {
      const path = savePath(entry.path);
      if (this.files.has(path) || typeof entry.data !== "string") {
        throw new Error("SYSTEMNNN_SAVE_INVALID");
      }
      const bytes = Uint8Array.from(atob(entry.data), char => char.charCodeAt(0));
      if (bytesToBase64(bytes) !== entry.data) {
        throw new Error("SYSTEMNNN_SAVE_INVALID");
      }
      this.files.set(path, bytes);
      this.encoded.set(path, entry.data);
    }
    this.check();
  }

  check() {
    let bytes = 0;
    for (const data of this.files.values()) bytes += data.length;
    if (this.files.size > 10000 || bytes > 64 * 1024 * 1024) {
      throw new Error("SYSTEMNNN_SAVE_LIMIT");
    }
  }

  get(path) {
    return this.files.get(savePath(path)) || null;
  }

  has(path) {
    return this.files.has(savePath(path));
  }

  list() {
    return [...this.files.keys()];
  }

  write(path, bytes) {
    path = savePath(path);
    const previous = this.files.get(path);
    const copy = bytes.slice();
    if (previous?.length === copy.length && previous.every((byte, idx) => byte === copy[idx])) {
      return;
    }
    this.files.set(path, copy);
    try {
      this.check();
    } catch (error) {
      if (previous) this.files.set(path, previous);
      else this.files.delete(path);
      throw error;
    }
    this.encoded.delete(path);
    this.revision += 1;
    if (!this.changedAt) {
      this.changedAt = Date.now();
    }
    if (progressPattern.test(path) && copy.length > 32) {
      this.savePoint += 1;
    }
  }

  remove(path) {
    const normalized = savePath(path);
    if (this.files.delete(normalized)) {
      this.encoded.delete(normalized);
      this.revision += 1;
      if (!this.changedAt) {
        this.changedAt = Date.now();
      }
    }
  }

  status(now = Date.now(), immediate = false) {
    const progress = [...this.files].some(([path, bytes]) => progressPattern.test(path) && bytes.length > 32);
    const dirty = this.revision !== this.acknowledged;
    const hasNewSavePoint = this.savePoint !== this.acknowledgedSavePoint;
    const systemReady = this.changedAt > 0 && now - this.changedAt >= systemSyncDelayMs;
    return {
      progress,
      revision: String(this.revision),
      changed: dirty && (immediate || hasNewSavePoint || systemReady),
    };
  }

  acknowledge(revision) {
    if (String(this.revision) === revision) {
      this.acknowledged = this.revision;
      this.acknowledgedSavePoint = this.savePoint;
      this.changedAt = 0;
    }
  }

  export() {
    if (!this.status().progress) throw new Error("SYSTEMNNN_NO_SAVE");
    const files = [...this.files]
      .sort(([a], [b]) => (a < b ? -1 : 1))
      .map(([path, bytes]) => {
        let data = this.encoded.get(path);
        if (data === undefined) {
          data = bytesToBase64(bytes);
          this.encoded.set(path, data);
        }
        return {path, data};
      });
    let jsonLen = JSON.stringify({
      format: "systemnnn-save-files",
      version: 1,
      scope: this.scope,
      files: [],
    }).length;
    for (let i = 0; i < files.length; i += 1) {
      if (i > 0) jsonLen += 1;
      jsonLen += 19 + JSON.stringify(files[i].path).length + files[i].data.length;
    }
    if (jsonLen > maximum) throw new Error("SYSTEMNNN_SAVE_LIMIT");
    const snapshot = {
      format: "systemnnn-save-files",
      version: 1,
      scope: this.scope,
      files,
    };
    const unchanged = this.savePoint === this.capturedSavePoint;
    this.capturedSavePoint = this.savePoint;
    return {
      snapshot,
      revision: String(this.revision),
      ...(unchanged ? {screenshot: "UNCHANGED"} : {}),
    };
  }
}
