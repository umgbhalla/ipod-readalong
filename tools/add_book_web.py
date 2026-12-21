#!/usr/bin/env python3
"""Local drop page for tools/add_book: tools/add_book serve [--port 8765].

Binds 127.0.0.1 only. Every write needs the per-run token embedded in the
page. Uploads stream to private/addbook/uploads/<job>/; one build runs at a
time at nice 15. Copying to the iPod is a dry run until the page's
"Copy to iPod" is confirmed.
"""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import re
import secrets
import shutil
import sys
import threading
import time
from urllib.parse import parse_qs, unquote, urlparse

sys.path.insert(0, str(Path(__file__).resolve().parent))
import add_book as ab  # noqa: E402

BUILD_LOCK = threading.Lock()
JOB_RE = re.compile(r"^[a-f0-9]{16}$")
KINDS = ("epub", "audio", "transcript")

PAGE = r"""<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Add a book to ReadAlong</title>
<style>
:root{color-scheme:light dark;--bg:#f5efe3;--fg:#2c2a26;--mut:#6c665c;--acc:#3c5a78;--card:#fffaf0;--bd:#d8cfbe}
@media (prefers-color-scheme:dark){:root{--bg:#1d1c1a;--fg:#ece6da;--mut:#a59d8f;--acc:#8fb3d9;--card:#272522;--bd:#3a3732}}
*{box-sizing:border-box}body{margin:0;font:15px/1.45 -apple-system,system-ui,sans-serif;background:var(--bg);color:var(--fg)}
main{max-width:860px;margin:0 auto;padding:28px 20px 60px}h1{font-size:22px;margin:0 0 4px}p.sub{color:var(--mut);margin:0 0 20px}
#drop{border:2px dashed var(--bd);border-radius:12px;padding:34px 20px;text-align:center;background:var(--card);cursor:pointer}
#drop.over{border-color:var(--acc)}#files{margin:14px 0;padding:0;list-style:none}#files li{padding:3px 0;color:var(--mut)}
#files b{color:var(--fg);font-weight:600}.row{display:flex;gap:12px;flex-wrap:wrap;align-items:end;margin:12px 0}
label{display:flex;flex-direction:column;font-size:13px;color:var(--mut);gap:4px}
input[type=text]{font:inherit;padding:7px 9px;border:1px solid var(--bd);border-radius:7px;background:var(--card);color:var(--fg);min-width:220px}
button{font:inherit;padding:8px 16px;border-radius:8px;border:1px solid var(--acc);background:var(--acc);color:var(--bg);cursor:pointer}
button.alt{background:transparent;color:var(--acc)}button:disabled{opacity:.45;cursor:default}
#status{margin-top:18px;padding:14px;border-radius:10px;background:var(--card);border:1px solid var(--bd);display:none}
#score{font-size:20px;font-weight:600}#log{white-space:pre-wrap;font:12px ui-monospace,monospace;color:var(--mut);max-height:180px;overflow:auto}
#pages{display:flex;gap:12px;flex-wrap:wrap;margin:12px 0}#pages img{width:240px;height:432px;border-radius:8px;border:1px solid var(--bd)}
#plan{font:12px ui-monospace,monospace;white-space:pre-wrap}.err{color:#b3261e}
</style></head><body><main>
<h1>Add a book</h1>
<p class="sub">Drop an EPUB with its audiobook (an .m4b, or a folder of .mp3 parts), or an EPUB alone with "Vocalizer edition" ticked.</p>
<div id="drop" tabindex="0">Drop files or a folder here, or click to choose<input id="pick" type="file" multiple hidden></div>
<ul id="files"></ul>
<div class="row">
<label>Book id (optional)<input type="text" id="bookid" placeholder="from the EPUB file name"></label>
<label>Language (optional)<input type="text" id="lang" placeholder="auto"></label>
<label title="No recording: the firmware Vocalizer speaks it. Opens only in a reader with Vocalizer support."><span><input type="checkbox" id="voice"> Vocalizer edition</span></label>
<button id="build" disabled>Build and check</button>
</div>
<section id="status"><div id="score"></div><div id="detail"></div><div id="pages"></div>
<div class="row"><label>iPod mount<input type="text" id="ipod" value="/Volumes/IPOD"></label>
<button class="alt" id="plan-btn" disabled>Dry run</button><button id="copy" disabled>Copy to iPod</button></div>
<div id="plan"></div><div id="log"></div></section>
</main><script>
const TOKEN = "__TOKEN__";
const AUDIO = /\.(m4b|m4a|mp3|aac|wav|flac|ogg|opus)$/i, TRANS = /\.(json|srt)$/i;
let chosen = [], job = null, timer = null;
const $ = id => document.getElementById(id);
const api = (path, opts = {}) => fetch(path, {...opts, headers: {"X-Token": TOKEN, ...(opts.headers || {})}})
  .then(async r => { const j = await r.json(); if (!r.ok) throw new Error(j.error || r.statusText); return j; });
function kind(f) { return /\.epub$/i.test(f.name) ? "epub" : AUDIO.test(f.name) ? "audio" : TRANS.test(f.name) ? "transcript" : null; }
function show() {
  const ul = $("files"); ul.textContent = "";
  for (const f of chosen) { const li = document.createElement("li"); const b = document.createElement("b");
    b.textContent = f.kind; li.append(b, " " + f.path + " (" + (f.file.size / 1048576).toFixed(1) + " MB)"); ul.append(li); }
  const epubs = chosen.filter(f => f.kind === "epub").length;
  const audio = chosen.some(f => f.kind === "audio");
  $("voice").disabled = audio;
  $("build").disabled = epubs !== 1 || (!audio && !$("voice").checked);
  $("build").textContent = audio ? "Build and check" : "Build voice edition";
}
function add(file, path) { const k = kind(file); if (k && !file.name.startsWith(".")) chosen.push({file, kind: k, path: path || file.name}); }
async function walk(entry, prefix) {
  if (entry.isFile) await new Promise(res => entry.file(f => { add(f, prefix + f.name); res(); }, res));
  else if (entry.isDirectory) { const rd = entry.createReader(); let batch;
    do { batch = await new Promise(res => rd.readEntries(res, () => res([]))); for (const e of batch) await walk(e, prefix + entry.name + "/"); } while (batch.length); }
}
$("voice").onchange = show;
const drop = $("drop");
drop.onclick = () => $("pick").click();
$("pick").onchange = e => { for (const f of e.target.files) add(f); show(); };
drop.ondragover = e => { e.preventDefault(); drop.classList.add("over"); };
drop.ondragleave = () => drop.classList.remove("over");
drop.ondrop = async e => { e.preventDefault(); drop.classList.remove("over");
  const entries = [...e.dataTransfer.items].map(i => i.webkitGetAsEntry && i.webkitGetAsEntry()).filter(Boolean);
  if (entries.length) for (const en of entries) await walk(en, ""); else for (const f of e.dataTransfer.files) add(f);
  show(); };
$("build").onclick = async () => {
  $("build").disabled = true; $("status").style.display = "block"; $("pages").textContent = ""; $("plan").textContent = "";
  $("score").textContent = "Uploading…"; $("detail").textContent = "";
  try {
    job = (await api("/api/job", {method: "POST"})).job;
    for (const [i, f] of chosen.entries()) {
      $("detail").textContent = "Uploading " + (i + 1) + " of " + chosen.length + ": " + f.path;
      await api("/api/job/" + job + "/file?kind=" + f.kind + "&name=" + encodeURIComponent(String(i).padStart(4, "0") + "-" + f.path.replaceAll("/", "_")),
                {method: "PUT", body: f.file});
    }
    await api("/api/job/" + job + "/build", {method: "POST", body: JSON.stringify({book_id: $("bookid").value.trim(), language: $("lang").value.trim(), voice: $("voice").checked})});
    poll();
  } catch (err) { fail(err.message); }
};
function fail(msg) { $("score").textContent = "Failed"; $("detail").innerHTML = ""; const s = document.createElement("span"); s.className = "err"; s.textContent = msg; $("detail").append(s); $("build").disabled = false; }
async function poll() {
  clearTimeout(timer);
  const st = await api("/api/job/" + job);
  $("log").textContent = st.log.join("\n");
  if (st.state === "error") return fail(st.error);
  if (st.state !== "done") { $("score").textContent = st.state === "queued" ? "Waiting for another build…" : "Building…"; timer = setTimeout(poll, 1500); return; }
  const r = st.result, q = r.score;
  $("score").textContent = q.score_pct != null ? "Book score " + q.score_pct + "%" : "Vocalizer edition";
  $("detail").textContent = q.score_pct != null
    ? (q.credited ?? "") + (q.credited != null ? " of " + q.sentences + " sentences credited, " : "") + "basis " + q.basis + " · " + r.checks.checks.chapters + " chapters"
    : q.published_sentences + " sentences in " + q.chapters + " chapters, spoken on the iPod. " + (r.checks.preview_note || "");
  for (const w of r.warnings || []) { const d = document.createElement("div"); d.className = "err"; d.textContent = "Warning: " + w; $("detail").append(d); }
  const pages = $("pages"); pages.textContent = "";
  for (const n of st.previews) { const img = document.createElement("img"); img.alt = "Page " + n; img.src = "/api/job/" + job + "/preview/" + n + "?t=" + Date.now(); pages.append(img); }
  $("plan-btn").disabled = $("copy").disabled = false; $("build").disabled = false;
  showPlan(r.install);
}
function showPlan(p) {
  const lines = [];
  if (p.problem) lines.push("Cannot copy: " + p.problem);
  if (p.warning) lines.push("Warning: " + p.warning);
  lines.push((p.installed ? "Copied" : p.dry_run ? "Dry run" : "") + " → " + p.dest);
  for (const a of p.actions || []) lines.push("  • " + a);
  $("plan").textContent = lines.join("\n");
}
$("plan-btn").onclick = () => api("/api/job/" + job + "/install", {method: "POST", body: JSON.stringify({ipod: $("ipod").value, confirm: false})}).then(showPlan, e => $("plan").textContent = e.message);
$("copy").onclick = () => { if (!confirm("Copy this book to " + $("ipod").value + "? An existing copy is backed up to the Mac first.")) return;
  $("copy").disabled = true;
  api("/api/job/" + job + "/install", {method: "POST", body: JSON.stringify({ipod: $("ipod").value, confirm: true})})
    .then(showPlan, e => $("plan").textContent = e.message).finally(() => $("copy").disabled = false); };
</script></body></html>
"""


class Jobs:
    def __init__(self, root: Path):
        self.root = root
        self.jobs = {}
        self.lock = threading.Lock()

    def new(self):
        jid = secrets.token_hex(8)
        with self.lock:
            self.jobs[jid] = {"state": "uploading", "log": [], "result": None, "error": None,
                              "dir": self.root / "uploads" / jid, "t": time.time()}
        return jid

    def get(self, jid):
        with self.lock:
            return self.jobs.get(jid) if JOB_RE.match(jid or "") else None


def _strip_upload_index(files: list) -> list:
    """The page prefixes each upload with its browser index ("0007-"), which
    is file-picker order (part1, part10, part2). Drop it so add_book joins the
    parts in natural name order; keep it only where two uploads share a name."""
    names = [re.sub(r"^\d{4}-", "", f.name) for f in files]
    out = []
    for f, n in zip(files, names):
        if n and names.count(n) == 1 and n != f.name:
            f = f.rename(f.with_name(n))
        out.append(f)
    return out


def run_build(jobs: Jobs, jid: str, opts: dict):
    job = jobs.get(jid)
    log = lambda m: job["log"].append(str(m))  # noqa: E731
    job["state"] = "queued"
    with BUILD_LOCK:
        job["state"] = "building"
        try:
            d = job["dir"]
            epubs = sorted((d / "epub").glob("*"))
            audio = _strip_upload_index(sorted((d / "audio").glob("*"))) if (d / "audio").is_dir() else []
            trans = sorted((d / "transcript").glob("*")) if (d / "transcript").is_dir() else []
            if len(epubs) != 1:
                raise ab.AddBookError("drop exactly one EPUB")
            if len(trans) > 1:
                raise ab.AddBookError("drop at most one transcript")
            epub = epubs[0]
            nice_epub = epub.with_name(re.sub(r"^\d{4}-", "", epub.name))  # book id from the real name
            epub.rename(nice_epub)
            rep = ab.add_book(nice_epub, audio=audio or None, transcript=trans[0] if trans else None,
                              voice=opts.get("voice") is True and not audio,
                              book_id=opts.get("book_id") or None, language=opts.get("language") or None,
                              work_root=jobs.root, replace=True, ipod=Path(opts.get("ipod") or "/Volumes/IPOD"),
                              do_install=False, log=log)
            job["result"] = rep
            job["state"] = "done"
            log(ab.summary_line(rep))
            shutil.rmtree(d / "audio", ignore_errors=True)  # large; the package holds its own copy
        except Exception as exc:  # noqa: BLE001 - report every failure to the page
            job["error"] = f"{type(exc).__name__}: {exc}" if not isinstance(exc, (ab.AddBookError, ab.hp.PackError)) else str(exc)
            job["state"] = "error"
            log("error: " + job["error"])


def make_handler(jobs: Jobs, token: str):
    page = PAGE.replace("__TOKEN__", token).encode()

    class H(BaseHTTPRequestHandler):
        server_version = "add_book/1"

        def log_message(self, fmt, *args):
            pass

        def _send(self, code, body: bytes, ctype="application/json"):
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.send_header("X-Content-Type-Options", "nosniff")
            self.end_headers()
            self.wfile.write(body)

        def _json(self, code, obj):
            self._send(code, json.dumps(obj, default=str).encode())

        def _local(self):
            host = (self.headers.get("Host") or "").rsplit(":", 1)[0]
            return host in ("127.0.0.1", "localhost", "[::1]")

        def _authed(self):
            return self._local() and secrets.compare_digest(self.headers.get("X-Token", ""), token)

        def _route(self):
            u = urlparse(self.path)
            return [unquote(p) for p in u.path.strip("/").split("/")], parse_qs(u.query)

        def _body_json(self):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 65536:
                raise ValueError("body too large")
            return json.loads(self.rfile.read(n) or b"{}")

        def do_GET(self):
            if not self._local():
                return self._json(403, {"error": "local only"})
            parts, _ = self._route()
            if parts == [""]:
                return self._send(200, page, "text/html; charset=utf-8")
            if len(parts) >= 3 and parts[:2] == ["api", "job"]:
                job = jobs.get(parts[2])
                if not job:
                    return self._json(404, {"error": "no such job"})
                if len(parts) == 3:
                    prev = []
                    if job["result"]:
                        prev = [i + 1 for i, p in enumerate(job["result"]["checks"].get("preview", []))]
                    return self._json(200, {"state": job["state"], "log": job["log"][-40:],
                                            "error": job["error"], "result": job["result"], "previews": prev})
                if len(parts) == 5 and parts[3] == "preview" and job["result"]:
                    shots = job["result"]["checks"].get("preview", [])
                    try:
                        n = int(parts[4])
                        path = Path(shots[n - 1])
                    except (ValueError, IndexError):
                        return self._json(404, {"error": "no such page"})
                    ctype = "image/png" if path.suffix == ".png" else "image/bmp"
                    return self._send(200, path.read_bytes(), ctype)
            return self._json(404, {"error": "not found"})

        def do_POST(self):
            if not self._authed():
                return self._json(403, {"error": "bad token or host"})
            parts, _ = self._route()
            try:
                if parts == ["api", "job"]:
                    return self._json(200, {"job": jobs.new()})
                job = jobs.get(parts[2]) if len(parts) == 4 and parts[:2] == ["api", "job"] else None
                if not job:
                    return self._json(404, {"error": "no such job"})
                opts = self._body_json()
                if parts[3] == "build":
                    if job["state"] in ("queued", "building"):
                        return self._json(409, {"error": "already building"})
                    job.update(state="queued", error=None, result=None, log=[])
                    threading.Thread(target=run_build, args=(jobs, parts[2], opts), daemon=True).start()
                    return self._json(200, {"ok": True})
                if parts[3] == "install":
                    if job["state"] != "done":
                        return self._json(409, {"error": "build first"})
                    pkg = Path(job["result"]["package"])
                    with BUILD_LOCK:
                        plan = ab.install(pkg, Path(opts.get("ipod") or "/Volumes/IPOD"), jobs.root / "backups",
                                          dry_run=opts.get("confirm") is not True,
                                          log=lambda m: job["log"].append(m))
                    job["result"]["install"] = plan
                    return self._json(200, plan)
            except (ab.AddBookError, ab.hp.PackError, OSError, ValueError) as exc:
                return self._json(400, {"error": str(exc)})
            return self._json(404, {"error": "not found"})

        def do_PUT(self):
            if not self._authed():
                return self._json(403, {"error": "bad token or host"})
            parts, q = self._route()
            job = jobs.get(parts[2]) if len(parts) == 4 and parts[:2] == ["api", "job"] and parts[3] == "file" else None
            if not job or job["state"] != "uploading":
                return self._json(404, {"error": "no such upload"})
            kind = (q.get("kind") or [""])[0]
            name = Path((q.get("name") or [""])[0]).name
            if kind not in KINDS or not name or name.startswith("."):
                return self._json(400, {"error": "bad kind or name"})
            n = int(self.headers.get("Content-Length") or -1)
            if n < 0:
                return self._json(411, {"error": "length required"})
            dest = job["dir"] / kind / name
            dest.parent.mkdir(parents=True, exist_ok=True)
            with open(dest, "wb") as fo:
                left = n
                while left:
                    chunk = self.rfile.read(min(left, 1 << 20))
                    if not chunk:
                        break
                    fo.write(chunk)
                    left -= len(chunk)
            if left:
                dest.unlink()
                return self._json(400, {"error": "upload cut short"})
            return self._json(200, {"ok": True, "bytes": n})

    return H


def serve(port=8765, work: Path = ab.WORK, token=None):
    """Returns (server, url). Caller runs server.serve_forever()."""
    token = token or secrets.token_urlsafe(18)
    jobs = Jobs(Path(work))
    srv = ThreadingHTTPServer(("127.0.0.1", port), make_handler(jobs, token))
    srv.daemon_threads = True
    return srv, f"http://127.0.0.1:{srv.server_address[1]}/", token


def main(argv=None):
    p = argparse.ArgumentParser(prog="add_book serve")
    p.add_argument("--port", type=int, default=8765)
    p.add_argument("--work", type=Path, default=ab.WORK)
    a = p.parse_args(argv)
    ab.be_nice()
    srv, url, _ = serve(a.port, a.work)
    print(f"add_book: open {url}  (Ctrl-C to stop)", file=sys.stderr, flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
