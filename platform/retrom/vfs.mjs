// Retrom SystemNNN Content I/O Emscripten VFS (GPL-2.0-only).
// Mounts the Retrom indexed project file tree at /game with bounded range reads,
// small-file LRU caching, per-stream bounded read-ahead, and an in-memory overlay
// for runtime-generated config files (e.g. emberfall-system.cfg).

const S_IFDIR = 0o040000;
const S_IFREG = 0o100000;
const EPERM = 63;
const ENOENT = 44;
const ENOTEMPTY = 55;
const EEXIST = 20;
const EINVAL = 28;

const SMALL_FILE_MAX_BYTES = 256 * 1024;
const SMALL_CACHE_MAX_BYTES = 8 * 1024 * 1024;
const STREAM_WINDOW_BYTES = 64 * 1024;
const OVERLAY_FILE_MAX_BYTES = 4 * 1024 * 1024;

export class ContentIoVfs {
  constructor(files, readAt) {
    this.files = files;
    this.readAt = readAt;
    this.smallCache = new Map();
    this.smallCacheBytes = 0;
    this.rootTree = {kind: "dir", name: "", children: new Map(), lowerMap: new Map()};
    this.stats = {reads: 0, bytesRead: 0, cacheHits: 0};

    for (let id = 0; id < files.length; id += 1) {
      const entry = files[id];
      const normalized = String(entry.path || "").replace(/\\/g, "/").replace(/^\/+|\/+$/g, "");
      if (!normalized) continue;
      const parts = normalized.split("/").filter(Boolean);
      let dir = this.rootTree;
      for (let i = 0; i < parts.length - 1; i += 1) {
        const seg = parts[i];
        let next = dir.children.get(seg);
        if (!next) {
          next = {kind: "dir", name: seg, children: new Map(), lowerMap: new Map()};
          dir.children.set(seg, next);
          const low = seg.toLowerCase();
          if (!dir.lowerMap.has(low)) dir.lowerMap.set(low, seg);
        }
        if (next.kind !== "dir") break;
        dir = next;
      }
      const leaf = parts[parts.length - 1];
      if (!dir.children.has(leaf)) {
        dir.children.set(leaf, {
          kind: "file",
          name: leaf,
          fileId: id,
          sizeBytes: entry.sizeBytes,
          path: entry.path,
        });
        const low = leaf.toLowerCase();
        if (!dir.lowerMap.has(low)) dir.lowerMap.set(low, leaf);
      }
    }
  }

  readRange(fileId, fileSize, offset, out) {
    if (offset >= fileSize || out.length === 0) return 0;
    const toRead = Math.min(out.length, fileSize - offset);
    if (fileSize <= SMALL_FILE_MAX_BYTES) {
      const full = this.readSmallFileById(fileId, fileSize);
      out.set(full.subarray(offset, offset + toRead), 0);
      return toRead;
    }
    const target = toRead === out.length ? out : out.subarray(0, toRead);
    this.stats.reads += 1;
    this.stats.bytesRead += toRead;
    return this.readAt(fileId, offset, target);
  }

  readSmallFileById(fileId, fileSize) {
    const hit = this.smallCache.get(fileId);
    if (hit) {
      this.smallCache.delete(fileId);
      this.smallCache.set(fileId, hit);
      this.stats.cacheHits += 1;
      return hit;
    }
    const buf = new Uint8Array(fileSize);
    if (fileSize > 0) {
      this.stats.reads += 1;
      this.stats.bytesRead += fileSize;
      this.readAt(fileId, 0, buf);
    }
    while (this.smallCacheBytes + fileSize > SMALL_CACHE_MAX_BYTES && this.smallCache.size > 0) {
      const oldestKey = this.smallCache.keys().next().value;
      const oldestVal = this.smallCache.get(oldestKey);
      this.smallCache.delete(oldestKey);
      this.smallCacheBytes -= oldestVal.length;
    }
    if (fileSize <= SMALL_CACHE_MAX_BYTES) {
      this.smallCache.set(fileId, buf);
      this.smallCacheBytes += fileSize;
    }
    return buf;
  }

  // Case-insensitive lookup helper for JS UI asset / config readers.
  findEntry(...segments) {
    let cur = this.rootTree;
    for (const raw of segments) {
      if (!cur || cur.kind !== "dir") return null;
      const parts = String(raw || "").replace(/\\/g, "/").split("/").filter(Boolean);
      for (const seg of parts) {
        if (!cur || cur.kind !== "dir") return null;
        let next = cur.children.get(seg);
        if (!next) {
          const mapped = cur.lowerMap.get(seg.toLowerCase());
          if (mapped) next = cur.children.get(mapped);
        }
        cur = next || null;
      }
    }
    return cur;
  }

  readEntryBytes(entry, maxBytes = 4 * 1024 * 1024) {
    if (!entry || entry.kind !== "file") return null;
    if (entry.sizeBytes > maxBytes) {
      throw new Error(`SYSTEMNNN_FILE_TOO_LARGE:${entry.path}`);
    }
    if (entry.sizeBytes <= SMALL_FILE_MAX_BYTES) {
      return this.readSmallFileById(entry.fileId, entry.sizeBytes);
    }
    const out = new Uint8Array(entry.sizeBytes);
    if (entry.sizeBytes > 0) {
      this.stats.reads += 1;
      this.stats.bytesRead += entry.sizeBytes;
      this.readAt(entry.fileId, 0, out);
    }
    return out;
  }

  readRelativeBytes(relPath, maxBytes = 4 * 1024 * 1024) {
    const entry = this.findEntry(relPath);
    return entry ? this.readEntryBytes(entry, maxBytes) : null;
  }

  listDirectory(...segments) {
    const dir = segments.length ? this.findEntry(...segments) : this.rootTree;
    if (!dir || dir.kind !== "dir") return [];
    return [...dir.children.values()];
  }

  mount(FS, mountPoint = "/game") {
    const vfs = this;
    const now = Date.now();
    const errno = code => new FS.ErrnoError(code);

    const CONTENTIOFS = {
      mount() {
        return CONTENTIOFS.createNode(null, "/", S_IFDIR | 0o755, 0, vfs.rootTree);
      },

      createNode(parent, name, mode, dev, treeEntry = null) {
        const node = FS.createNode(parent, name, mode, dev);
        node.atime = node.mtime = node.ctime = now;
        if (FS.isDir(node.mode)) {
          node.node_ops = CONTENTIOFS.dir_node_ops;
          node.stream_ops = CONTENTIOFS.dir_stream_ops;
          node.contents = new Map();
          node._tree = treeEntry;
          node._populated = false;
        } else if (FS.isFile(node.mode)) {
          node.node_ops = CONTENTIOFS.file_node_ops;
          node.stream_ops = CONTENTIOFS.file_stream_ops;
          if (treeEntry && treeEntry.kind === "file") {
            node._fileId = treeEntry.fileId;
            node._fileSize = treeEntry.sizeBytes;
            node._overlay = null;
            node.usedBytes = treeEntry.sizeBytes;
          } else {
            node._fileId = -1;
            node._fileSize = 0;
            node._overlay = new Uint8Array(0);
            node.usedBytes = 0;
          }
        } else {
          throw errno(EPERM);
        }
        if (parent) {
          parent.contents.set(name, node);
        }
        return node;
      },

      ensureDirPopulated(dirNode) {
        if (dirNode._populated || !dirNode._tree || dirNode._tree.kind !== "dir") return;
        dirNode._populated = true;
        for (const [childName, childEntry] of dirNode._tree.children) {
          if (dirNode.contents.has(childName)) continue;
          const mode = childEntry.kind === "dir" ? (S_IFDIR | 0o755) : (S_IFREG | 0o644);
          CONTENTIOFS.createNode(dirNode, childName, mode, 0, childEntry);
        }
      },

      getattr(node) {
        const isDir = FS.isDir(node.mode);
        const size = isDir ? 4096 : (node._overlay !== null ? node.usedBytes : node._fileSize);
        return {
          dev: 1,
          ino: node.id,
          mode: node.mode,
          nlink: 1,
          uid: 0,
          gid: 0,
          rdev: node.rdev || 0,
          size,
          atime: new Date(node.atime),
          mtime: new Date(node.mtime),
          ctime: new Date(node.ctime),
          blksize: 4096,
          blocks: Math.ceil(size / 4096),
        };
      },

      setattr(node, attr) {
        if (attr.mode !== undefined) node.mode = attr.mode;
        if (attr.atime !== undefined) node.atime = attr.atime;
        if (attr.mtime !== undefined) node.mtime = attr.mtime;
        if (attr.ctime !== undefined) node.ctime = attr.ctime;
        if (attr.size !== undefined && FS.isFile(node.mode)) {
          if (node._overlay === null) {
            if (attr.size === 0) {
              node._overlay = new Uint8Array(0);
              node.usedBytes = 0;
            } else {
              throw errno(EPERM);
            }
          } else {
            const nextSize = Math.max(0, Math.min(OVERLAY_FILE_MAX_BYTES, attr.size));
            const next = new Uint8Array(nextSize);
            next.set(node._overlay.subarray(0, Math.min(nextSize, node.usedBytes)));
            node._overlay = next;
            node.usedBytes = nextSize;
          }
        }
      },

      dir_node_ops: {
        getattr(node) { return CONTENTIOFS.getattr(node); },
        setattr(node, attr) { CONTENTIOFS.setattr(node, attr); },
        lookup(parent, name) {
          CONTENTIOFS.ensureDirPopulated(parent);
          const child = parent.contents.get(name);
          if (!child) throw errno(ENOENT);
          return child;
        },
        readdir(node) {
          CONTENTIOFS.ensureDirPopulated(node);
          const entries = [".", ".."];
          for (const key of node.contents.keys()) entries.push(key);
          return entries;
        },
        mknod(parent, name, mode, dev) {
          CONTENTIOFS.ensureDirPopulated(parent);
          if (parent.contents.has(name)) throw errno(EEXIST);
          return CONTENTIOFS.createNode(parent, name, mode, dev, null);
        },
        rename(oldNode, newDir, newName) {
          CONTENTIOFS.ensureDirPopulated(oldNode.parent);
          CONTENTIOFS.ensureDirPopulated(newDir);
          const existing = newDir.contents.get(newName);
          if (existing) {
            if (FS.isDir(oldNode.mode)) {
              CONTENTIOFS.ensureDirPopulated(existing);
              if (existing.contents.size > 0) throw errno(ENOTEMPTY);
            }
            FS.hashRemoveNode(existing);
          }
          oldNode.parent.contents.delete(oldNode.name);
          newDir.contents.set(newName, oldNode);
          oldNode.parent = newDir;
          oldNode.name = newName;
          oldNode.ctime = newDir.mtime = Date.now();
        },
        unlink(parent, name) {
          CONTENTIOFS.ensureDirPopulated(parent);
          if (!parent.contents.has(name)) throw errno(ENOENT);
          parent.contents.delete(name);
          parent.mtime = Date.now();
        },
        rmdir(parent, name) {
          CONTENTIOFS.ensureDirPopulated(parent);
          const node = parent.contents.get(name);
          if (!node) throw errno(ENOENT);
          CONTENTIOFS.ensureDirPopulated(node);
          if (node.contents.size > 0) throw errno(ENOTEMPTY);
          parent.contents.delete(name);
        },
      },

      file_node_ops: {
        getattr(node) { return CONTENTIOFS.getattr(node); },
        setattr(node, attr) { CONTENTIOFS.setattr(node, attr); },
      },

      dir_stream_ops: {
        llseek(stream, offset, whence) {
          let position = offset;
          if (whence === 1) position += stream.position;
          else if (whence === 2) position += 0;
          if (position < 0) throw errno(EINVAL);
          return position;
        },
      },

      file_stream_ops: {
        llseek(stream, offset, whence) {
          const node = stream.node;
          const size = node._overlay !== null ? node.usedBytes : node._fileSize;
          let position = offset;
          if (whence === 1) position += stream.position;
          else if (whence === 2) position += size;
          if (position < 0) throw errno(EINVAL);
          return position;
        },

        read(stream, buffer, offset, length, position) {
          const node = stream.node;
          if (length <= 0) return 0;
          if (node._overlay !== null) {
            const avail = Math.max(0, node.usedBytes - position);
            const n = Math.min(length, avail);
            if (n <= 0) return 0;
            buffer.set(node._overlay.subarray(position, position + n), offset);
            return n;
          }
          const fileSize = node._fileSize;
          if (position >= fileSize) return 0;
          const toRead = Math.min(length, fileSize - position);
          if (toRead <= 0) return 0;

          if (fileSize <= SMALL_FILE_MAX_BYTES) {
            const full = vfs.readSmallFileById(node._fileId, fileSize);
            buffer.set(full.subarray(position, position + toRead), offset);
            return toRead;
          }

          // For large archives/files, use a small bounded per-stream read-ahead window
          // for tiny sequential reads, and direct exact slice reads for larger chunks.
          if (toRead < STREAM_WINDOW_BYTES) {
            const win = stream._win;
            if (win && position >= win.start && position + toRead <= win.end) {
              const rel = position - win.start;
              buffer.set(win.data.subarray(rel, rel + toRead), offset);
              return toRead;
            }
            const winLen = Math.min(STREAM_WINDOW_BYTES, fileSize - position);
            const data = new Uint8Array(winLen);
            vfs.stats.reads += 1;
            vfs.stats.bytesRead += winLen;
            const got = vfs.readAt(node._fileId, position, data);
            stream._win = {start: position, end: position + got, data};
            const copied = Math.min(toRead, got);
            buffer.set(data.subarray(0, copied), offset);
            return copied;
          }

          const slice = buffer.subarray(offset, offset + toRead);
          vfs.stats.reads += 1;
          vfs.stats.bytesRead += toRead;
          return vfs.readAt(node._fileId, position, slice);
        },

        write(stream, buffer, offset, length, position) {
          const node = stream.node;
          if (length <= 0) return 0;
          if (position + length > OVERLAY_FILE_MAX_BYTES) throw errno(EPERM);
          if (node._overlay === null) {
            node._overlay = new Uint8Array(Math.max(256, position + length));
            node.usedBytes = 0;
          }
          if (position + length > node._overlay.length) {
            const cap = Math.min(OVERLAY_FILE_MAX_BYTES, Math.max(position + length, node._overlay.length * 2));
            const next = new Uint8Array(cap);
            next.set(node._overlay.subarray(0, node.usedBytes));
            node._overlay = next;
          }
          node._overlay.set(buffer.subarray(offset, offset + length), position);
          if (position + length > node.usedBytes) node.usedBytes = position + length;
          node.mtime = Date.now();
          return length;
        },
      },
    };

    try { FS.mkdir(mountPoint); } catch {}
    FS.mount(CONTENTIOFS, {}, mountPoint);
    try { FS.mkdir("/save"); } catch {}
    try { FS.mkdir("/save/chart"); } catch {}
  }
}
