function $(s) {
  return document.querySelector(s);
}
const IS_DEV = window.location.host === "127.0.0.1:8080";
const T = {
  master: $("#t"),
  fileRow: function () {
    const tmp = document.createElement("template");
    tmp.innerHTML =
      this.master.content.querySelector("table tr.file-row").outerHTML;
    return tmp.content;
  },
  pathRow: function () {
    const tmp = document.createElement("template");
    tmp.innerHTML =
      this.master.content.querySelector("table tr.path-row").outerHTML;
    return tmp.content;
  },
  uploadLoading: function () {
    const tmp = document.createElement("template");
    tmp.innerHTML =
      this.master.content.querySelector(".upload-loading").outerHTML;
    return tmp.content;
  },
};

const EXECUTABLE = {
  ir: "ir tx_from_file",
  sub: "subghz tx_from_file",
  js: "js run_from_file",
  bjs: "js run_from_file",
  txt: "badusb run_from_file",
  mp3: "play",
  wav: "play",
};

const Dialog = {
  _bg: function (show) {
    let bg = $(".dialog-background");
    let dialogs = document.querySelectorAll(".dialog");
    dialogs.forEach((dialog) => {
      if (!dialog.classList.contains("hidden")) dialog.classList.add("hidden");
    });
    if (show) {
      bg.classList.remove("hidden");
    } else {
      bg.classList.add("hidden");
    }
  },
  show: function (dialogName) {
    this._bg(true);
    let dialog = $(".dialog." + dialogName);
    dialog.classList.remove("hidden");
  },
  hide: function () {
    this._bg(false);
    this.loading.hide();

    if (currentDrive && currentPath) {
      updateURL(currentDrive, currentPath, null);
    }
  },
  loading: {
    show: function (message) {
      $(".loading-area").classList.remove("hidden");
      $(".loading-area .text").textContent = message || "Loading...";
    },
    hide: function () {
      $(".loading-area").classList.add("hidden");
    },
  },
  showOneInput: function (name, inputVal, data) {
    const dbForm = {
      renameFolder: {
        title: "Rename Folder: " + inputVal,
        label: `New Folder Name:`,
        action: "Rename",
      },
      renameFile: {
        title: "Rename File: " + inputVal,
        label: `New File Name:`,
        action: "Rename",
      },
      createFolder: {
        title: "Create Folder",
        label: `Folder Name:`,
        action: "Create Folder",
      },
      createFile: {
        title: "Create File",
        label: `File Name:`,
        action: "Create File",
      },
      serial: {
        title: "Serial Command",
        label: `Command:`,
        action: "Run",
      },
    };

    let config = dbForm[name];
    if (!config) {
      alert("Invalid dialog name: " + name);
      console.error("Dialog.showOneInput: Invalid dialog name", name);
      return;
    }

    let dialog = $(".dialog.oinput");
    dialog.setAttribute("data-cache", data);
    dialog.querySelector(".oinput-title").textContent = config.title;
    dialog.querySelector(".oinput-label").textContent = config.label;
    dialog.querySelector("#oinput-input").value = inputVal;
    dialog.querySelector(".act-save-oinput-file").textContent = config.action;
    this.show("oinput");
    dialog.querySelector("#oinput-input").select();
    return dialog;
  },
};

function handleAuthError() {
  if (
    confirm(
      "Session expired or unauthorized. Would you like to go to the login page?",
    )
  ) {
    window.location.href = "/";
  } else {
    Dialog.loading.hide();
  }
}

async function requestGet(url, data) {
  return new Promise((resolve, reject) => {
    let req = new XMLHttpRequest();
    let realUrl = url;
    if (IS_DEV) realUrl = "/bruce" + url;
    if (data) {
      let urlParams = new URLSearchParams(data);
      realUrl += "?" + urlParams.toString();
    }
    req.open("GET", realUrl, true);
    req.onload = () => {
      if (req.status >= 200 && req.status < 300) {
        resolve(req.responseText);
      } else if (req.status === 401) {
        handleAuthError();
        reject(new Error(`Unauthorized access (401)`));
      } else {
        reject(new Error(`Request failed with status ${req.status}`));
      }
    };
    req.onerror = () => {
      reject(new Error("Network error"));
    };
    req.send();
  });
}

  async function requestPost(url, data, timeoutMs = 4000) {
  return new Promise((resolve, reject) => {
    // Form-urlencoded, not multipart: the firmware's POST handlers read
    // urlencoded args, and a multipart body made every text POST (/cm, /edit,
    // /rename) come back as "missing required arg" or "command failed" - the
    // Serial Command box and the Navigator pad did nothing on the phone.
    let fd = new URLSearchParams();
    for (let key in data) {
      if (data.hasOwnProperty(key)) fd.append(key, data[key]);
    }

    let realUrl = url;
    if (IS_DEV) realUrl = "/bruce" + url;
    let req = new XMLHttpRequest();
    req.open("POST", realUrl, true);
    req.setRequestHeader("Content-Type", "application/x-www-form-urlencoded");
    // A request the device never answers must not stay pending: runNavigation()
    // holds SCREEN_NAVIGATING off while it waits, so one lost /cm left the pad
    // dead for the rest of the session (the "stops navigating after two
    // presses" report). Time it out and let the caller decide.
    req.timeout = timeoutMs;
    req.ontimeout = () => reject(new Error("Timeout"));
    req.onload = () => {
      if (req.status >= 200 && req.status < 300) {
        resolve(req.responseText);
      } else if (req.status === 401) {
        handleAuthError();
        reject(new Error(`Unauthorized access (401)`));
      } else if (req.status === 503) {
        // The device's nav queue (depth 8) is full: this tap was not taken.
        const busy = new Error("Busy");
        busy.busy = true;
        reject(busy);
      } else {
        reject(new Error(`Request failed with status ${req.status}`));
      }
    };
    req.onerror = () => reject(new Error("Network error"));
    req.send(fd.toString());
  });
}

function stringToId(str) {
  let hash = 0,
    i,
    chr;
  if (str.length === 0) return hash.toString();
  for (i = 0; i < str.length; i++) {
    chr = str.charCodeAt(i);
    hash = (hash << 5) - hash + chr;
    hash |= 0; // Convert to 32bit integer
  }
  return "id_" + Math.abs(hash);
}

const _queueUpload = [];
let _runningUpload = false;
function appendFileToQueue(files) {
  Dialog.show("upload");
  let d = $(".dialog.upload");
  for (let i = 0; i < files.length; i++) {
    let file = files[i];
    let filename = file.webkitRelativePath || file.name;
    let fileId = stringToId(filename);
    let progressBar = T.uploadLoading();
    progressBar.querySelector(".upload-name").textContent = filename;
    progressBar
      .querySelector(".upload-loading .bar")
      .setAttribute("id", fileId);

    d.querySelector(".dialog-body").appendChild(progressBar);
  }
}
async function appendDroppedFiles(entry) {
  return new Promise((resolve, reject) => {
    if (entry.isFile) {
      entry.file((file) => {
        let fileWithPath = new File([file], entry.fullPath.substring(1), {
          type: file.type,
        });
        appendFileToQueue([fileWithPath]);
        _queueUpload.push(fileWithPath);
        resolve();
      });
    } else if (entry.isDirectory) {
      let proms = [];
      let reader = entry.createReader();
      reader.readEntries((entries) => {
        for (let e of entries) proms.push(appendDroppedFiles(e));
      });

      Promise.all(proms).then(resolve);
    }
  });
}
async function uploadFile() {
  if (_queueUpload.length === 0) {
    _runningUpload = false;
    $(".dialog.upload .dialog-body").innerHTML = "";
    fetchSystemInfo();
    fetchFiles(currentDrive, currentPath);
    Dialog.hide();
    return;
  }

  return new Promise((resolve, reject) => {
    _runningUpload = true;
    let file = _queueUpload.shift();
    let fd = new FormData();
    let filename = file.webkitRelativePath || file.name;
    let fileId = stringToId(filename);
    fd.append("file", file, filename);
    fd.append("folder", currentPath);
    fd.append("fs", currentDrive);

    let realUrl = `/upload`;
    if (IS_DEV) realUrl = "/bruce" + realUrl;
    let req = new XMLHttpRequest();
    req.upload.onprogress = (e) => {
      if (e.lengthComputable) {
        var percent = (e.loaded / e.total) * 100;
        $("#" + fileId).style.width = Math.round(percent) + "%";
      }
    };
    req.onload = () => {
      uploadFile();
      if (req.status >= 200 && req.status < 300) {
        resolve(req.responseText);
      } else {
        reject();
      }
    };
    req.onabort = () => reject();
    req.onerror = () => reject();
    req.open("POST", realUrl, true);
    req.send(fd);
  });
}

async function runCommand(cmd) {
  Dialog.loading.show("Running command...");
  try {
    await requestPost("/cm", { cmnd: cmd });
  } catch (error) {
    alert("Failed to run command: " + error.message);
  } finally {
    Dialog.loading.hide();
  }
}

function getSerialCommand(fileName) {
  let extension = fileName.split(".");
  if (extension.length > 1) {
    extension = extension[extension.length - 1].toLowerCase();
    return EXECUTABLE[extension];
  }

  return undefined;
}

function calcHash(str) {
  let hash = 5381;
  str = str.replace(/\r\n/g, "\n").replace(/\r/g, "\n");
  for (let i = 0; i < str.length; i++) {
    hash = ((hash << 5) + hash) ^ str.charCodeAt(i); // djb2 xor variant
    hash = hash >>> 0; // force unsigned 32-bit
  }

  return hash.toString(16).padStart(8, "0");
}

// Line numbers functionality
function updateLineNumbers() {
  const textarea = $(".dialog.editor .file-content");
  const lineNumbers = $(".dialog.editor .line-numbers");

  if (!textarea || !lineNumbers) return;

  const lines = textarea.value.split("\n");
  const lineCount = lines.length;

  // Generate line numbers
  let lineNumbersHTML = "";
  for (let i = 1; i <= lineCount; i++) {
    lineNumbersHTML += i + "\n";
  }

  lineNumbers.textContent = lineNumbersHTML;
}

function syncScrolling() {
  const textarea = $(".dialog.editor .file-content");
  const lineNumbers = $(".dialog.editor .line-numbers");

  if (!textarea || !lineNumbers) return;

  lineNumbers.scrollTop = textarea.scrollTop;
}

function renderFileRow(fileList) {
  $("table.explorer tbody").innerHTML = "";
  fileList
    .split("\n")
    .sort((a, b) => {
      let [aFirst, ...aRest] = a.split(":");
      let [bFirst, ...bRest] = b.split(":");

      if (aFirst !== bFirst) {
        return bFirst.localeCompare(aFirst);
      }

      let aRestStr = aRest.join(":").toLowerCase();
      let bRestStr = bRest.join(":").toLowerCase();
      return aRestStr.localeCompare(bRestStr);
    })
    .forEach((line) => {
      let e;
      let [type, name, size] = line.split(":");
      if (size === undefined) return;
      let dPath = (
        (currentPath.endsWith("/") ? currentPath : currentPath + "/") + name
      ).replace(/\/\//g, "/");
      if (type === "pa") {
        if (dPath === "/") return;
        e = T.pathRow();
        let preFolder = currentPath.substring(0, currentPath.lastIndexOf("/"));
        if (preFolder === "") preFolder = "/";
        e.querySelector(".path-row").setAttribute("data-path", preFolder);
        e.querySelector(".path-row td").classList.add("act-browse");
      } else if (type === "Fi") {
        e = T.fileRow();
        e.querySelector(".file-row").setAttribute("data-file", dPath);
        e.querySelector(".act-rename").setAttribute(
          "data-action",
          "renameFile",
        );
        e.querySelector(".col-name").classList.add("act-edit-file");
        e.querySelector(".col-name").textContent = name;
        e.querySelector(".col-name").setAttribute("title", name);
        e.querySelector(".col-size").textContent = size;
        e.querySelector(".col-action").classList.add("type-file");

        let downloadUrl = `/file?fs=${currentDrive}&name=${encodeURIComponent(dPath)}&action=download`;
        if (IS_DEV) downloadUrl = "/bruce" + downloadUrl;
        e.querySelector(".act-download").setAttribute("download", name);
        e.querySelector(".act-download").setAttribute("href", downloadUrl);

        let serialCmd = getSerialCommand(name);
        if (serialCmd) {
          e.querySelector(".act-play").setAttribute(
            "data-cmd",
            serialCmd + ' "' + dPath + '"',
          );
          e.querySelector(".col-action").classList.add("executable");
        }
      } else if (type === "Fo") {
        e = T.fileRow();
        e.querySelector(".col-name").classList.add("act-browse");
        e.querySelector(".file-row").setAttribute("data-path", dPath);
        e.querySelector(".act-rename").setAttribute(
          "data-action",
          "renameFolder",
        );
        e.querySelector(".col-name").textContent = name;
        e.querySelector(".col-name").setAttribute("title", name);
        e.querySelector(".col-action").classList.add("type-folder");
      }
      $("table.explorer tbody").appendChild(e);
    });
}

let sdCardAvailable = false;
let currentDrive;
let currentPath;
const btnRefreshFolder = $("#refresh-folder");

// URL state management
function updateURL(drive, path, editFile = null) {
  const params = new URLSearchParams();
  if (drive) params.set("drive", drive);
  if (path && path !== "/") params.set("path", path);
  if (editFile) params.set("edit", editFile);

  const newURL =
    window.location.pathname +
    (params.toString() ? "?" + params.toString() : "");
  window.history.replaceState({ drive, path, editFile }, "", newURL);
}

function getURLParams() {
  const params = new URLSearchParams(window.location.search);
  return {
    drive: params.get("drive"),
    path: params.get("path") || "/",
    editFile: params.get("edit"),
  };
}

async function fetchFiles(drive, path) {
  btnRefreshFolder.classList.add("reloading");
  $("table.explorer tbody").innerHTML =
    '<tr><td colspan="3" style="text-align:center">Loading...</td></tr>';
  currentDrive = drive;
  currentPath = path;

  // Update URL state (preserving edit file if still valid)
  const urlParams = getURLParams();
  updateURL(drive, path, urlParams.editFile);

  $(`.act-browse.active`)?.classList.remove("active");
  $(`.act-browse[data-drive='${drive}']`).classList.add("active");
  $(".current-path").textContent = drive + ":/" + path;
  let req = await requestGet("/listfiles", {
    fs: drive,
    folder: path,
  });
  renderFileRow(req);
  btnRefreshFolder.classList.remove("reloading");
}

async function fetchSystemInfo() {
  Dialog.loading.show("Fetching system info...");
  let req = await requestGet("/systeminfo");
  let info = JSON.parse(req);
  $(".vandeta-version").textContent = info.BRUCE_VERSION;
  $(".free-space .free-sd span").innerHTML =
    `${info.SD.used} / ${info.SD.total}`;
  $(".free-space .free-fs span").innerHTML =
    `${info.LittleFS.used} / ${info.LittleFS.total}`;
  sdCardAvailable = info.SD.total != "0 B";
  Dialog.loading.hide();
}

async function saveEditorFile(runFile = false) {
  Dialog.loading.show("Saving...");
  let editor = $(".dialog.editor .file-content");
  let filename = $(".dialog.editor .editor-file-name").textContent.trim();
  if (isModified(editor)) {
    $(".act-save-edit-file").disabled = true;
    editor.setAttribute("data-hash", calcHash(editor.value));
    await requestPost("/edit", {
      fs: currentDrive,
      name: filename,
      content: editor.value,
    });
  }

  if (runFile) {
    let serial = getSerialCommand(filename);
    if (serial !== undefined) {
      await runCommand(serial + ' "' + filename + '"');
    }
  }
  Dialog.loading.hide();
}

function isModified(target) {
  let oldHash = target.getAttribute("data-hash");
  let newHash = calcHash(target.value);
  return oldHash !== newHash;
}

async function openNavigator() {
  Dialog.show("navigator");
  // The canvas may still hold a screen from an earlier session (or from
  // before the board restarted), so start from the whole log.
  resyncScreen();
  await reloadScreen();
  autoReloadScreen();
}

let SCREEN_NAVIGATING = false;
async function runNavigation(direction) {
  if (SCREEN_NAVIGATING) return;
  SCREEN_NAVIGATING = true;
  try {
    // The loading screen overwrites the canvas, so a delta would only patch it
    // and leave the spinner on top of the new page.
    resyncScreen();
    drawCanvasLoading();
    // Each arrow sends its own key. Collapsing Up/Down onto Prev/Next made the
    // pad move the highlight left/right when the arrow pointed up/down, which
    // is the "scrambled controls" report: the launcher grid reads UpPress and
    // DownPress as well as Prev/Next (display.cpp), so an honest arrow is both
    // correct there and correct on pages that distinguish the axes.
    const language = {
      up: "nav up",
      down: "nav down",
      left: "nav prev",
      right: "nav next",
      prev: "nav prev",
      next: "nav next",
      nextpage: "nav nextpage",
      prevpage: "nav prevpage",
      sel: "nav sel",
      esc: "nav esc",
      hold: "nav hold",
    };
    const cmd = language[direction.toLowerCase()] || "nav " + direction.toLowerCase();
    // A full nav queue answers 503 without taking the key: retry it once
    // instead of dropping the tap (and instead of a modal alert over the
    // mirror). Any other failure keeps the last frame and logs, so the pad
    // never becomes a dead control.
    try {
      await requestPost("/cm", { cmnd: cmd });
    } catch (error) {
      if (!error.busy) throw error;
      await new Promise((r) => setTimeout(r, 150));
      await requestPost("/cm", { cmnd: cmd });
    }
    // The device queues the key, so its reply arrives before the repaint.
    // A tap paints in well under 100 ms; the long press needs the hold first.
    const settle = direction.toLowerCase() === "hold" ? 950 : 90;
    await new Promise((r) => setTimeout(r, settle));
    await reloadScreen();
  } catch (error) {
    if (!SCREEN_RELOAD_FAILED) {
      SCREEN_RELOAD_FAILED = true;
      console.error("Failed to run command:", error);
    }
  } finally {
    SCREEN_NAVIGATING = false;
  }
}

const btnForceReload = $("#force-reload");

// Mirror rate under the canvas: frames per second, bytes per frame and KB/s,
// updated at most twice a second so the footer cannot become traffic itself.
// A frame is only counted once it arrived and rendered - a failed poll or a
// 503 is not a frame.
const navigatorStats = $("#navigator-stats");
const STATS = { frames: 0, bytes: 0, windowStart: 0 };
function resetFrameStats() {
  STATS.frames = 0;
  STATS.bytes = 0;
  STATS.windowStart = 0;
  if (navigatorStats) navigatorStats.textContent = "—";
}
function noteFrame(bytes) {
  if (!navigatorStats) return;
  const now = typeof performance !== "undefined" && performance.now ? performance.now() : Date.now();
  if (!STATS.windowStart) STATS.windowStart = now;
  STATS.frames += 1;
  STATS.bytes += bytes;
  const elapsed = now - STATS.windowStart;
  if (elapsed < 500) return;
  const fps = (STATS.frames * 1000) / elapsed;
  const perFrame = STATS.bytes / STATS.frames;
  const kbPerSec = (STATS.bytes * 1000) / elapsed / 1024;
  navigatorStats.textContent =
    fps.toFixed(2) + " fps \u00b7 " + Math.round(perFrame) + " B/frame \u00b7 " + kbPerSec.toFixed(1) + " KB/s";
  STATS.frames = 0;
  STATS.bytes = 0;
  STATS.windowStart = now;
}

// The mirror endpoint: the whole draw log, not a delta. The delta form
// (since/epoch) can be answered with a frame that starts after the screen was
// cleared, and the canvas then keeps the previous frame's thin border and
// separator lines missing - the "little lines missing from the T-Embed menu"
// report from the phone. A full log is ~3.5 KB and the navigator polls every
// 2 s, so replaying all of it is worth never patching a stale canvas.
function screenUrl() {
  return (IS_DEV ? "/bruce" : "") + "/getscreen";
}

let SCREEN_RELOAD = false;
let SCREEN_RELOAD_FAILED = false;
let SCREEN_RELOAD_P = null;
async function reloadScreen() {
  // Wait for a reload already in flight instead of dropping this one: the
  // navigator reloaded after a tap while a 2 s poll was still reading, and the
  // tap's new frame never came.
  if (SCREEN_RELOAD_P) return SCREEN_RELOAD_P;
  SCREEN_RELOAD = true;
  btnForceReload.classList.add("reloading");
  SCREEN_RELOAD_P = (async () => {
    // A device that stops answering mid-frame (the async server is also
    // drawing) used to leave this fetch pending forever: SCREEN_RELOAD stayed
    // true and every later reload returned early, so the mirror froze and the
    // pad looked dead. 5 s is well over a full frame's round trip.
    const ac = typeof AbortController !== "undefined" ? new AbortController() : null;
    const abortTimer = ac ? setTimeout(() => ac.abort(), 5000) : null;
    try {
      let binResponse = await fetch(screenUrl(), ac ? { signal: ac.signal } : undefined);
      // 503 is the board saying "a frame does not fit right now", not a broken
      // link: one short retry recovers it while the next poll is 2 s away.
      if (binResponse.status === 503) {
        await new Promise((r) => setTimeout(r, 250));
        binResponse = await fetch(screenUrl(), ac ? { signal: ac.signal } : undefined);
      }
      if (!binResponse.ok) throw new Error(`HTTP ${binResponse.status}`);
      let arrayBuffer = await binResponse.arrayBuffer();
      let screenData = new Uint8Array(arrayBuffer);
      await renderTFT(screenData);
      noteFrame(arrayBuffer.byteLength);
      SCREEN_RELOAD_FAILED = false;
    } catch (error) {
      // A modal alert on a phone covers the very mirror it complains about,
      // and a poll that keeps failing used to stack one alert per retry.
      // Report the first failure of a streak and keep the last frame.
      if (!SCREEN_RELOAD_FAILED) {
        SCREEN_RELOAD_FAILED = true;
        console.error("Failed to reload screen:", error);
      }
    } finally {
      if (abortTimer) clearTimeout(abortTimer);
      btnForceReload.classList.remove("reloading");
      SCREEN_RELOAD = false;
      SCREEN_RELOAD_P = null;
    }
  })();
  return SCREEN_RELOAD_P;
}

const eConfigAutoReload = $("#navigator-auto-reload");
let AUTO_RELOAD_SCREEN = null;
async function taskReloader() {
  // Stop the previous chain before starting another: taskReloader used to hand
  // its timeout to nobody, so AUTO_RELOAD_SCREEN stayed null, the clearing
  // above could never cancel it, and every change of the selector (or every
  // open of the navigator) left a second chain relaying /getscreen on its own
  // schedule. Two chains show two different screens in turn - the unstable
  // mirror reported from a phone.
  if (AUTO_RELOAD_SCREEN) {
    clearTimeout(AUTO_RELOAD_SCREEN);
    AUTO_RELOAD_SCREEN = null;
  }
  const timer = parseInt(eConfigAutoReload.value);
  const navigatorOpen = $(".dialog.navigator:not(.hidden)");
  if (timer <= 0 || !navigatorOpen) return;

  // Queue the next poll only after this one finished: on a slow link the
  // next fetch used to start while the previous one was still reading.
  await reloadScreen();
  if (parseInt(eConfigAutoReload.value) !== timer) return; // changed meanwhile
  if (!$(".dialog.navigator:not(.hidden)")) return; // closed meanwhile
  AUTO_RELOAD_SCREEN = setTimeout(taskReloader, timer);
}
async function autoReloadScreen() {
  let timer = parseInt(eConfigAutoReload.value);

  if (AUTO_RELOAD_SCREEN) {
    clearTimeout(AUTO_RELOAD_SCREEN);
    AUTO_RELOAD_SCREEN = null;
  }

  if (timer > 0) taskReloader();
}

/// TFT RENDER
// The draw-opcode table lives at module scope: the frame loop checks
// keysMap[fn] to skip opcodes this client does not know, and it used to read
// a table that only existed inside byteToObject(). That threw
// "can't find variable: keysMap" on the first unknown opcode, which aborted
// the whole navigator render and left the canvas blank.
const keysMap = {
  0: ["fg"], // FILLSCREEN
  1: ["x", "y", "w", "h", "fg"], // DRAWRECT
  2: ["x", "y", "w", "h", "fg"], // FILLRECT
  3: ["x", "y", "w", "h", "r", "fg"], // DRAWROUNDRECT
  4: ["x", "y", "w", "h", "r", "fg"], // FILLROUNDRECT
  5: ["x", "y", "r", "fg"], // DRAWCIRCLE
  6: ["x", "y", "r", "fg"], // FILLCIRCLE
  7: ["x", "y", "x2", "y2", "x3", "y3", "fg"], // DRAWTRIANGLE
  8: ["x", "y", "x2", "y2", "x3", "y3", "fg"], // FILLTRIANGLE
  9: ["x", "y", "rx", "ry", "fg"], // DRAWELLIPSE
  10: ["x", "y", "rx", "ry", "fg"], // FILLELLIPSE
  11: ["x", "y", "x1", "y1", "fg"], // DRAWLINE
  12: ["x", "y", "r", "ir", "startAngle", "endAngle", "fg", "bg"], // DRAWARC
  13: ["x", "y", "bx", "by", "wd", "fg", "bg"], // DRAWWIDELINE
  14: ["x", "y", "size", "fg", "bg", "txt"], // DRAWCENTRESTRING
  15: ["x", "y", "size", "fg", "bg", "txt"], // DRAWRIGHTSTRING
  16: ["x", "y", "size", "fg", "bg", "txt"], // DRAWSTRING
  17: ["x", "y", "size", "fg", "bg", "txt"], // PRINT
  18: ["x", "y", "center", "ms", "fs", "file"], // DRAWIMAGE
  19: ["x", "y", "fg"], // DRAWPIXEL - IR Suite and every hand-drawn page use it
  20: ["x", "y", "h", "fg"], // DRAWFASTVLINE
  21: ["x", "y", "w", "fg"], // DRAWFASTHLINE
  22: ["epoch", "seqHi", "seqLo", "mode"], // FRAME_STATE - delta bookkeeping
  99: ["w", "h", "rotation"], // SCREEN_INFO
};

// Where this canvas stands in the board's draw log: which run of the log (the
// epoch moves when the board throws the log away) and the last sequence it has
// painted. Sent back with every poll so the board can replay only what is new.
// epoch -1 means "I have nothing", which asks for the whole log.
const FRAME_SYNC = { epoch: -1, seq: 0, delta: false };
function resyncScreen() {
  FRAME_SYNC.epoch = -1;
  FRAME_SYNC.seq = 0;
  FRAME_SYNC.delta = false;
}

let loadingDrawn = false;
const imageCache = {}; // global
async function renderTFT(data) {
  loadingDrawn = false;
  const canvas = $("#navigator-screen");
  const ctx = canvas.getContext("2d");
  // Reset per frame: only a FRAME_STATE packet may claim this response is a
  // delta, so a response without one is always treated as a full frame.
  FRAME_SYNC.delta = false;

  const loadImage = async (url) => {
    if (imageCache[url]) return imageCache[url];
    // Resolve to null on failure instead of rejecting, and never wait forever:
    // /file?action=image reads the SD card on the same async task that serves
    // /getscreen, so it can take seconds. One image that never loads used to
    // hang renderTFT (and therefore every later reload) for the whole session -
    // the mirror stopped after a couple of taps, over a black area where the
    // image should be.
    return new Promise((resolve) => {
      const img = new Image();
      let done = false;
      const finish = (ok) => {
        if (done) return;
        done = true;
        clearTimeout(timer);
        if (ok) imageCache[url] = img;
        resolve(ok ? img : null);
      };
      const timer = setTimeout(() => finish(false), 3000);
      img.onload = () => finish(true);
      img.onerror = () => finish(false);
      img.src = url;
    });
  };

  const drawImageCached = async (img_url, input) => {
    if (IS_DEV) img_url = "/bruce" + img_url;
    let img = await loadImage(img_url);
    if (!img) return; // keep the frame, skip only this image
    let drawX = input.x;
    let drawY = input.y;

    if (input.center === 1) {
      drawX += (canvas.width - img.width) / 2;
      drawY += (canvas.height - img.height) / 2;
    }
    ctx.drawImage(img, drawX, drawY);
  };

  const color565toCSS = (color565) => {
    const r = (((color565 >> 11) & 0x1f) * 255) / 31;
    const g = (((color565 >> 5) & 0x3f) * 255) / 63;
    const b = ((color565 & 0x1f) * 255) / 31;
    return `rgb(${r},${g},${b})`;
  };

  const drawRoundRect = (ctx, input, fill) => {
    const { x, y, w, h, r } = input;
    ctx.beginPath();
    ctx.moveTo(x + r, y);
    ctx.arcTo(x + w, y, x + w, y + h, r);
    ctx.arcTo(x + w, y + h, x, y + h, r);
    ctx.arcTo(x, y + h, x, y, r);
    ctx.arcTo(x, y, x + w, y, r);
    ctx.closePath();
    if (fill) ctx.fill();
    else ctx.stroke();
  };

  let startData = 0;
  const getByteValue = (dataType) => {
    if (dataType === "int8") {
      return data[startData++];
    } else if (dataType === "int16") {
      let value = (data[startData] << 8) | data[startData + 1];
      startData += 2;
      return value;
    } else if (dataType.startsWith("s")) {
      let strLength = parseInt(dataType.substring(1));
      let strBytes = data.slice(startData, startData + strLength);
      startData += strLength;
      return new TextDecoder().decode(strBytes);
    }
  };

  const byteToObject = (fn, size) => {
    const entries = {
      0: ["fg"], // FILLSCREEN
      1: ["x", "y", "w", "h", "fg"], // DRAWRECT
      2: ["x", "y", "w", "h", "fg"], // FILLRECT
      3: ["x", "y", "w", "h", "r", "fg"], // DRAWROUNDRECT
      4: ["x", "y", "w", "h", "r", "fg"], // FILLROUNDRECT
      5: ["x", "y", "r", "fg"], // DRAWCIRCLE
      6: ["x", "y", "r", "fg"], // FILLCIRCLE
      7: ["x", "y", "x2", "y2", "x3", "y3", "fg"], // DRAWTRIANGLE
      8: ["x", "y", "x2", "y2", "x3", "y3", "fg"], // FILLTRIANGLE
      9: ["x", "y", "rx", "ry", "fg"], // DRAWELLIPSE
      10: ["x", "y", "rx", "ry", "fg"], // FILLELLIPSE
      11: ["x", "y", "x1", "y1", "fg"], // DRAWLINE
      12: ["x", "y", "r", "ir", "startAngle", "endAngle", "fg", "bg"], // DRAWARC
      13: ["x", "y", "bx", "by", "wd", "fg", "bg"], // DRAWWIDELINE
      14: ["x", "y", "size", "fg", "bg", "txt"], // DRAWCENTRESTRING
      15: ["x", "y", "size", "fg", "bg", "txt"], // DRAWRIGHTSTRING
      16: ["x", "y", "size", "fg", "bg", "txt"], // DRAWSTRING
      17: ["x", "y", "size", "fg", "bg", "txt"], // PRINT
      18: ["x", "y", "center", "ms", "fs", "file"], // DRAWIMAGE
      19: ["x", "y", "fg"], // DRAWPIXEL - IR Suite and every hand-drawn page use it
      20: ["x", "y", "h", "fg"], // DRAWFASTVLINE
      21: ["x", "y", "w", "fg"], // DRAWFASTHLINE
      22: ["epoch", "seqHi", "seqLo", "mode"], // FRAME_STATE
      99: ["w", "h", "rotation"], // SCREEN_INFO
    };

    let r = {};
    let lengthLeft = size - 3;
    for (let key of entries[fn]) {
      if (["txt", "file"].includes(key)) {
        r[key] = getByteValue(`s${lengthLeft}`);
      } else if (["rotation", "fs"].includes(key)) {
        lengthLeft -= 1;
        r[key] = getByteValue("int8");
        if (key === "fs") {
          r[key] = r[key] === 0 ? "SD" : "FS"; // 0 for SD, 1 for FS
        }
      } else {
        lengthLeft -= 2;
        r[key] = getByteValue("int16");
      }
    }
    return r;
  };

  // Validate the whole frame BEFORE the canvas is touched. A response that
  // ends in the middle of a packet (the board's socket can be closed under
  // load, and a slow frame can be cut by the client's abort) used to clear the
  // canvas and then paint only the ops that arrived: the top of a menu drawn,
  // the rest gone, navigation still working - the "after ~8 clicks parts of the
  // GUI are missing" report. Keeping the previous frame and letting the next
  // reload try again is always better than a half-painted screen.
  let p = 0;
  let frameOk = data.length >= 3;
  while (frameOk && p < data.length) {
    if (data[p] !== 0xaa) frameOk = false;
    else if (p + 3 > data.length) frameOk = false;
    else if (data[p + 1] < 3 || p + data[p + 1] > data.length) frameOk = false;
    else p += data[p + 1];
  }
  if (!frameOk) return false;

  let offset = 0;
  // No blanket clearRect: the frame paints its own background with FILLSCREEN,
  // and a frame that only carries changed rows (the menus' incremental repaint)
  // must leave the rest of the screen exactly as it was.
  let screenText = []; // Collect all text rendered on screen

  while (offset < data.length) {
    ctx.beginPath();
    if (data[offset] !== 0xaa) {
      console.warn("Invalid header at offset", offset);
      break;
    }

    startData = offset + 1;
    let size = getByteValue("int8");
    let fn = getByteValue("int8");
    offset += size;

    // An opcode this client does not know used to reach byteToObject() and
    // throw on keysMap[fn] being undefined. The canvas had already been
    // cleared, so a page that draws with it (IR Suite's drawPixel art) went
    // blank instead of just missing that element. Skip the payload and keep
    // painting the rest of the frame.
    if (!keysMap[fn]) continue;
    let input = byteToObject(fn, size);
    // reset to default before drawing again
    ctx.lineWidth = 1;
    ctx.fillStyle = "black";
    ctx.strokeStyle = "black";
    switch (fn) {
      case 22: // FRAME_STATE
        // Sent ahead of SCREEN_INFO: where this canvas now stands, and whether
        // this response carries the whole log (mode 1) or only the entries
        // after the sequence that was sent with the request (mode 0).
        FRAME_SYNC.epoch = input.epoch;
        FRAME_SYNC.seq = input.seqHi * 65536 + input.seqLo;
        FRAME_SYNC.delta = input.mode === 0;
        break;

      case 99: // SCREEN_INFO
        // A delta extends the canvas exactly as it is. Resizing it (which also
        // clears it) or the black fill of the fall-through below would wipe the
        // state this frame is only patching.
        if (FRAME_SYNC.delta) break;
        canvas.width = input.w;
        canvas.height = input.h;
      case 0: // FILLSCREEN
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillRect(0, 0, canvas.width, canvas.height);
        break;

      case 1: // DRAWRECT
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.strokeRect(input.x, input.y, input.w, input.h);
        break;

      case 2: // FILLRECT
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillRect(input.x, input.y, input.w, input.h);
        break;

      case 3: // DRAWROUNDRECT
        ctx.strokeStyle = color565toCSS(input.fg);
        drawRoundRect(ctx, input, false);
        break;

      case 4: // FILLROUNDRECT
        ctx.fillStyle = color565toCSS(input.fg);
        drawRoundRect(ctx, input, true);
        break;

      case 5: // DRAWCIRCLE
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.arc(input.x, input.y, input.r, 0, Math.PI * 2);
        ctx.stroke();
        break;

      case 6: // FILLCIRCLE
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.arc(input.x, input.y, input.r, 0, Math.PI * 2);
        ctx.fill();
        break;
      case 7: // DRAWTRIANGLE
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.beginPath();
        ctx.moveTo(input.x, input.y);
        ctx.lineTo(input.x2, input.y2);
        ctx.lineTo(input.x3, input.y3);
        ctx.closePath();
        ctx.stroke();
        break;

      case 8: // FILLTRIANGLE
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.beginPath();
        ctx.moveTo(input.x, input.y);
        ctx.lineTo(input.x2, input.y2);
        ctx.lineTo(input.x3, input.y3);
        ctx.closePath();
        ctx.fill();
        break;
      case 9: // DRAWELLIPSE
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.beginPath();
        ctx.ellipse(input.x, input.y, input.rx, input.ry, 0, 0, Math.PI * 2);
        ctx.stroke();
        break;

      case 10: // FILLELLIPSE
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.beginPath();
        ctx.ellipse(input.x, input.y, input.rx, input.ry, 0, 0, Math.PI * 2);
        ctx.fill();
        break;

      case 11: // DRAWLINE
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.moveTo(input.x, input.y);
        ctx.lineTo(input.x1, input.y1);
        ctx.stroke();
        break;

      case 12: // DRAWARC
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.lineWidth = input.r - input.ir || 1;
        const sa = ((input.startAngle + 90 || 0) * Math.PI) / 180;
        const ea = ((input.endAngle + 90 || 0) * Math.PI) / 180;
        const radius = (input.r + input.ir) / 2;
        ctx.beginPath();
        ctx.arc(input.x, input.y, radius, sa, ea);
        ctx.stroke();
        break;

      case 13: // DRAWWIDELINE
        ctx.strokeStyle = color565toCSS(input.fg);
        ctx.lineWidth = input.wd || 1;
        ctx.moveTo(input.x, input.y);
        ctx.lineTo(input.bx, input.by);
        ctx.stroke();
        break;

      case 14: // DRAWCENTRESTRING
      case 15: // DRAWRIGHTSTRING
      case 16: // DRAWSTRING
      case 17: // PRINT
        // This must be enhanced to make font width be multiple of 6px, the font used here is multiple of 4.5px,
        // "\n" are not treated, and long lines do not split into multi lines..
        if (input.bg == input.fg) {
          input.bg = 0;
        }
        input.txt = input.txt.replaceAll("\\n", ""); // remove new lines
        screenText.push(input.txt); // Collect text for WiFi detection

        // Measure the rendered glyphs instead of assuming 4.5 px per
        // character: a monospace font at this pixel size is wider than
        // that, iOS Safari's is wider still, so the cleared rectangle
        // stayed narrower than the text and the tail of the previous row
        // showed under the new one (the overlapping-text artifacts).
        ctx.font = `${input.size * 8}px monospace`;
        ctx.textBaseline = "top";
        ctx.textAlign = fn === 14 ? "center" : fn === 15 ? "right" : "left";
        const textW = ctx.measureText(input.txt).width;
        const textX =
          fn === 15 ? input.x - textW : fn === 14 ? input.x - textW / 2 : input.x;

        // Only erase when the firmware itself drew an opaque background: the
        // logger reports the transparent form (setTextColor(fg) only) as
        // bg == fg, and filling that rectangle painted a black box behind
        // every text row on the themed launcher (the black artifacts). The
        // device leaves those pixels alone, so this client must too.
        if (input.bg !== input.fg) {
          ctx.fillStyle = color565toCSS(input.bg);
          ctx.fillRect(textX, input.y, textW, input.size * 8);
        }

        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillText(input.txt, input.x, input.y);
        break;

      case 18: // DRAWIMAGE
        let url = `/file?fs=${input.fs}&name=${encodeURIComponent(input.file)}&action=image`;
        await drawImageCached(url, input);
        break;

      case 19: // DRAWPIXEL
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillRect(input.x, input.y, 1, 1);
        break;
      case 20: // DRAWFASTVLINE
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillRect(input.x, input.y, 1, input.h);
        break;

      case 21: // DRAWFASTHLINE
        ctx.fillStyle = color565toCSS(input.fg);
        ctx.fillRect(input.x, input.y, input.w, 1);
        break;
    }
  }

  // Check if WiFi menu is present on screen and show/hide warning
  const wifiWarning = $("#wifi-warning");
  const allText = screenText.join(" ").toLowerCase();
  const isWiFiMenu =
    allText.includes("wifi") ||
    allText.includes("evil portal") ||
    allText.includes("deauth") ||
    allText.includes("handshake");

  if (isWiFiMenu) {
    wifiWarning.classList.remove("hidden");
  } else {
    wifiWarning.classList.add("hidden");
  }
}
function drawCanvasLoading() {
  if (loadingDrawn || !showNavigating) return;
  loadingDrawn = true;
  const canvas = $("#navigator-screen");
  const ctx = canvas.getContext("2d");
  const width = canvas.width;
  const height = canvas.height;

  // Draw semi-transparent black background
  ctx.save();
  ctx.globalAlpha = 0.8;
  ctx.fillStyle = "#000";
  ctx.fillRect(0, 0, width, height);
  ctx.globalAlpha = 1.0;

  // Draw "Loading" text in the center
  ctx.fillStyle = "#fff";
  ctx.font = "bold 14px 'DejaVu Sans Mono', Consolas, Menlo";
  ctx.textAlign = "center";
  ctx.textBaseline = "middle";
  ctx.fillText("Navigating...", width / 2, height / 2);
  ctx.restore();
}

// Default to the 2 s auto reload this page ships with (`<option value="2000"
// selected>`). Falling back to "0" ("Reload After Navigate") left the mirror
// frozen on the first frame until a pad button was pressed, which reads as a
// dead screen on a phone that has just opened the navigator.
// The reload cadence is a per-browser preference, not a per-tab one: it lived
// in sessionStorage, so every new tab (and every browser restart) dropped back
// to 2 s even after the owner chose 5 s for a slow phone link. The old key is
// still read once, so an already-open tab keeps the choice it made.
const RELOAD_KEY = "autoReload";
let storedReload = null;
try {
  storedReload = localStorage.getItem(RELOAD_KEY);
  if (!storedReload) {
    storedReload = sessionStorage.getItem(RELOAD_KEY);
    if (storedReload) localStorage.setItem(RELOAD_KEY, storedReload);
  }
} catch (error) {
  storedReload = null; // storage disabled: the shipped 2 s default stands
}
const storedOption = storedReload
  ? eConfigAutoReload.querySelector(`option[value="${storedReload}"]`)
  : null;
// A stored value this build no longer offers must not throw - the null
// dereference would abort the rest of the module and leave the navigator dead.
if (storedOption) storedOption.selected = true;
eConfigAutoReload.addEventListener("change", async (e) => {
  e.preventDefault();
  autoReloadScreen();
  try {
    localStorage.setItem(RELOAD_KEY, eConfigAutoReload.value);
  } catch (error) {
    /* storage disabled: the choice lasts for this page */
  }
  resetFrameStats(); // a different cadence starts a fresh rate window
});

btnForceReload.addEventListener("click", async (e) => {
  e.preventDefault();
  // Same reason as a pad tap: the loading overlay covers the canvas, so the
  // next frame has to be the whole log, not a patch over it.
  resyncScreen();
  drawCanvasLoading();
  await reloadScreen();
});

window.ondragenter = () => $(".upload-area").classList.remove("hidden");
$(".upload-area").ondragleave = () => $(".upload-area").classList.add("hidden");
$(".upload-area").ondragover = (e) => e.preventDefault();
$(".upload-area").ondrop = async (e) => {
  e.preventDefault();
  $(".upload-area").classList.add("hidden");
  const items = e.dataTransfer.items;
  if (!items || items.length === 0) return;

  for (let i of items) {
    let entry = i.webkitGetAsEntry();
    if (!entry) continue;
    await appendDroppedFiles(entry);
  }

  if (!_runningUpload)
    setTimeout(() => {
      if (_queueUpload.length === 0) return;
      uploadFile();
    }, 100);
};

document.querySelectorAll(".inp-uploader").forEach((el) => {
  el.addEventListener("change", async (e) => {
    let files = e.target.files;
    if (!files || files.length === 0) return;

    appendFileToQueue(files);
    _queueUpload.push(...files);
    if (!_runningUpload) uploadFile();

    this.value = "";
  });
});

$(".container").addEventListener("click", async (e) => {
  let browseAction = e.target.closest(".act-browse");
  if (browseAction) {
    e.preventDefault();
    let drive =
      browseAction.getAttribute("data-drive") || currentDrive || "LittleFS";
    let path =
      browseAction.getAttribute("data-path") ||
      browseAction.closest("tr").getAttribute("data-path") ||
      "/";
    if (drive === currentDrive && path === currentPath) return;

    fetchFiles(drive, path);
    return;
  }

  let editFileAction = e.target.closest(".act-edit-file");
  if (editFileAction) {
    e.preventDefault();
    let editor = $(".dialog.editor .file-content");
    let file = editFileAction.closest("tr").getAttribute("data-file");
    if (!file) return;
    $(".dialog.editor .editor-file-name").textContent = file;
    editor.value = "";

    // Load file content
    Dialog.loading.show("Fetching content...");
    let r = await requestGet(
      `/file?fs=${currentDrive}&name=${encodeURIComponent(file)}&action=edit`,
    );
    editor.value = r;
    editor.setAttribute("data-hash", calcHash(r));

    // Update line numbers
    updateLineNumbers();

    $(".act-save-edit-file").disabled = true;

    let serial = getSerialCommand(file);
    if (serial === undefined) {
      $(".act-run-edit-file").classList.add("hidden");
    } else {
      $(".act-run-edit-file").classList.remove("hidden");
    }

    Dialog.loading.hide();
    Dialog.show("editor");

    // Update URL to include edit state
    updateURL(currentDrive, currentPath, file);
    return;
  }

  let oActionOInput = e.target.closest(".act-oinput");
  if (oActionOInput) {
    e.preventDefault();
    let action = oActionOInput.getAttribute("data-action");
    if (!action) return;

    let value = "",
      data = "";
    if (action.startsWith("rename")) {
      let row = oActionOInput.closest("tr");
      let filePath =
        row.getAttribute("data-file") || row.getAttribute("data-path");

      if (filePath != "") {
        value = filePath.substring(filePath.lastIndexOf("/") + 1);
        data = `${action}|${filePath}`;
      }
    } else if (action.startsWith("create")) {
      filePath = currentPath;
      data = `${action}|${filePath}`;
    } else {
      data = `${action}`;
    }
    Dialog.showOneInput(action, value, data);
    return;
  }

  let actDeleteFile = e.target.closest(".act-delete");
  if (actDeleteFile) {
    e.preventDefault();
    let file =
      actDeleteFile.closest(".file-row").getAttribute("data-file") ||
      actDeleteFile.closest(".file-row").getAttribute("data-path");
    if (!file) return;

    if (
      !confirm(
        `Are you sure you want to DELETE ${file}?\n\nTHIS ACTION CANNOT BE UNDONE!`,
      )
    )
      return;

    Dialog.loading.show("Deleting...");
    await requestGet("/file", {
      fs: currentDrive,
      action: "delete",
      name: file,
    });
    Dialog.loading.hide();
    fetchSystemInfo();
    fetchFiles(currentDrive, currentPath);
    return;
  }

  let actPlay = e.target.closest(".act-play");
  if (actPlay) {
    e.preventDefault();
    let cmd = actPlay.getAttribute("data-cmd");
    if (!cmd) return;

    actPlay.blur();
    await runCommand(cmd);
    return;
  }
});

$(".dialog-background").addEventListener("click", async (e) => {
  if (e.target.matches(".act-dialog-close")) {
    e.preventDefault();
    Dialog.hide();
    return;
  }
});

$(".act-save-oinput-file").addEventListener("click", async (e) => {
  let dialog = $(".dialog.oinput");
  let fileInput = $("#oinput-input");
  let fileName = fileInput.value.trim();
  if (!fileName) {
    alert("Filename cannot be empty.");
    return;
  }
  let action = dialog.getAttribute("data-cache");
  if (!action) {
    alert("No action specified.");
    return;
  }

  let refreshList = true;
  let [actionType, path] = action.split("|");
  if (actionType.startsWith("rename")) {
    Dialog.loading.show("Renaming...");
    await requestPost("/rename", {
      fs: currentDrive,
      filePath: path,
      fileName: fileName,
    });
  } else if (actionType === "createFolder") {
    Dialog.loading.show("Creating Folder...");
    let urlQuery = new URLSearchParams({
      fs: currentDrive,
      action: "create",
      name: path.replace(/\/+$/, "") + "/" + fileName,
    });
    await requestGet("/file?" + urlQuery.toString());
  } else if (actionType === "createFile") {
    Dialog.loading.show("Creating File...");
    let urlQuery = new URLSearchParams({
      fs: currentDrive,
      action: "createfile",
      name: path.replace(/\/+$/, "") + "/" + fileName,
    });
    await requestGet("/file?" + urlQuery.toString());
  } else if (actionType === "serial") {
    Dialog.loading.show("Running Serial Command...");
    await runCommand(fileName);
    refreshList = false; // No need to refresh file list for serial commands
  }

  if (refreshList) fetchFiles(currentDrive, currentPath);
  Dialog.hide();
});

$(".act-save-credential").addEventListener("click", async (e) => {
  let username = $("#cred-username").value.trim();
  let password = $("#cred-password").value.trim();
  if (!username || !password) {
    alert("Username and password cannot be empty.");
    return;
  }

  Dialog.loading.show("Saving WiFi Credentials...");
  await requestGet("/wifi", {
    usr: username,
    pwd: password,
  });
  Dialog.loading.hide();
  alert("Credentials saved successfully!");
});

$(".act-save-edit-file").addEventListener("click", async (e) => {
  await saveEditorFile();
});

const runEditorBtn = $(".act-run-edit-file");
runEditorBtn.addEventListener("click", async (e) => {
  await saveEditorFile(true);
  runEditorBtn.blur(); // remove focus
});

let showNavigating = localStorage.getItem("showNavigating") || false;
updateShowHideNavigatingButton();
$(".act-hide-show-navigating").addEventListener("click", async (e) => {
  e.preventDefault();
  showNavigating = !showNavigating;
  localStorage.setItem("showNavigating", showNavigating);
  updateShowHideNavigatingButton();
});

function updateShowHideNavigatingButton() {
  document.querySelector(".act-hide-show-navigating").innerHTML =
    "'Navigating...' Overlay<br>" +
    (showNavigating ? "Shown" : "Hidden") +
    "<br>(click to toggle)";
}

$(".act-reboot").addEventListener("click", async (e) => {
  e.preventDefault();
  if (!confirm("Are you sure you want to REBOOT the device?")) return;
  Dialog.loading.show("Rebooting...");
  await requestGet("/reboot");
  setTimeout(() => {
    location.reload();
  }, 1000);
});

$(".navigator-canvas").addEventListener("click", async (e) => {
  let nav = e.target.matches(".nav") ? e.target : e.target.closest(".nav");
  if (nav === null) return;

  let direction = nav.getAttribute("data-direction");
  // "Menu" on the pad is the panel's long press, not a short Sel. The
  // firmware turns "nav hold" into a held SelPress, which is what opens a
  // row's long-press action.
  if (direction === "Menu") {
    direction = "Hold";
  }

  await runNavigation(direction.toLowerCase());
});

window.addEventListener("keydown", async (e) => {
  let key = e.key.toLowerCase();
  if ($(".dialog.editor:not(.hidden)")) {
    // means editor tab is open
    if ((e.ctrlKey || e.metaKey) && key === "s") {
      e.preventDefault();
      e.stopImmediatePropagation();

      await saveEditorFile();
    } else if (e.altKey && key === "enter") {
      e.preventDefault();
      e.stopImmediatePropagation();

      await saveEditorFile(true);
    }
  }

  if ($(".dialog.navigator:not(.hidden)")) {
    const map_navigator = {
      arrowup: "Up",
      arrowdown: "Down",
      arrowleft: "Prev",
      arrowright: "Next",
      enter: "Sel",
      backspace: "Esc",
      m: "Menu",
      pageup: "NextPage",
      pagedown: "PrevPage",
    };

    if (key === "r") {
      e.preventDefault();
      e.stopImmediatePropagation();
      reloadScreen();
      return;
    }

    if (key in map_navigator) {
      e.preventDefault();
      e.stopImmediatePropagation();
      $(
        `.navigator-canvas .nav[data-direction="${map_navigator[key]}"]`,
      ).click();
      return;
    }
  }

  if (key === "escape" && $(".dialog-background:not(.hidden)")) {
    if ($(".dialog.editor:not(.hidden)")) {
      let editor = $(".dialog.editor .file-content");
      if (isModified(editor)) {
        if (
          !confirm("You have unsaved changes. Do you want to discard them?")
        ) {
          return;
        }
      }
    }

    let btnEscape = $(".dialog:not(.hidden) .act-escape");
    if (btnEscape) btnEscape.click();
    return;
  }
});

$(".file-content").addEventListener("keydown", function (e) {
  if (!$(".dialog.editor:not(.hidden)")) return;

  const textarea = this;
  const start = textarea.selectionStart;
  const end = textarea.selectionEnd;
  const TAB_SIZE = 2;
  const tabSpaces = " ".repeat(TAB_SIZE);

  const leadingSpacesRegex = /^ */;
  const closingCharRegex = /^[\}\)\]]/;

  const insertText = (text, newStart, newEnd, preserveSelection = true) => {
    textarea.setSelectionRange(start, end);
    document.execCommand("insertText", false, text);
    if (preserveSelection) {
      textarea.setSelectionRange(newStart, newEnd);
    } else {
      textarea.setSelectionRange(newStart, newStart);
    }
  };

  const getCurrentLine = (pos) => {
    const lineStart = textarea.value.lastIndexOf("\n", pos - 1) + 1;
    const lineEnd = textarea.value.indexOf("\n", pos);
    const line = textarea.value.slice(
      lineStart,
      lineEnd === -1 ? undefined : lineEnd,
    );
    return {
      line,
      lineStart,
      lineEnd: lineEnd === -1 ? textarea.value.length : lineEnd,
    };
  };

  const handleTab = (shift) => {
    if (start === end) {
      const { line, lineStart, lineEnd } = getCurrentLine(start);
      if (shift) {
        const remove = Math.min(
          line.match(leadingSpacesRegex)[0].length,
          TAB_SIZE,
        );
        textarea.setSelectionRange(lineStart, lineEnd);
        document.execCommand("insertText", false, line.slice(remove));
        textarea.setSelectionRange(start - remove, start - remove);
      } else {
        insertText(tabSpaces, start + TAB_SIZE, start + TAB_SIZE, false);
      }
      return;
    }

    // Expand selection to full first and last lines
    const { lineStart: firstLineStart } = getCurrentLine(start);
    const { lineEnd: lastLineEnd } = getCurrentLine(
      end === start ? end : end - 1,
    );

    const selectedFullText = textarea.value.slice(firstLineStart, lastLineEnd);
    const fullLines = selectedFullText.split("\n");

    let totalChange = 0;
    const newTextLines = fullLines.map((line, idx) => {
      const isLast = idx === fullLines.length - 1;
      const skipLast = isLast && /^\s*$/.test(line);

      if (skipLast) return line;

      const leadingSpaces = line.match(leadingSpacesRegex)[0].length;

      if (shift) {
        const remove = Math.min(leadingSpaces, TAB_SIZE);
        totalChange -= remove;
        return line.slice(remove);
      } else {
        const add = TAB_SIZE - (leadingSpaces % TAB_SIZE);
        totalChange += add;
        return " ".repeat(add) + line;
      }
    });

    // Replace the expanded selection using execCommand to preserve undo
    // This may become an issue when execCommand is removed since it's deprecated but only way to preserve undo for now
    textarea.setSelectionRange(firstLineStart, lastLineEnd);
    document.execCommand("insertText", false, newTextLines.join("\n"));
    textarea.setSelectionRange(
      firstLineStart,
      firstLineStart + newTextLines.join("\n").length,
    );
  };

  const handleEnter = () => {
    const { line } = getCurrentLine(start);
    const indentation = line.match(leadingSpacesRegex)[0] || "";

    const nextChar = start < textarea.value.length ? textarea.value[start] : "";
    const prevChar = start > 0 ? textarea.value[start - 1] : "";
    const pairs = { "{": "}", "(": ")", "[": "]" };

    if (pairs[prevChar] === nextChar) {
      const extraIndent = " ".repeat(TAB_SIZE);
      const insert = `\n${indentation + extraIndent}\n${indentation}`;
      insertText(
        insert,
        start + indentation.length + extraIndent.length + 1,
        start + indentation.length + extraIndent.length + 1,
      );
    } else {
      const closingLine = closingCharRegex.test(nextChar)
        ? "\n" + indentation
        : "";
      insertText(
        "\n" + indentation + closingLine,
        start + indentation.length + 1,
        start + indentation.length + 1,
      );
    }
  };

  const handleAutoPair = (key) => {
    const pairs = {
      "(": ")",
      "{": "}",
      "[": "]",
      '"': '"',
      "'": "'",
      "`": "`",
      "<": ">",
    };

    if (start === end) {
      // No selection - insert pair at cursor
      insertText(key + pairs[key], start + 1, start + 1, false);
    } else {
      // Has selection - wrap selected text with pair
      const selectedText = textarea.value.slice(start, end);
      const wrappedText = key + selectedText + pairs[key];
      insertText(wrappedText, start + 1, start + 1 + selectedText.length, true);
    }
  };

  const handleSkipCloser = () => {
    textarea.setSelectionRange(start + 1, start + 1);
  };

  const handleComment = (commentStr) => {
    const toggleComment = (line) => {
      const indentation = line.match(leadingSpacesRegex)[0] || "";
      const content = line.slice(indentation.length);

      if (content.startsWith(commentStr + " ")) {
        return {
          line: indentation + content.slice(commentStr.length + 1),
          offset: -(commentStr.length + 1),
        };
      } else if (content.startsWith(commentStr)) {
        return {
          line: indentation + content.slice(commentStr.length),
          offset: -commentStr.length,
        };
      } else {
        return {
          line: indentation + commentStr + " " + content,
          offset: commentStr.length + 1,
        };
      }
    };

    const isCommented = (line) => {
      const content = line.slice(
        (line.match(leadingSpacesRegex)[0] || "").length,
      );
      return (
        content.startsWith(commentStr + " ") || content.startsWith(commentStr)
      );
    };

    if (start === end) {
      // Single line - toggle comment
      const { line, lineStart, lineEnd } = getCurrentLine(start);
      const { line: newLine, offset: cursorOffset } = toggleComment(line);

      textarea.setSelectionRange(lineStart, lineEnd);
      document.execCommand("insertText", false, newLine);
      textarea.setSelectionRange(start + cursorOffset, start + cursorOffset);
      return;
    }

    // Multiple lines - toggle comment for all lines
    const { lineStart: firstLineStart } = getCurrentLine(start);
    const { lineEnd: lastLineEnd } = getCurrentLine(
      end === start ? end : end - 1,
    );
    const fullLines = textarea.value
      .slice(firstLineStart, lastLineEnd)
      .split("\n");

    // Find the minimum indentation level (excluding empty lines)
    const nonEmptyLines = fullLines.filter((line) => line.trim().length > 0);
    const minIndentation = Math.min(
      ...nonEmptyLines.map(
        (line) => (line.match(leadingSpacesRegex)[0] || "").length,
      ),
    );
    const commentIndent = " ".repeat(minIndentation);

    const allCommented = nonEmptyLines.every(isCommented);

    const newTextLines = fullLines.map((line, idx) => {
      const isLast = idx === fullLines.length - 1;
      const skipLast = isLast && /^\s*$/.test(line);

      if (skipLast || line.trim().length === 0) return line;

      const indentation = line.match(leadingSpacesRegex)[0] || "";
      const content = line.slice(indentation.length);

      if (allCommented) {
        // Remove comments
        if (content.startsWith(commentStr + " ")) {
          return indentation + content.slice(commentStr.length + 1);
        } else if (content.startsWith(commentStr)) {
          return indentation + content.slice(commentStr.length);
        }
        return line;
      } else {
        // Add comments at minimum indentation level
        return commentIndent + commentStr + " " + line.slice(minIndentation);
      }
    });

    textarea.setSelectionRange(firstLineStart, lastLineEnd);
    document.execCommand("insertText", false, newTextLines.join("\n"));
    textarea.setSelectionRange(
      firstLineStart,
      firstLineStart + newTextLines.join("\n").length,
    );
  };

  switch (e.key) {
    case "Tab":
      e.preventDefault();
      handleTab(e.shiftKey);
      return;
    case "Enter":
      e.preventDefault();
      handleEnter();
      return;
    case "/":
      if (e.ctrlKey || e.metaKey) {
        e.preventDefault();
        handleComment("//");
        return;
      }
      break;
    case "#":
      if (e.ctrlKey || e.metaKey) {
        e.preventDefault();
        handleComment("#");
        return;
      }
      break;
  }

  const nextChar = start < textarea.value.length ? textarea.value[start] : "";
  const closers = [")", "}", "]", ">", '"', "'", "`"];
  if (closers.includes(e.key) && nextChar === e.key) {
    e.preventDefault();
    handleSkipCloser();
    return;
  }

  const pairs = {
    "(": ")",
    "{": "}",
    "[": "]",
    '"': '"',
    "'": "'",
    "`": "`",
    "<": ">",
  };
  if (e.key in pairs) {
    e.preventDefault();
    handleAutoPair(e.key);
    return;
  }
});

$(".file-content").addEventListener("keyup", function (e) {
  if ($(".dialog.editor:not(.hidden)")) {
    $(".act-save-edit-file").disabled = !isModified(e.target);
    // Update line numbers when content changes
    updateLineNumbers();
  }
});

$(".file-content").addEventListener("scroll", function (e) {
  if ($(".dialog.editor:not(.hidden)")) {
    // Sync scrolling between textarea and line numbers
    syncScrolling();
  }
});

$(".file-content").addEventListener("input", function (e) {
  if ($(".dialog.editor:not(.hidden)")) {
    // Update line numbers on any input change
    updateLineNumbers();
  }
});

$(".oinput-text-submit").addEventListener("keyup", function (e) {
  // Submit using default button on Enter key
  if (e.key === "Enter" || e.keyCode === 13) {
    e.preventDefault();
    const dialog = this.closest(".dialog");
    const btn = dialog.querySelector(".btn-default");
    if (btn) btn.click();
  }
});

// Handle browser back/forward navigation
window.addEventListener("popstate", (event) => {
  if (event.state && event.state.drive && event.state.path) {
    fetchFiles(event.state.drive, event.state.path);

    // Restore edit state if present
    if (event.state.editFile) {
      setTimeout(async () => {
        try {
          let editor = $(".dialog.editor .file-content");
          $(".dialog.editor .editor-file-name").textContent =
            event.state.editFile;
          editor.value = "";

          Dialog.loading.show("Fetching content...");
          let r = await requestGet(
            `/file?fs=${event.state.drive}&name=${encodeURIComponent(event.state.editFile)}&action=edit`,
          );
          editor.value = r;
          editor.setAttribute("data-hash", calcHash(r));

          // Update line numbers
          updateLineNumbers();

          $(".act-save-edit-file").disabled = true;

          let serial = getSerialCommand(event.state.editFile);
          if (serial === undefined) {
            $(".act-run-edit-file").classList.add("hidden");
          } else {
            $(".act-run-edit-file").classList.remove("hidden");
          }

          Dialog.loading.hide();
          Dialog.show("editor");
        } catch (error) {
          console.error("Failed to restore file editor:", error);
        }
      }, 100);
    }
  } else {
    // Fallback: parse URL parameters
    const urlParams = getURLParams();
    const drive = urlParams.drive || (sdCardAvailable ? "SD" : "LittleFS");
    const path = urlParams.path || "/";
    fetchFiles(drive, path);

    // Handle edit file restoration from URL
    if (urlParams.editFile) {
      setTimeout(async () => {
        try {
          let editor = $(".dialog.editor .file-content");
          $(".dialog.editor .editor-file-name").textContent =
            urlParams.editFile;
          editor.value = "";

          Dialog.loading.show("Fetching content...");
          let r = await requestGet(
            `/file?fs=${drive}&name=${encodeURIComponent(urlParams.editFile)}&action=edit`,
          );
          editor.value = r;
          editor.setAttribute("data-hash", calcHash(r));

          // Update line numbers
          updateLineNumbers();

          $(".act-save-edit-file").disabled = true;

          let serial = getSerialCommand(urlParams.editFile);
          if (serial === undefined) {
            $(".act-run-edit-file").classList.add("hidden");
          } else {
            $(".act-run-edit-file").classList.remove("hidden");
          }

          Dialog.loading.hide();
          Dialog.show("editor");
        } catch (error) {
          console.error("Failed to restore file editor from URL:", error);
          updateURL(drive, path, null);
        }
      }, 100);
    }
  }
});

(async function () {
  await fetchSystemInfo();

  // Get initial state from URL parameters or use defaults
  const urlParams = getURLParams();
  let initialDrive = urlParams.drive;
  let initialPath = urlParams.path;
  let editFile = urlParams.editFile;

  // Validate and fallback to defaults if needed
  if (!initialDrive) {
    initialDrive = sdCardAvailable ? "SD" : "LittleFS";
  }
  if (!initialPath) {
    initialPath = "/";
  }

  await fetchFiles(initialDrive, initialPath);

  // If there's an edit file parameter, open the file editor
  if (editFile) {
    setTimeout(async () => {
      try {
        let editor = $(".dialog.editor .file-content");
        $(".dialog.editor .editor-file-name").textContent = editFile;
        editor.value = "";

        // Load file content
        Dialog.loading.show("Fetching content...");
        let r = await requestGet(
          `/file?fs=${currentDrive}&name=${encodeURIComponent(editFile)}&action=edit`,
        );
        editor.value = r;
        editor.setAttribute("data-hash", calcHash(r));

        // Update line numbers
        updateLineNumbers();

        $(".act-save-edit-file").disabled = true;

        let serial = getSerialCommand(editFile);
        if (serial === undefined) {
          $(".act-run-edit-file").classList.add("hidden");
        } else {
          $(".act-run-edit-file").classList.remove("hidden");
        }

        Dialog.loading.hide();
        Dialog.show("editor");
      } catch (error) {
        console.error("Failed to open file for editing:", error);
        // Remove edit parameter from URL if file loading fails
        updateURL(currentDrive, currentPath, null);
      }
    }, 100); // Small delay to ensure the file list is loaded first
  }
})();
