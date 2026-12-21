/* Vandeta seasonal Christmas theme: December 1-29 (local time).
   The theme turns on by itself on 1 December and is removed at 00:00 on
   30 December. Add ?xmas=1 to preview it off-season, ?xmas=0 to hide it. */
(function () {
  "use strict";

  var root = document.documentElement;
  var params = new URLSearchParams(window.location.search);
  var forcedOn = params.get("xmas") === "1" || params.get("christmas") === "1";
  var forcedOff = params.get("xmas") === "0";
  var FIRST_DAY = 1;
  var LAST_DAY = 29; /* disappears on 30 December */

  var snowActive = false;
  var snowRaf = 0;
  var snowCanvas = null;
  var snowCtx = null;
  var snowFlakes = [];
  var snowW = 0;
  var snowH = 0;
  var snowSetup = false;

  function inSeason(now) {
    if (forcedOn) return true;
    if (forcedOff) return false;
    var d = now || new Date();
    return d.getMonth() === 11 && d.getDate() >= FIRST_DAY && d.getDate() <= LAST_DAY;
  }

  function resizeSnow() {
    if (!snowCanvas || !snowCtx) return;
    snowW = window.innerWidth;
    snowH = window.innerHeight;
    var dpr = Math.min(window.devicePixelRatio || 1, 2);
    snowCanvas.width = Math.floor(snowW * dpr);
    snowCanvas.height = Math.floor(snowH * dpr);
    snowCtx.setTransform(dpr, 0, 0, dpr, 0, 0);
    var count = Math.max(38, Math.min(120, Math.round((snowW * snowH) / 15000)));
    while (snowFlakes.length < count) {
      snowFlakes.push({
        x: Math.random() * snowW,
        y: Math.random() * snowH,
        r: 1 + Math.random() * 2.6,
        vy: 0.45 + Math.random() * 1.35,
        vx: -0.35 + Math.random() * 0.7,
        phase: Math.random() * Math.PI * 2,
        sway: 0.35 + Math.random() * 0.85,
        a: 0.45 + Math.random() * 0.45,
      });
    }
    snowFlakes.length = count;
  }

  function snowFrame(now) {
    if (!snowActive) return;
    snowCtx.clearRect(0, 0, snowW, snowH);
    for (var i = 0; i < snowFlakes.length; i++) {
      var f = snowFlakes[i];
      var drift = Math.sin(now / 1500 + f.phase) * f.sway * 0.35;
      f.x += f.vx + drift;
      f.y += f.vy;
      if (f.y - f.r > snowH) {
        f.y = -f.r * 2;
        f.x = Math.random() * snowW;
      }
      if (f.x < -8) f.x = snowW + 6;
      if (f.x > snowW + 8) f.x = -6;
      snowCtx.beginPath();
      snowCtx.fillStyle = "rgba(244, 249, 255, " + f.a.toFixed(2) + ")";
      snowCtx.arc(f.x, f.y, f.r, 0, Math.PI * 2);
      snowCtx.fill();
    }
    snowRaf = window.requestAnimationFrame(snowFrame);
  }

  function startSnow() {
    if (snowActive) return;
    if (document.readyState === "loading") return;
    if (window.matchMedia && window.matchMedia("(prefers-reduced-motion: reduce)").matches) return;
    snowCanvas = document.getElementById("snowfall");
    if (!snowCanvas || !snowCanvas.getContext) return;
    snowCtx = snowCanvas.getContext("2d");
    if (!snowSetup) {
      snowSetup = true;
      window.addEventListener("resize", resizeSnow, { passive: true });
      document.addEventListener("visibilitychange", function () {
        if (document.hidden) {
          if (snowRaf) window.cancelAnimationFrame(snowRaf);
          snowRaf = 0;
        } else if (snowActive && !snowRaf) {
          snowRaf = window.requestAnimationFrame(snowFrame);
        }
      });
    }
    snowActive = true;
    resizeSnow();
    snowRaf = window.requestAnimationFrame(snowFrame);
  }

  function stopSnow() {
    snowActive = false;
    if (snowRaf) window.cancelAnimationFrame(snowRaf);
    snowRaf = 0;
    if (snowCtx && snowCanvas) {
      snowCtx.clearRect(0, 0, snowW, snowH);
    }
  }

  function applyTheme() {
    var active = inSeason(new Date());
    if (active) {
      root.classList.add("christmas");
      startSnow();
    } else {
      root.classList.remove("christmas");
      stopSnow();
    }
  }

  function scheduleBoundary() {
    var now = new Date();
    var next = new Date(now.getFullYear(), now.getMonth(), now.getDate() + 1, 0, 0, 3);
    var wait = Math.max(1000, next.getTime() - now.getTime());
    window.setTimeout(function () {
      applyTheme();
      scheduleBoundary();
    }, wait);
  }

  /* Set the class before first paint; the snowfall canvas is added to the DOM
     when the parser reaches it. */
  applyTheme();
  document.addEventListener("DOMContentLoaded", function () {
    if (root.classList.contains("christmas")) startSnow();
  });
  scheduleBoundary();
})();
