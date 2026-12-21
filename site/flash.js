/* Browser flasher for Vandeta.

   The page asks GitHub for the latest release, downloads that tag's image from
   jsDelivr (release assets themselves send no CORS header, the CDN does),
   verifies it against the asset digest GitHub reports AND the published
   .sha256, then writes it at 0x0 with esptool-js and resets the board.

   One button does the whole thing; the port, baud, erase and file picker are in
   Advanced for troubleshooting. */
const REPO = "Axagt40/Vandeta";
const RELEASES_API = "https://api.github.com/repos/" + REPO + "/releases?per_page=30";
const ESPTOOL_URL = "https://unpkg.com/esptool-js@0.7.0/bundle.js";
const LOCAL_BIN = "firmware/vandeta.bin";
const LOCAL_SHA = "firmware/vandeta.bin.sha256";
const raw = (ref, file) => "https://raw.githubusercontent.com/" + REPO + "/" + ref + "/" + file;

const el = (id) => document.getElementById(id);
const logEl = el("log");
const badge = el("fw-state");
const nameEl = el("version-name");
const tagEl = el("version-tag");
const dateEl = el("version-date");
const sizeEl = el("fw-size");
const shaEl = el("fw-sha");
const expectedEl = el("fw-expected");
const sourceEl = el("fw-source");
const installBtn = el("install-btn");
const refreshBtn = el("refresh-btn");
const connectBtn = el("connect-btn");
const disconnectBtn = el("disconnect-btn");
const eraseBox = el("erase-all");
const baudSelect = el("baud");
const statusEl = el("conn-status");
const chipEl = el("chip");
const progressBar = el("progress");
const progressPct = el("progress-pct");
const progressNote = el("progress-note");
const chOfficialEl = el("ch-official");
const chPreEl = el("ch-prerelease");

// Both channels come from the release list GitHub returns: the newest release
// that is not marked pre-release, and the newest one that is. A channel with no
// release is absent here, and its button is disabled.
let channels = { official: null, prerelease: null };
let channel = "official";
let release = null; // { name, tag, version, size, digest, published, sources, local, prerelease }
let bytes = null; // verified image
let expectedSha = null;
let port = null;
let transport = null;
let loader = null;
let busy = false;

function log(line) {
  if (!logEl) return;
  logEl.textContent += line + "\n";
  const keep = logEl.textContent.split("\n").slice(-500).join("\n");
  logEl.textContent = keep;
  logEl.scrollTop = logEl.scrollHeight;
}

function setStatus(text, kind) {
  statusEl.textContent = text;
  statusEl.className = "status" + (kind ? " " + kind : "");
}

function setBadge(text, cls) {
  badge.textContent = text;
  badge.className = "badge " + (cls || "");
}

function hex(buffer) {
  return Array.from(new Uint8Array(buffer))
    .map((b) => b.toString(16).padStart(2, "0"))
    .join("");
}

async function sha256(bytesIn) {
  return hex(await crypto.subtle.digest("SHA-256", bytesIn));
}

function humanSize(n) {
  if (!n) return "—";
  return (n / 1048576).toFixed(2) + " MB (" + n.toLocaleString() + " bytes)";
}

function updateInstallButton() {
  const label = release
    ? "Install " + (release.local ? release.name : release.version) + (release.prerelease ? " (pre-release)" : "")
    : "Install Vandeta";
  installBtn.textContent = label;
  const ready = Boolean(release && !busy && "serial" in navigator);
  installBtn.disabled = !ready;
  installBtn.setAttribute("aria-disabled", String(!ready));
}

async function readSidecarSha(url) {
  const response = await fetch(url, { cache: "no-store" });
  if (!response.ok) throw new Error("checksum file " + response.status);
  const text = await response.text();
  const token = text.trim().split(/\s+/)[0] || "";
  if (!/^[0-9a-f]{64}$/i.test(token)) throw new Error("checksum file is not a sha256 line");
  return token.toLowerCase();
}

// A release tag snapshots the repository as it was when the tag was made, so a
// tag's copy of the image can lag the release asset. Try the tag, then main,
// then the copy in this site; the digest check decides, not the URL.
async function findSidecarSha(ref, localSha) {
  const candidates = [
    raw(ref, "vandeta.bin.sha256"),
    raw("main", "vandeta.bin.sha256") + "?t=" + Date.now(),
    localSha || LOCAL_SHA,
  ];
  for (const url of candidates) {
    try {
      return await readSidecarSha(url);
    } catch (error) {
      /* try the next one */
    }
  }
  throw new Error("no usable .sha256 found");
}

function versionOf(tag) {
  const match = String(tag || "").match(/\d+(?:\.\d+)*/);
  return match ? match[0] : String(tag || "");
}

// GitHub lists releases newest first, so the first entry of each group is the
// newest one. Drafts and releases without a vandeta.bin asset are skipped.
async function loadReleases() {
  setBadge("checking", "");
  nameEl.textContent = "Checking GitHub…";
  bytes = null;
  shaEl.textContent = "checked when it downloads";
  shaEl.className = "";
  channels = { official: null, prerelease: null };
  renderChannels();
  try {
    const response = await fetch(RELEASES_API + "&t=" + Date.now(), {
      headers: { Accept: "application/vnd.github+json" },
      cache: "no-store",
    });
    if (!response.ok) throw new Error("GitHub API answered " + response.status);
    const list = await response.json();
    const installable = (list || []).filter(
      (r) => !r.draft && (r.assets || []).some((a) => a.name === "vandeta.bin")
    );
    if (!installable.length) throw new Error("no published release carries vandeta.bin");
    channels.official = channelFromRelease(installable.find((r) => !r.prerelease));
    channels.prerelease = channelFromRelease(installable.find((r) => r.prerelease));
    log(
      "channels: official " +
        (channels.official ? channels.official.tag : "none") +
        ", pre-release " +
        (channels.prerelease ? channels.prerelease.tag : "none")
    );
    // The official release is the default: a visitor pressing Install gets the
    // release the site documents, never a preview. A pre-release is opt-in
    // through its own button.
    await selectChannel(channels.official ? "official" : "prerelease", true);
    setStatus(
      release && release.prerelease
        ? "Ready. This is the newest pre-release."
        : "Ready. This is the newest official release.",
      ""
    );
  } catch (error) {
    log("release list: " + (error.message || error) + " — falling back to the copies shipped with this site");
    await loadLocal();
  }
}

function channelFromRelease(data) {
  if (!data) return null;
  const asset = (data.assets || []).find((a) => a.name === "vandeta.bin");
  if (!asset) return null;
  const tag = data.tag_name;
  const pre = Boolean(data.prerelease);
  return {
    name: data.name || tag,
    tag,
    version: versionOf(tag),
    size: asset.size,
    digest: String(asset.digest || "").replace(/^sha256:/, "").toLowerCase(),
    published: data.published_at,
    prerelease: pre,
    sources: [
      // Resolve the image from the release tag at runtime. The bundled copy is
      // only a last-resort mirror (and an offline fallback) so a stale build in
      // this site can never shadow the published asset.
      { url: raw(tag, "vandeta.bin"), label: "release tag " + tag },
      { url: raw("main", "vandeta.bin") + "?t=" + Date.now(), label: "repository main" },
      ...(pre ? [] : [{ url: LOCAL_BIN, label: "bundled with this site (fallback)" }]),
    ],
    local: false,
  };
}

async function selectChannel(name, quiet) {
  const next = channels[name];
  if (!next) return false;
  channel = name;
  release = next;
  bytes = null;
  expectedSha = release.digest || null;
  shaEl.textContent = "checked when it downloads";
  shaEl.className = "";
  const localSha = LOCAL_SHA;
  if (expectedSha) {
    findSidecarSha(release.tag, localSha)
      .then((sidecar) => {
        if (sidecar !== next.digest) {
          log("note: the tag's .sha256 is older than the release asset; using the asset digest");
        }
      })
      .catch(() => {});
  } else {
    try {
      expectedSha = await findSidecarSha(release.tag, localSha);
      log(
        "warning: GitHub reported no asset digest for " + release.tag +
          "; the .sha256 beside the tag is only as current as that commit, so it may name an older build of the tag"
      );
    } catch (error) {
      log("checksum: " + (error.message || error));
    }
  }
  renderRelease();
  if (!quiet) {
    log(
      "channel: " +
        (release.prerelease ? "pre-release" : "official") +
        " — " +
        release.name +
        " (" +
        release.tag +
        "), " +
        humanSize(release.size)
    );
    setStatus(release.prerelease ? "Ready. This is a pre-release." : "Ready. This is the newest official release.", "");
  }
  return true;
}

async function loadLocal() {
  channels = { official: null, prerelease: null };
  // Only the official image is bundled; a pre-release is never offered offline,
  // because no pre-release image ships with the site.
  const bundled = [
    { path: LOCAL_BIN, sha: LOCAL_SHA, name: "Vandeta (bundled copy)", channel: "official" },
  ];
  for (const entry of bundled) {
    try {
      const digest = await readSidecarSha(entry.sha);
      const head = await fetch(entry.path, { method: "HEAD", cache: "no-store" });
      if (!head.ok) throw new Error("image is missing (" + head.status + ")");
      channels[entry.channel] = {
        name: entry.name,
        tag: "bundled",
        version: "bundled",
        size: Number(head.headers.get("content-length")) || 0,
        digest,
        published: "",
        prerelease: entry.channel === "prerelease",
        sources: [{ url: entry.path, label: "bundled with this site" }],
        local: true,
      };
    } catch (error) {
      log("bundled " + entry.channel + ": " + (error.message || error));
    }
  }
  if (!channels.official && !channels.prerelease) {
    release = null;
    setBadge("unavailable", "meta-bad");
    nameEl.textContent = "No image available";
    renderChannels();
    setStatus("No firmware could be loaded. Check the connection and press Check for updates.", "meta-bad");
    return;
  }
  channel = "official";
  release = channels.official;
  expectedSha = release.digest;
  renderRelease();
  setStatus("Offline copy. GitHub could not be reached, so this is the image in this site.", "warn");
}

function renderRelease() {
  nameEl.textContent = release.name;
  tagEl.textContent = release.tag;
  dateEl.textContent = release.published ? release.published.slice(0, 10) : "—";
  sizeEl.textContent = humanSize(release.size);
  expectedEl.textContent = expectedSha || "checking…";
  sourceEl.textContent = release.local ? "bundled with this site" : "GitHub release " + release.tag;
  if (release.local) setBadge("offline copy", "meta-bad");
  else if (release.prerelease) setBadge("pre-release", "meta-warn");
  else setBadge("official release", "meta-ok");
  renderChannels();
  updateInstallButton();
}

// Both buttons are always on the page, so the layout never shifts under the
// cursor. A channel with no release is greyed out instead of removed, and the
// pre-release button then carries no version - there is none to name. The
// official button is disabled only if GitHub and the bundled copy both failed.
function renderChannels() {
  const label = (entry, name) =>
    entry ? name + " " + (entry.local ? "(bundled)" : entry.version) : name + " — none";
  if (chOfficialEl) {
    chOfficialEl.textContent = label(channels.official, "Official");
    chOfficialEl.disabled = !channels.official;
    chOfficialEl.setAttribute("aria-pressed", String(channel === "official"));
    chOfficialEl.classList.toggle("btn-primary", channel === "official" && Boolean(channels.official));
    chOfficialEl.classList.toggle("btn-ghost", !(channel === "official" && Boolean(channels.official)));
  }
  if (chPreEl) {
    // Greyed out with a bare label while no pre-release is published: no
    // version number is shown for a build that does not exist.
    chPreEl.textContent = channels.prerelease
      ? "Pre-release " + (channels.prerelease.local ? "(bundled)" : channels.prerelease.version)
      : "Pre-release";
    chPreEl.disabled = !channels.prerelease;
    chPreEl.setAttribute("aria-pressed", String(channel === "prerelease"));
    chPreEl.classList.toggle("btn-primary", channel === "prerelease" && Boolean(channels.prerelease));
    chPreEl.classList.toggle("btn-ghost", !(channel === "prerelease" && Boolean(channels.prerelease)));
  }
}

// A candidate that is not even the right length cannot be the release, so it is
// dropped on a HEAD instead of after a full download. Unknown length (no CORS
// header, HEAD refused) just means the bytes are fetched and hashed instead.
async function sourceLength(url) {
  try {
    const response = await fetch(url, { method: "HEAD", cache: "no-store" });
    if (!response.ok) return null;
    const length = Number(response.headers.get("content-length"));
    return Number.isFinite(length) && length > 0 ? length : null;
  } catch (error) {
    return null;
  }
}

async function downloadAndVerify() {
  if (!release) throw new Error("no release loaded");
  let lastActual = null;
  for (const source of release.sources) {
    try {
      if (release.size) {
        const length = await sourceLength(source.url);
        if (length && length !== release.size) {
          log("skipped " + source.label + ": " + length + " bytes, release says " + release.size);
          continue;
        }
      }
      setStatus("Downloading " + release.name + " from " + source.label + "…", "");
      progressNote.textContent = "downloading";
      const response = await fetch(source.url, { cache: "no-store" });
      if (!response.ok) throw new Error("HTTP " + response.status);
      const buffer = new Uint8Array(await response.arrayBuffer());
      progressNote.textContent = "verifying";
      const digest = await sha256(buffer);
      shaEl.textContent = digest;
      lastActual = digest;
      log("downloaded " + humanSize(buffer.length) + " from " + source.label + ", sha256 " + digest);
      if (digest !== expectedSha) {
        log(
          "skipped " + source.label + ": hash mismatch - expected " + (expectedSha || "unknown") +
            ", actual " + digest
        );
        continue;
      }
      if (release.size && buffer.length !== release.size) {
        log("skipped " + source.label + ": " + buffer.length + " bytes, release says " + release.size);
        continue;
      }
      bytes = buffer;
      shaEl.className = "meta-ok";
      sourceEl.textContent = source.label;
      log("verified and ready to write");
      return bytes;
    } catch (error) {
      log("source " + source.label + ": " + (error.message || error));
    }
  }
  shaEl.className = "meta-bad";
  const wanted = expectedSha || "unknown";
  const actual = lastActual || "none downloaded";
  throw new Error(
    "no copy of " + release.tag + " matched its published hash: expected " + wanted +
      ", actual " + actual +
      " — the mirrored copies (release tag, main, bundled) are a different build, so the site's image needs refreshing"
  );
}

async function loadEsptool() {
  const module = await import(ESPTOOL_URL);
  if (!module.ESPLoader || !module.Transport) throw new Error("esptool-js exports are missing");
  return module;
}

function terminal() {
  let pending = "";
  return {
    clean() {},
    writeLine(data) {
      if (data) log(data);
    },
    write(data) {
      pending += String(data);
      const parts = pending.split("\n");
      pending = parts.pop();
      parts.forEach((line) => log(line));
    },
  };
}

async function connect() {
  if (!("serial" in navigator)) {
    throw new Error("this browser has no Web Serial API; use Chrome or Edge 89+ on desktop");
  }
  setStatus("Choose the board's serial port…", "");
  let selected;
  try {
    selected = await navigator.serial.requestPort({ filters: [{ usbVendorId: 0x303a }] });
  } catch (error) {
    if (error && error.name === "NotFoundError") {
      log("no Espressif device in the filtered list; showing every serial port");
      selected = await navigator.serial.requestPort();
    } else {
      throw error;
    }
  }

  const info = selected.getInfo ? selected.getInfo() : {};
  log(
    "port: vendor " + (info.usbVendorId !== undefined ? "0x" + info.usbVendorId.toString(16) : "?") +
      ", product " + (info.usbProductId !== undefined ? "0x" + info.usbProductId.toString(16) : "?")
  );
  if (info.usbProductId === 0x0002) {
    throw new Error("the board is in USB Mass Storage mode (303a:0002); leave that mode on the device");
  }
  if (info.usbVendorId !== undefined && info.usbVendorId !== 0x303a) {
    throw new Error("that is not an Espressif board (expected vendor 303a)");
  }

  const module = await loadEsptool();
  const baud = Number(baudSelect.value) || 115200;
  port = selected;
  transport = new module.Transport(port, false);
  loader = new module.ESPLoader({ transport, baudrate: baud, terminal: terminal() });
  log("connecting at " + baud + " baud…");
  const chip = await loader.main();
  chipEl.textContent = chip;
  log("connected: " + chip);
  if (!/ESP32-S3/i.test(chip)) {
    throw new Error("this image is for the ESP32-S3; the connected chip is " + chip);
  }
  setStatus("Connected. Starting the write.", "meta-ok");
  disconnectBtn.disabled = false;
  return chip;
}

async function teardown() {
  try {
    if (transport) await transport.disconnect();
  } catch (error) {
    /* port may already be gone */
  }
  transport = null;
  loader = null;
  port = null;
  chipEl.textContent = "—";
  disconnectBtn.disabled = true;
}

async function writeImage() {
  if (!loader || !bytes) throw new Error("nothing to write");
  progressBar.style.width = "0%";
  progressPct.textContent = "0%";
  progressNote.textContent = "writing at 0x0";
  setStatus("Flashing. Do not unplug the cable.", "");
  await loader.writeFlash({
    fileArray: [{ data: bytes, address: 0x0 }],
    flashMode: "keep",
    flashFreq: "keep",
    flashSize: "keep",
    eraseAll: eraseBox.checked,
    compress: true,
    reportProgress: (index, written, total) => {
      const pct = total > 0 ? Math.floor((written / total) * 100) : 0;
      progressBar.style.width = pct + "%";
      progressPct.textContent = pct + "%";
      progressNote.textContent = humanSize(written) + " of " + humanSize(total);
    },
  });
  progressBar.style.width = "100%";
  progressPct.textContent = "100%";
  progressNote.textContent = "done";
  log("flash complete");
  setStatus("Flashed. Resetting the board.", "meta-ok");
  try {
    await loader.after("hard_reset");
  } catch (error) {
    log("reset: " + (error.message || error));
  }
  await teardown();
  setStatus("Done — the board is booting " + release.name + ".", "meta-ok");
}

async function install() {
  if (busy || !release) return;
  busy = true;
  installBtn.disabled = true;
  connectBtn.disabled = true;
  refreshBtn.disabled = true;
  try {
    if (!bytes) await downloadAndVerify();
    if (!loader) await connect();
    await writeImage();
  } catch (error) {
    log("install failed: " + (error.message || error));
    setStatus(String(error.message || error), "meta-bad");
    progressNote.textContent = "stopped";
    await teardown();
  } finally {
    busy = false;
    connectBtn.disabled = false;
    refreshBtn.disabled = false;
    updateInstallButton();
  }
}

async function connectOnly() {
  try {
    await connect();
  } catch (error) {
    log("connect failed: " + (error.message || error));
    setStatus(String(error.message || error), "meta-bad");
    await teardown();
  }
}

async function disconnectOnly() {
  log("disconnected");
  setStatus("Disconnected.");
  await teardown();
}

el("file").addEventListener("change", async (event) => {
  const file = event.target.files && event.target.files[0];
  if (!file) return;
  try {
    const buffer = new Uint8Array(await file.arrayBuffer());
    const digest = await sha256(buffer);
    shaEl.textContent = digest;
    if (!expectedSha) throw new Error("no published hash to compare against; press Check for updates first");
    if (digest !== expectedSha) {
      bytes = null;
      shaEl.className = "meta-bad";
      throw new Error("that file is not " + release.name + " (hash does not match)");
    }
    bytes = buffer;
    shaEl.className = "meta-ok";
    setStatus("Using " + file.name + " — hash verified.", "meta-ok");
    log("using local file " + file.name + " (" + humanSize(buffer.length) + ")");
  } catch (error) {
    bytes = null;
    log("file refused: " + (error.message || error));
    setStatus("File refused: " + (error.message || error), "meta-bad");
  }
});

installBtn.addEventListener("click", install);
refreshBtn.addEventListener("click", loadReleases);
if (chOfficialEl) chOfficialEl.addEventListener("click", () => selectChannel("official"));
if (chPreEl) chPreEl.addEventListener("click", () => selectChannel("prerelease"));
connectBtn.addEventListener("click", connectOnly);
disconnectBtn.addEventListener("click", disconnectOnly);

if (!("serial" in navigator)) {
  setStatus("Web Serial is unavailable. Open this page in desktop Chrome or Edge 89+ over https or localhost.", "meta-bad");
}
log("Ready. Install downloads the selected release, checks its SHA-256, writes it at 0x0 and resets the board.");
loadReleases();


// ---------- Christmas snowfall on the flasher page ----------
function initSnowfall() {
  const canvas = el("snowfall");
  if (!canvas || !canvas.getContext) return;
  if (window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches) return;
  const ctx = canvas.getContext("2d");
  let flakes = [];
  let width = 0;
  let height = 0;
  let running = true;

  function resize() {
    width = window.innerWidth;
    height = window.innerHeight;
    const dpr = Math.min(window.devicePixelRatio || 1, 2);
    canvas.width = Math.floor(width * dpr);
    canvas.height = Math.floor(height * dpr);
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    const count = Math.max(38, Math.min(120, Math.round((width * height) / 15000)));
    while (flakes.length < count) {
      flakes.push({
        x: Math.random() * width,
        y: Math.random() * height,
        r: 1 + Math.random() * 2.6,
        vy: 0.45 + Math.random() * 1.35,
        vx: -0.35 + Math.random() * 0.7,
        phase: Math.random() * Math.PI * 2,
        sway: 0.35 + Math.random() * 0.85,
        a: 0.45 + Math.random() * 0.45,
      });
    }
    flakes.length = count;
  }

  function frame(now) {
    if (!running) return;
    ctx.clearRect(0, 0, width, height);
    for (const f of flakes) {
      const drift = Math.sin(now / 1500 + f.phase) * f.sway * 0.35;
      f.x += f.vx + drift;
      f.y += f.vy;
      if (f.y - f.r > height) {
        f.y = -f.r * 2;
        f.x = Math.random() * width;
      }
      if (f.x < -8) f.x = width + 6;
      if (f.x > width + 8) f.x = -6;
      ctx.beginPath();
      ctx.fillStyle = "rgba(244, 249, 255, " + f.a.toFixed(2) + ")";
      ctx.arc(f.x, f.y, f.r, 0, Math.PI * 2);
      ctx.fill();
    }
    window.requestAnimationFrame(frame);
  }

  resize();
  window.addEventListener("resize", resize, { passive: true });
  document.addEventListener("visibilitychange", () => {
    if (document.hidden) {
      running = false;
    } else if (!running) {
      running = true;
      window.requestAnimationFrame(frame);
    }
  });
  window.requestAnimationFrame(frame);
}

initSnowfall();
