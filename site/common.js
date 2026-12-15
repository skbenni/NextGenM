// Shared by the pages: the account server API, the GitHub releases, a tiny
// Markdown renderer for release notes.
"use strict";
const NGM = window.NGM;

function esc(s) {
  return String(s ?? "").replace(/[&<>"']/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c]);
}

async function api(path, { method = "GET", body, token } = {}) {
  if (!NGM.api) throw new Error("The account server isn't set up yet.");
  const headers = { "Content-Type": "application/json" };
  if (token) headers.Authorization = "Bearer " + token;
  let res;
  try {
    res = await fetch(NGM.api.replace(/\/$/, "") + path, { method, headers, body: body ? JSON.stringify(body) : undefined });
  } catch {
    throw new Error("The account server can't be reached. Try again in a minute.");
  }
  const data = await res.json().catch(() => ({}));
  if (!res.ok) throw Object.assign(new Error(data.error || "Request failed (" + res.status + ")"), { status: res.status });
  return data;
}

// key = PBKDF2-HMAC-SHA256(password, "NextGenM central" ‖ lower-case name, 20000, 32 bytes),
// exactly as the console does, so one password works everywhere. The password never leaves the browser.
async function accountKey(name, password) {
  const enc = new TextEncoder();
  const salt = new Uint8Array([...enc.encode("NextGenM central"), ...enc.encode(name.toLowerCase())]);
  const base = await crypto.subtle.importKey("raw", enc.encode(password), "PBKDF2", false, ["deriveBits"]);
  const bits = await crypto.subtle.deriveBits({ name: "PBKDF2", hash: "SHA-256", salt, iterations: 20000 }, base, 256);
  return [...new Uint8Array(bits)].map((b) => b.toString(16).padStart(2, "0")).join("");
}

// Markdown subset used in CHANGELOG.md: headings, bullet lists, paragraphs, **bold**, `code`, [links](url).
function md(text) {
  const inline = (s) =>
    esc(s)
      .replace(/`([^`]+)`/g, "<code>$1</code>")
      .replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>")
      .replace(/\[([^\]]+)\]\((https?:\/\/[^)\s]+)\)/g, '<a href="$2">$1</a>');
  let out = "", list = false, code = false;
  for (const raw of String(text || "").split(/\r?\n/)) {
    const line = raw.trimEnd();
    if (line.startsWith("```")) {
      if (list) { out += "</ul>"; list = false; }
      out += code ? "</code></pre>" : "<pre><code>";
      code = !code;
      continue;
    }
    if (code) { out += esc(line) + "\n"; continue; }
    const li = line.match(/^\s*[-*] (.*)/);
    if (li) { if (!list) { out += "<ul>"; list = true; } out += "<li>" + inline(li[1]) + "</li>"; continue; }
    if (list && !line) { out += "</ul>"; list = false; continue; }
    if (list && /^\s+\S/.test(line)) { out = out.replace(/<\/li>$/, " " + inline(line.trim()) + "</li>"); continue; }
    if (list) { out += "</ul>"; list = false; }
    const h = line.match(/^(#{1,4}) (.*)/);
    if (h) out += "<h4>" + inline(h[2]) + "</h4>";
    else if (line) out += "<p>" + inline(line) + "</p>";
  }
  if (list) out += "</ul>";
  if (code) out += "</code></pre>";
  return out;
}

async function releases() {
  const res = await fetch("https://api.github.com/repos/" + NGM.repo + "/releases?per_page=20");
  if (!res.ok) throw new Error("GitHub didn't answer (" + res.status + "). The releases are also on github.com/" + NGM.repo + "/releases.");
  return (await res.json()).filter((r) => !r.draft);
}

function size(bytes) {
  return bytes > 1048576 ? (bytes / 1048576).toFixed(1) + " MB" : Math.max(1, Math.round(bytes / 1024)) + " KB";
}
