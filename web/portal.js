(function () {
  "use strict";
  const $ = (id) => document.getElementById(id),
    qa = (s, r = document) => Array.from(r.querySelectorAll(s));
  let portalReady = false, pageLoading = false, settingsSaving = false, deckScript = null;
  let lastPreview = 0, lastOverviewBambu = 0;
  const activePage = () => document.querySelector(".page.active")?.dataset.page;
  let printerAvailable = false;
  let printerConfigLoaded = false;
  let config = null,
    dirty = false,
    previewBusy = false,
    toastTimer = 0,
    populating = false,
    dragPayload = null;
  function esc(v) {
    return String(v == null ? "" : v).replace(
      /[&<>"']/g,
      (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" })[c],
    );
  }
  function fmtBytes(n) {
    n = Number(n) || 0;
    return n > 1048576 ? (n / 1048576).toFixed(1) + " MB" : Math.round(n / 1024) + " KB";
  }
  function fmtUptime(s) {
    s = Number(s) || 0;
    const d = Math.floor(s / 86400);
    s %= 86400;
    const h = Math.floor(s / 3600);
    const m = Math.floor((s % 3600) / 60);
    return (d ? d + "d " : "") + h + "h " + m + "m";
  }
  function showToast(message, error) {
    const t = $("toast");
    t.textContent = message;
    t.className = "toast show" + (error ? " error" : "");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => (t.className = "toast"), error ? 6000 : 4200);
  }
  // Deck and extension pages share the same notification timer.
  window.tactulaToast = showToast;
  // The ESP32 serves one HTTP request at a time. Do not enqueue periodic
  // reads while an interactive request (including the lazy dashboard) is in flight.
  let pendingRequests = 0;
  function beginRequest() {
    pendingRequests++;
    return () => { pendingRequests--; };
  }
  const requestBusy = () => pendingRequests > 0;
  window.tactulaBeginRequest = beginRequest;
  window.tactulaRequestBusy = requestBusy;
  async function getJson(url, options) {
    const done = beginRequest();
    try {
      const r = await fetch(url, options);
      let data = {};
      try {
        data = await r.json();
      } catch (e) {}
      if (!r.ok) throw new Error(data.message || data.error || "Request failed: " + r.status);
      return data;
    } finally { done(); }
  }

  const scanoutHold = $("scanoutHold");
  const scanoutReplay = $("scanoutReplay");
  const renderOnly = $("renderOnly");
  const partialScanout = $("partialScanout");
  const cpuScanout = $("cpuScanout");
  const pauseSnapshots = $("pauseSnapshots");
  const scanoutTestButtons = [scanoutHold, scanoutReplay, renderOnly, partialScanout, cpuScanout, pauseSnapshots].filter(Boolean);
  function setScanoutTestsDisabled(disabled) {
    scanoutTestButtons.forEach((button) => { button.disabled = disabled; });
  }
  const scanoutStop = $("scanoutStop");
  let scanoutTimer = null, scanoutRequestBusy = false;
  async function runScanoutTest(mode) {
    if (scanoutRequestBusy) return;
    scanoutRequestBusy = true;
    scanoutStop.disabled = true;
    const status = $("scanoutHoldStatus");
    const snapshots = mode === "snapshots";
    setScanoutTestsDisabled(true);
    try {
      await getJson("/api/deck/scanout-hold", {
        method: "POST",
        body: new URLSearchParams({ mode, replay: mode === "replay" ? "1" : "0" }),
      });
      status.textContent = snapshots
        ? "Leave the dashboard idle and watch for flashes. Live updates continue."
        : mode === "render-only"
        ? "Watch for flashes while the displayed picture stays still and the dashboard keeps rendering."
        : mode === "cpu-scanout"
        ? "Watch for flashes while the dashboard stays live. Normal scanout resumes in 2 minutes."
        : mode === "partial-scanout"
        ? "Watch for flashes on the same page. Full-frame scanout resumes automatically."
        : "Watch the screen for a flash. The dashboard will resume automatically.";
      clearTimeout(scanoutTimer);
      scanoutTimer = setTimeout(() => {
        scanoutTimer = null;
        status.textContent = "Display test finished.";
        setScanoutTestsDisabled(false);
      }, snapshots || mode === "cpu-scanout" ? 120000 : 60000);
    } catch (error) {
      status.textContent = error.message;
      setScanoutTestsDisabled(false);
    } finally {
      scanoutRequestBusy = false;
      scanoutStop.disabled = false;
    }
  }
  scanoutStop.addEventListener("click", async () => {
    if (scanoutRequestBusy) return;
    scanoutRequestBusy = true;
    scanoutStop.disabled = true;
    setScanoutTestsDisabled(true);
    try {
      await getJson("/api/deck/scanout-hold", {
        method: "POST", body: new URLSearchParams({mode: "stop"})
      });
      clearTimeout(scanoutTimer);
      scanoutTimer = null;
      $("scanoutHoldStatus").textContent = "Normal display operation requested.";
    } catch (error) {
      $("scanoutHoldStatus").textContent = error.message;
    } finally {
      scanoutRequestBusy = false;
      scanoutStop.disabled = false;
      setScanoutTestsDisabled(scanoutTimer !== null);
    }
  });
  scanoutHold.addEventListener("click", () => runScanoutTest("hold"));
  scanoutReplay.addEventListener("click", () => runScanoutTest("replay"));
  renderOnly.addEventListener("click", () => runScanoutTest("render-only"));
  cpuScanout?.addEventListener("click", () => runScanoutTest("cpu-scanout"));
  partialScanout?.addEventListener("click", () => runScanoutTest("partial-scanout"));
  pauseSnapshots.addEventListener("click", () => runScanoutTest("snapshots"));

  let p4DiagnosticsAvailable = false;
  let p4DiagnosticsBusy = false;
  async function refreshP4Diagnostics(body) {
    if (!debugModeEnabled || !p4DiagnosticsAvailable || p4DiagnosticsBusy) return;
    p4DiagnosticsBusy = true;
    const select = $("p4DiagnosticsMode");
    select.disabled = $("p4DiagRefresh").disabled = $("p4DiagReset").disabled = true;
    try {
      const data = await getJson("/api/p4/diagnostics", body ? {
        method: "POST", body: new URLSearchParams(body)
      } : { cache: "no-store" });
      select.value = data.mode;
      $("p4DiagLate").textContent = data.lateFrames;
      $("p4DiagUnderruns").textContent = data.underruns;
      $("p4DiagGap").textContent = (data.worstGapUs / 1000).toFixed(3) + " ms";
      const seconds = Math.floor(data.elapsedMs / 1000);
      $("p4DiagElapsed").textContent = Math.floor(seconds / 60) + "m " + seconds % 60 + "s";
      $("p4DiagStatus").textContent = "Counters reset on mode change. Refresh manually after the test.";
    } catch (error) {
      $("p4DiagStatus").textContent = error.message;
    } finally {
      select.disabled = $("p4DiagRefresh").disabled = $("p4DiagReset").disabled = false;
      p4DiagnosticsBusy = false;
    }
  }
  $("p4DiagnosticsMode").addEventListener("change", (e) => refreshP4Diagnostics({mode: e.target.value}));
  $("p4DiagRefresh").addEventListener("click", () => refreshP4Diagnostics());
  $("p4DiagReset").addEventListener("click", () => refreshP4Diagnostics({reset: "1"}));

  let debugModeEnabled = false;
  let debugLogsAvailable = false;
  let debugLogsPaused = false;
  let debugLogsReading = false;
  let debugLogCursor = 0;
  let debugLogDecoder = new TextDecoder();
  const debugMode = $("debugMode");
  const debugModeHint = $("debugModeHint");
  const debugModeRetry = $("debugModeRetry");
  const debugLogStatus = $("debugLogsStatus");
  const debugLogOutput = $("debugLogsOutput");

  function updateDebugVisibility() {
    $("debugLogViewer").classList.toggle("hidden", !debugModeEnabled || !debugLogsAvailable);
    $("p4DiagnosticsCard").classList.toggle("hidden", !debugModeEnabled || !p4DiagnosticsAvailable);
    if (debugModeEnabled && p4DiagnosticsAvailable &&
        document.querySelector(".page.active")?.dataset.page === "debug") refreshP4Diagnostics();
  }

  async function loadDebugStatus() {
    debugMode.disabled = true;
    debugModeRetry.classList.add("hidden");
    debugModeHint.textContent = "Checking debug mode…";
    try {
      const state = await getJson("/api/debug", {
        cache: "no-store", signal: AbortSignal.timeout(5000),
      });
      debugModeEnabled = state.enabled;
      debugLogsAvailable = state.available;
      debugMode.checked = debugModeEnabled;
      debugMode.disabled = false;
      updateDebugVisibility();
      debugModeHint.textContent = state.enabled && !state.available
        ? "Running without log capture. The device could not allocate the log buffer."
        : state.enabled
          ? "Log capture is on. Turning it off restarts the device."
          : "Turn on Debug mode to capture live logs. The device will restart.";
      if (debugLogsAvailable) readDebugLogs();
    } catch {
      debugModeHint.textContent = "Could not read debug mode.";
      debugModeRetry.classList.remove("hidden");
    }
  }
  debugModeRetry.addEventListener("click", loadDebugStatus);

  debugMode.addEventListener("change", async () => {
    const enabled = debugMode.checked;
    debugMode.disabled = true;
    try {
      const response = await getJson("/api/debug", {
        method: "POST",
        body: new URLSearchParams({ enabled: enabled ? "1" : "0" }),
      });
      if (!response.restarting) {
        await loadDebugStatus();
        return;
      }
      debugModeHint.textContent = "Restarting…";
      for (let attempt = 0; attempt < 20; ++attempt) {
        await new Promise((resolve) => setTimeout(resolve, 1500));
        try {
          const state = await getJson("/api/debug", {
            cache: "no-store", signal: AbortSignal.timeout(1500),
          });
          if (state.enabled === enabled) {
            try { localStorage.setItem("sn_page", "logs"); } catch {}
            location.reload();
            return;
          }
        } catch {}
      }
      debugModeHint.textContent = "Waiting for the device. Retry when it is online.";
      debugModeRetry.classList.remove("hidden");
    } catch (e) {
      debugMode.checked = debugModeEnabled;
      debugMode.disabled = false;
      showToast(e.message, true);
    }
  });

  async function readDebugLogs() {
    if (!portalReady || requestBusy() || !debugModeEnabled || !debugLogsAvailable || debugLogsPaused || debugLogsReading || document.hidden ||
        document.querySelector(".page.active")?.dataset.page !== "debug") return;
    debugLogsReading = true;
    try {
      const r = await fetch("/api/debug/logs?after=" + debugLogCursor, { cache: "no-store" });
      if (!r.ok) throw new Error("Logs unavailable");
      const cursor = Number(r.headers.get("X-Log-Cursor"));
      const bytes = await r.arrayBuffer();
      if (cursor < debugLogCursor) {
        debugLogOutput.textContent = "";
        debugLogDecoder = new TextDecoder();
      }
      debugLogCursor = cursor;
      if (bytes.byteLength) {
        const nearBottom = debugLogOutput.scrollHeight - debugLogOutput.scrollTop -
            debugLogOutput.clientHeight < 24;
        const text = debugLogDecoder.decode(bytes, { stream: true });
        debugLogOutput.textContent = (debugLogOutput.textContent + text).slice(-24 * 1024);
        if (nearBottom) debugLogOutput.scrollTop = debugLogOutput.scrollHeight;
      }
      debugLogStatus.textContent = debugLogsPaused ? "Paused" : "Live";
    } catch {
      debugLogStatus.textContent = "Connection lost. Retrying…";
    } finally {
      debugLogsReading = false;
    }
  }

  $("debugLogsPause").addEventListener("click", (e) => {
    debugLogsPaused = !debugLogsPaused;
    e.currentTarget.textContent = debugLogsPaused ? "Resume" : "Pause";
    e.currentTarget.setAttribute("aria-pressed", String(debugLogsPaused));
    debugLogStatus.textContent = debugLogsPaused ? "Paused" : "Connecting…";
    if (!debugLogsPaused) readDebugLogs();
  });
  setInterval(readDebugLogs, 2000);

  // Firmware changes are detected through the existing 2-second status poll.
  // Allow 30 seconds for OTA reboot, then reload only while the API is online.
  let observedFirmwareVersion = null;
  let previousUptime = null;
  let awaitingOtaRestart = false;
  let otaReloadNotBefore = 0;
  function waitForOtaRestart() {
    if (awaitingOtaRestart) return;
    awaitingOtaRestart = true;
    otaReloadNotBefore = Date.now() + 30000;
  }

  // Native browser HTTP Basic Auth; no cookies or custom login flow.
  async function loadAuthStatus() {
    try {
      const info = await getJson("/api/auth");
      $("authState").textContent = info.enabled
        ? "Password protection is enabled."
        : "Password protection is disabled (default).";
      $("authSet").textContent = info.enabled ? "Change password" : "Enable authentication";
      $("authDisable").classList.toggle("hidden", !info.enabled);
      $("devicePinState").textContent = info.devicePinEnabled ? "Device PIN is set." : "Device PIN is not set (default).";
      $("devicePinSet").textContent = info.devicePinEnabled ? "Change PIN" : "Set PIN";
      $("devicePinClear").classList.toggle("hidden", !info.devicePinEnabled);
      $("widgetPinState").textContent = info.widgetPinEnabled ? "Dashboard PIN is set." : "Dashboard PIN is not set.";
      $("widgetPinSet").textContent = info.widgetPinEnabled ? "Change PIN" : "Set PIN";
      $("widgetPinClear").classList.toggle("hidden", !info.widgetPinEnabled);
      $("editorPolicy").value = String(info.editorPolicy ?? 0);
      $("quickPolicy").value = String(info.quickPolicy ?? 1);
      $("lockSeconds").value = String(info.lockSeconds ?? 0);
      $("quickGraceSeconds").value = String(info.quickGraceSeconds ?? 120);
    } catch (e) {
      showToast("Could not load security settings: " + e.message, true);
    }
  }

  $("dashboardSecuritySave").addEventListener("click", async () => {
    $("dashboardSecuritySave").disabled = true;
    try {
      await getJson("/api/auth", {method:"POST",body:new URLSearchParams({
        action:"set_dashboard_policy", editorPolicy:$("editorPolicy").value,
        quickPolicy:$("quickPolicy").value, lockSeconds:$("lockSeconds").value,
        quickGraceSeconds:$("quickGraceSeconds").value
      })});
      showToast("Dashboard security saved.");
      await loadAuthStatus();
    } catch (e) {
      showToast(e.message, true);
    } finally {
      $("dashboardSecuritySave").disabled = false;
    }
  });

  $("authSet").addEventListener("click", async () => {
    const password = $("authPassword").value;
    if (password.length < 8 || password.length > 64) {
      showToast("Password must be 8 to 64 characters.", true);
      return;
    }
    $("authSet").disabled = true;
    try {
      await getJson("/api/auth", {
        method: "POST",
        body: new URLSearchParams({ action: "set", password }),
      });
      $("authPassword").value = "";
      // A full-page navigation reliably triggers the browser's native Basic
      // Auth prompt after enabling or changing the password.
      location.reload();
    } catch (e) {
      showToast(e.message, true);
    } finally {
      $("authSet").disabled = false;
    }
  });

  $("authDisable").addEventListener("click", async () => {
    if (!confirm("Disable password protection for the Tactula web portal?")) return;
    $("authDisable").disabled = true;
    try {
      await getJson("/api/auth", {
        method: "POST",
        body: new URLSearchParams({ action: "disable" }),
      });
      $("authPassword").value = "";
      await loadAuthStatus();
      showToast("Authentication disabled.");
    } catch (e) {
      showToast(e.message, true);
    } finally {
      $("authDisable").disabled = false;
    }
  });

  $("devicePinSet").addEventListener("click", async () => {
    const pin = $("devicePin").value, confirmPin = $("devicePinConfirm").value;
    if (!/^[0-9]{4,8}$/.test(pin) || pin !== confirmPin) {
      showToast("Enter a matching 4 to 8 digit PIN.", true);
      return;
    }
    $("devicePinSet").disabled = true;
    try {
      await getJson("/api/auth", {method:"POST",body:new URLSearchParams({action:"set_device_pin",pin,confirmPin})});
      await loadAuthStatus();
      showToast("Device PIN saved.");
    } catch (e) { showToast(e.message, true); }
    finally {
      $("devicePin").value = $("devicePinConfirm").value = "";
      $("devicePinSet").disabled = false;
    }
  });
  $("devicePinClear").addEventListener("click", async () => {
    if (!confirm("Remove the device PIN? Touchscreen firmware installation will no longer require it.")) return;
    $("devicePinClear").disabled = true;
    try {
      await getJson("/api/auth", {method:"POST",body:new URLSearchParams({action:"clear_device_pin"})});
      await loadAuthStatus();
      showToast("Device PIN removed.");
    } catch (e) { showToast(e.message, true); }
    finally {
      $("devicePin").value = $("devicePinConfirm").value = "";
      $("devicePinClear").disabled = false;
    }
  });

  $("widgetPinSet").addEventListener("click", async () => {
    const pin = $("widgetPin").value, confirmPin = $("widgetPinConfirm").value;
    if (!/^[0-9]{4,8}$/.test(pin) || pin !== confirmPin) {
      showToast("Enter a matching 4 to 8 digit PIN.", true);
      return;
    }
    $("widgetPinSet").disabled = true;
    try {
      await getJson("/api/auth", {method:"POST",body:new URLSearchParams({action:"set_widget_pin",pin,confirmPin})});
      await loadAuthStatus();
      showToast("Dashboard PIN saved.");
    } catch (e) { showToast(e.message, true); }
    finally {
      $("widgetPin").value = $("widgetPinConfirm").value = "";
      $("widgetPinSet").disabled = false;
    }
  });
  $("widgetPinClear").addEventListener("click", async () => {
    if (!confirm("Remove the dashboard PIN? Protected widgets and the editor will remain locked until a new PIN is configured.")) return;
    $("widgetPinClear").disabled = true;
    try {
      await getJson("/api/auth", {method:"POST",body:new URLSearchParams({action:"clear_widget_pin"})});
      await loadAuthStatus();
      showToast("Dashboard PIN removed.");
    } catch (e) { showToast(e.message, true); }
    finally {
      $("widgetPin").value = $("widgetPinConfirm").value = "";
      $("widgetPinClear").disabled = false;
    }
  });

  function applyTheme() {
    const mode = document.documentElement.dataset.mode || "dark",
      accent = document.documentElement.dataset.accent || "purple";
    qa("[data-mode-choice]").forEach((b) => b.classList.toggle("on", b.dataset.modeChoice === mode));
    qa("[data-accent-choice]").forEach((b) => b.classList.toggle("on", b.dataset.accentChoice === accent));
    const meta = document.querySelector('meta[name="theme-color"]');
    if (meta) meta.content = mode === "dark" ? "#0c1019" : "#f5f6fb";
  }
  qa("[data-mode-choice]").forEach((b) =>
    b.addEventListener("click", () => {
      document.documentElement.dataset.mode = b.dataset.modeChoice;
      localStorage.setItem("sn_mode", b.dataset.modeChoice);
      applyTheme();
    }),
  );
  qa("[data-accent-choice]").forEach((b) =>
    b.addEventListener("click", () => {
      document.documentElement.dataset.accent = b.dataset.accentChoice;
      localStorage.setItem("sn_accent", b.dataset.accentChoice);
      applyTheme();
    }),
  );
  applyTheme();

  function activeForm() {
    const page = document.querySelector(".page.active");
    return page ? page.querySelector(".portal-form") : null;
  }
  function updateSaveBar() {
    const f = activeForm(), page = document.querySelector(".page.active");
    const onHaPage = page?.dataset.page === "homeassistant";
    const header = page?.querySelector(".page-header");
    const bar = $("saveBar");
    // Keep one save/revert node and its handlers. Whole-page settings mount
    // beside their heading; independently saved HA/MQTT cards remain scoped.
    const show = !!f && !onHaPage && !!header;
    if (show && bar.parentElement !== header) header.append(bar);
    bar.classList.toggle("hidden", !show);
    const mqttHint = $("mqttUnsavedHint");
    if (mqttHint) mqttHint.textContent = dirty && onHaPage ? "Unsaved MQTT changes" : "Settings saved";
    if (!f) return;
    $("saveBtnText").textContent = settingsSaving ? "Saving…" : f.dataset.saveLabel || "Save settings";
    $("saveMeta").classList.toggle("clean", !dirty);
    $("saveMeta").querySelector(".txt").textContent = dirty ? "Unsaved changes" : "All saved";
  }
  async function ensureDeckScript() {
    if (!config?.deck) return false;
    if (!deckScript) {
      deckScript = new Promise((resolve, reject) => {
        const script = document.createElement("script");
        script.src = "/deck.js";
        script.onload = resolve;
        script.onerror = () => { script.remove(); reject(new Error("Could not load dashboard editor. Open this page again to retry.")); };
        document.head.appendChild(script);
      }).catch(error => { deckScript = null; throw error; });
    }
    await deckScript;
    if (window.tactulaDeckPage) await window.tactulaDeckPage();
    return true;
  }
  async function loadPageData(name) {
    if (["deck", "icons", "homeassistant"].includes(name)) await ensureDeckScript();
    if (activePage() !== name) return;
    if (name === "overview") {
      if (!document.hidden && !awaitingOtaRestart) await refreshPreview(true);
      if (activePage() === name) await refreshOverviewBambuConnection(true);
      if (activePage() === name) await refreshNativeConnections();
    } else if (name === "debug") await loadDebugStatus();
    else if (name === "maintenance") { await refreshFirmwareUpdateStatus(); if (activePage() === name) await refreshNvsStorage(); }
    else if (name === "wallpapers") { await dailyStatus(); if (activePage() === name) await wallStatus(); }
    else if (name === "icons") await loadBedroomIcons();
    else if (name === "storage") await loadStorageStatus();
    else if (name === "security") await loadAuthStatus();
    else if (name === "light") {
      const c = await getJson("/api/config?t=" + Date.now());
      fillPageReturn(c.pageReturn);
    }
    else if (name === "printer") await refreshPrinter();
    else if (name === "modules") await openExtensionPage();
    else if (name.startsWith("module-")) await renderNativeMenu(name);
    else if (["sounds", "notifications", "clock"].includes(name)) {
      await loadAudio();
      if (timerCompanionPaired) await loadTimerSounds();
      if (name === "clock" && !$("timerLocalRow").classList.contains("hidden")) await loadTimerLocalSounds();
    }
  }
  async function showPage(name, initialLoad = false) {
    if ((!portalReady && !initialLoad) || pageLoading || settingsSaving) return false;
    if (name === "printer" && !printerAvailable) return false;
    if (name === "modules" && !nativeAvailable) return false;
    const current = document.querySelector(".page.active")?.dataset.page;
    if (current !== name && dirty) {
      if (!confirm("Discard unsaved changes on this page?")) return false;
      if (!(await loadConfig())) return false;
    }
    if (name !== "hardware") stopLedPreview();
    if(current!==name&&current?.startsWith("module-")){const entry=nativeMenuPages.get(current);if(entry?.cleanup){entry.cleanup();entry.cleanup=null;}}
    qa(".page").forEach((p) => p.classList.toggle("active", p.dataset.page === name));
    qa(".nav-item").forEach((b) => b.classList.toggle("active", b.dataset.nav === name));
    const button = document.querySelector('.nav-item[data-nav="' + name + '"]');
    // The MDI navigation icon may contain a private-use glyph. Read only the visible label.
    const label = button?.querySelector(":scope > span:not(.nav-icon):not([aria-hidden=true])");
    $("crumb").textContent = label?.textContent.replace(/\s+/g, " ").trim() || "tactula";
    document.documentElement.classList.remove("nav-open");
    $("navToggle").setAttribute("aria-expanded", "false");
    updateSaveBar();
    try {
      localStorage.setItem("sn_page", name);
    } catch (e) {}
    pageLoading = true;
    try { await loadPageData(name); }
    catch (e) { showToast(e.message, true); }
    finally { pageLoading = false; }
    return true;
  }
  qa(".nav-item").forEach((b) =>
    b.addEventListener("click", () => showPage(b.dataset.nav)),
  ); /* cross links inside card text, such as "see the Display page". Nothing listens for the hash, so without this they only changed the URL. */
  document.addEventListener("click", (e) => {
    const a = e.target.closest("a[data-page]");
    if (!a) return;
    e.preventDefault();
    showPage(a.dataset.page);
  });
  $("navToggle").addEventListener("click", () => {
    const open = document.documentElement.classList.toggle("nav-open");
    $("navToggle").setAttribute("aria-expanded", open ? "true" : "false");
  });
  $("navScrim").addEventListener("click", () =>
    showPage(document.querySelector(".nav-item.active").dataset.nav),
  );

  function markDirty(event) {
    if (populating || event?.target?.id === "audioFile") return;
    dirty = true;
    updateSaveBar();
  }
  qa(".portal-form").forEach((f) => {
    f.addEventListener("input", markDirty);
    f.addEventListener("change", markDirty);
    f.addEventListener("submit", (e) => e.preventDefault());
  });
  window.addEventListener("beforeunload", (e) => {
    if (!dirty) return;
    e.preventDefault();
    e.returnValue = "";
  });
  function setVal(id, value) {
    const e = $(id);
    if (e) e.value = value == null ? "" : value;
  }
  function setCheck(id, value) {
    const e = $(id);
    if (e) e.checked = !!value;
  }
  function updateRangeLabels() {
    const pct = (id) => Math.round((Number($(id).value) * 100) / 255) + "%";
    $("brightnessVal").textContent = pct("brightness");
    $("nightBrightnessVal").textContent = pct("nightBrightness");
    $("nightWakeLevelVal").textContent = pct("nightWakeLevel");
    $("ledBrightnessVal").textContent = pct("ledBrightness");
    $("ledNightBrightnessVal").textContent = pct("ledNightBrightness");
    $("tactulaRadiusVal").textContent = $("tactulaRadius").value + " px";
    $("tactulaPaddingVal").textContent = $("tactulaPadding").value + " px";
    $("glassTintVal").textContent = $("glassTint").value + "%";
    $("glassBlurVal").textContent = $("glassBlur").value === "0" ? "Off" : $("glassBlur").value + " px";
    $("glassDimVal").textContent = $("glassDim").value + "%";
    $("glassOnVal").textContent = $("glassOn").value + "%";
    $("sleepDimVal").textContent = $("sleepDim").value + "%";
    $("hapticStrengthVal").textContent = $("hapticStrength").value + "%";
    $("hapticMsVal").textContent = $("hapticMs").value + " ms";
    $("audioVolumeVal").textContent = $("audioVolume").value + "%";
  }
  [
    "brightness",
    "nightBrightness",
    "nightWakeLevel",
    "ledBrightness",
    "ledNightBrightness",
    "tactulaRadius",
    "tactulaPadding",
    "glassTint",
    "glassBlur",
    "glassDim",
    "glassOn",
    "sleepDim",
    "hapticStrength",
    "hapticMs",
    "audioVolume",
  ].forEach((id) => $(id).addEventListener("input", updateRangeLabels));
  const tactulaPaletteIds = { ocean: [6, 8], ember: [7, 9], amethyst: [10, 13], forest: [11, 14], graphite: [12, 15] };
  const modernThemeIds = Object.values(tactulaPaletteIds).flat();
  const glassThemeIds = Object.values(tactulaPaletteIds).map(ids => ids[1]);
  function updateGlassFields() {
    const theme = $("theme").value;
    const tactula = theme === "3";
    const modern = modernThemeIds.includes(Number(theme));
    const glass = glassThemeIds.includes(Number(theme));
    $("glassLook").classList.toggle("hidden", theme !== "2" && !tactula && !glass);
    $("tactulaLook").classList.toggle("hidden", !tactula);
    // P4 modern Glass is live transparency, not the legacy full-page frost bake.
    $("glassBlurField").classList.toggle("hidden", tactula || modern);
    $("glassAutoTextField").classList.toggle("hidden", modern);
    $("glassLookTitle").textContent = tactula ? "Tactula glass look" : "Glass look";
  }
  $("theme").addEventListener("change", updateGlassFields);
  function updateModernTheme() {
    const ids = tactulaPaletteIds[$("tactulaPalette").value] || tactulaPaletteIds.ocean;
    const glass = $("tactulaGlass").checked;
    $("theme").value = String(ids[glass ? 1 : 0]);
    $("theme").dispatchEvent(new Event("change", { bubbles: true }));
  }
  $("tactulaPalette").addEventListener("change", updateModernTheme);
  $("tactulaGlass").addEventListener("change", updateModernTheme);
  // Animations: the presets as touch, on/off, page, card (as on the deck);
  // switching to Custom starts from the preset that was chosen.
  const FX_SETS = [[0, 0, 0, 0], [1, 1, 1, 1], [2, 2, 2, 2], [3, 3, 3, 3], [4, 4, 4, 1]];
  const FX_IDS = ["fxTouch", "fxToggle", "fxPage", "fxCard"];
  let fxPreset = 0;
  function updateFxFields() {
    const v = Number($("tileFx").value);
    if (v === 5 && !populating) FX_SETS[fxPreset].forEach((x, i) => setVal(FX_IDS[i], x));
    if (v < 5) fxPreset = v;
    $("fxCustom").classList.toggle("hidden", v !== 5);
  }
  $("tileFx").addEventListener("change", updateFxFields);
  for (let h = 0; h < 24; h++) $("dailyHour").add(new Option(String(h).padStart(2, "0") + ":00", h));
  let wallpaperSdMounted = false;
  function updateDailyFields() {
    const source = $("wallSource").value;
    const curated = source === "3";
    $("dailyFields").classList.toggle("hidden", source === "0");
    $("spotlightSourceField").classList.toggle("hidden", curated);
    $("dailyMirror").disabled = curated || source === "0";
    $("companionGalleryHint").classList.toggle("hidden", !curated);
    $("dailyOrient").disabled = curated;
    $("dailyCount").closest(".field").classList.toggle("hidden", curated && wallpaperSdMounted);
    $("dailyMax").closest(".field").classList.toggle("hidden", curated);
    $("dailyHour").closest(".field").classList.toggle("hidden", curated && wallpaperSdMounted);
    $("dailyFetch").textContent = curated && wallpaperSdMounted ? "Synchronise now" : "Download now";
    $("companionGalleryHint").textContent = "Pair in Home Assistant and assign galleries. The server is discovered automatically." + (wallpaperSdMounted ? " All assigned pictures are downloaded to the microSD card." : " Internal storage uses a limited cache.");
  }
  $("wallSource").addEventListener("change", updateDailyFields);
  function updateNightFields() {
    $("nightScheduleFields").classList.toggle("hidden", !$("nightEnabled").checked);
  }
  $("nightEnabled").addEventListener("change", updateNightFields);
  function updateSleepFields() {
    $("sleepDimField").classList.toggle("hidden", $("sleepMode").value !== "dim");
    $("sleepFrameFields").classList.toggle("hidden", $("sleepMode").value !== "frame");
  }
  $("sleepMode").addEventListener("change", updateSleepFields);
  function updateNightWakeFields() {
    $("nightWakeFields").classList.toggle("hidden", !$("nightWake").checked);
  }
  $("nightWake").addEventListener("change", updateNightWakeFields);
  let timerSounds = [], timerCompanionPaired = false, timerSoundEpoch = 0, timerSoundBusy = false;
  function updateTimerCompanion(paired) {
    const changed = timerCompanionPaired !== paired;
    timerCompanionPaired = paired;
    $("companionAudioLibrary").classList.toggle("hidden", !paired);
    $("timerCompanionField").classList.toggle("hidden", !paired || !$("timerRemote").checked);
    if (!paired && changed) {
      ++timerSoundEpoch;
      timerSounds = [];
      renderCompanionAudio();
      $("timerSoundChoice").replaceChildren(new Option("Custom URL / current sound", ""));
      $("timerSoundStatus").textContent = "";
    }
    if (changed && paired && ["clock","sounds","notifications"].includes(document.querySelector(".page.active")?.dataset.page))
      loadTimerSounds();
  }
  $("timerRemote").addEventListener("change", () => {
    updateTimerCompanion(timerCompanionPaired);
    if (timerCompanionPaired && $("timerRemote").checked) loadTimerSounds();
  });
  async function loadTimerSounds() {
    if (!timerCompanionPaired || timerSoundBusy) return;
    const epoch = timerSoundEpoch;
    const button = $("timerSoundRefresh"), status = $("timerSoundStatus"), choice = $("timerSoundChoice");
    timerSoundBusy = true;
    button.disabled = true; status.textContent = "Loading Companion sounds...";
    $("companionAudioStatus").textContent = status.textContent;
    try {
      const result = [];
      for (let page = 0; page < 9; page++) {
        const data = await getJson("/api/companion/sounds?page=" + page);
        if (epoch !== timerSoundEpoch) return;
        if (data.version !== 1 || data.page !== page || !Array.isArray(data.sounds)) throw Error("Invalid sound catalogue");
        for (const item of data.sounds) {
          if (typeof item.url === "string" && item.url.startsWith("media-source://media_source/local/tactula-sounds/") &&
              typeof item.name === "string" && Number.isInteger(item.duration_ms) && item.duration_ms >= 0 && item.duration_ms <= 10800000)
            result.push(item);
        }
        if (!data.more) break;
      }
      timerSounds = result;
      renderCompanionAudio();
      choice.replaceChildren(new Option("Custom URL / current sound", ""));
      for (const sound of result) choice.add(new Option(sound.name + " · " + sound.format + (sound.duration_ms ? " · " + (sound.duration_ms/1000).toFixed(2) + " s" : ""), sound.url));
      choice.value = result.some(x => x.url === $("timerMedia").value) ? $("timerMedia").value : "";
      status.textContent = result.length ? result.length + " sounds available" : "No sounds uploaded yet";
      $("companionAudioStatus").textContent = status.textContent;
    } catch (e) {
      if (epoch === timerSoundEpoch) { status.textContent = e.message + " You can still enter a custom URL."; $("companionAudioStatus").textContent = status.textContent; }
    } finally {
      timerSoundBusy = false;
      button.disabled = false;
      if (epoch !== timerSoundEpoch && timerCompanionPaired &&
          ["clock","sounds","notifications"].includes(document.querySelector(".page.active")?.dataset.page)) loadTimerSounds();
    }
  }
  $("timerSoundRefresh").addEventListener("click", loadTimerSounds);
  $("companionAudioRefresh").addEventListener("click", async () => {
    try { await getJson("/api/companion/sounds/refresh", {method:"POST"}); } catch (e) { showToast(e.message, true); }
    loadTimerSounds();
  });
  function renderCompanionAudio() {
    $("companionAudioFiles").innerHTML = timerSounds.map(item =>
      '<div class="audio-file"><span class="audio-file-name"><b>' + esc(item.name) +
      '</b><small>' + esc(item.alias || item.format || "") + '</small></span>' +
      '<button type="button" class="btn" data-audio-remote="' + esc(item.url) + '">Play via HA</button></div>').join("");
    $("audioRemoteFiles").replaceChildren(
      ...audioFiles.filter(f => !f.error).map(f => new Option(f.name, f.name)),
      ...timerSounds.map(f => new Option("Companion: " + f.name, f.url)));
  }
  $("timerSoundChoice").addEventListener("change", () => {
    const item = timerSounds.find(x => x.url === $("timerSoundChoice").value);
    if (!item) return;
    setVal("timerMedia", item.url);
    setVal("timerDurationMs", item.duration_ms);
    markDirty();
  });
  $("timerMedia").addEventListener("input", () => {
    $("timerSoundChoice").value = "";
    const field = $("timerMedia");
    const match = field.value.match(/#tactula-duration-ms=(\d+)$/);
    if (match && Number(match[1]) > 0 && Number(match[1]) <= 10800000) {
      setVal("timerDurationMs", Number(match[1]));
      field.value = field.value.slice(0, match.index);
    } else setVal("timerDurationMs", 0);
  });
  /* Entity suggestions from the list cached on the device ("Update from HA" in Pages & tiles). */
  document.addEventListener("focusin", (e) => {
    if (e.target.matches?.("input[list=presenceList], input[list=ledEntityList], input[list=frameWeatherList], input[list=timerPlayerList], input[list=ttsProviderList]")) loadEntityLists();
  });
  let entityListsLoaded = false;
  async function loadEntityLists() {
    if (entityListsLoaded) return;
    entityListsLoaded = true;
    try {
      const r = await getJson("/api/ha/entities");
      const fill = (id, domains) =>
        ($(id).innerHTML = (r.entities || [])
          .filter((e) => domains.includes(e.id.split(".")[0]))
          .map((e) => '<option value="' + e.id + '">' + (e.name || "").replace(/[<&"]/g, "") + "</option>")
          .join(""));
      fill("presenceList", ["binary_sensor", "person", "device_tracker", "input_boolean", "switch"]);
      fill("ledEntityList", ["input_boolean", "input_number", "light"]);
      fill("frameWeatherList", ["weather"]);
      fill("timerPlayerList", ["media_player"]);
      fill("ttsProviderList", ["tts"]);
    } catch (e) {
      entityListsLoaded = false;
    }
  }
  function updateLedFields() {
    $("ledFields").classList.toggle("hidden", !$("ledEnabled").checked);
    $("ledNightFields").classList.toggle("hidden", !$("ledNightEnabled").checked);
  }
  /* Live LED preview: the slider drives the real LED while the page is open, so
   a brightness is chosen by looking at the LED rather than by saving and
   re-saving. The device forgets the preview on the next save or on stop. */
  let ledPreviewTimer = null,
    ledPreviewOn = false;
  function sendLedPreview() {
    const fd = new FormData();
    if ($("ledEnabled").checked) fd.append("ledEnabled", "1");
    fd.append("ledPin", $("ledPin").value);
    fd.append("ledBrightness", $("ledBrightness").value);
    ledPreviewOn = true;
    fetch("/led/preview", { method: "POST", body: fd }).catch(() => {});
  }
  function queueLedPreview() {
    if (populating) return;
    clearTimeout(ledPreviewTimer);
    ledPreviewTimer = setTimeout(sendLedPreview, 120);
  }
  function stopLedPreview() {
    clearTimeout(ledPreviewTimer);
    if (!ledPreviewOn) return;
    ledPreviewOn = false;
    const fd = new FormData();
    fd.append("stop", "1");
    fetch("/led/preview", { method: "POST", body: fd }).catch(() => {});
  }
  $("ledEnabled").addEventListener("change", () => {
    updateLedFields();
    queueLedPreview();
  });
  $("ledNightEnabled").addEventListener("change", updateLedFields);
  function updateHapticFields() {
    $("hapticFields").classList.toggle("hidden", !$("hapticEnabled").checked);
  }
  $("hapticEnabled").addEventListener("change", updateHapticFields);
  $("hapticTest").addEventListener("click", async () => {
    const fd = new URLSearchParams();
    ["hapticPin", "hapticStrength", "hapticMs"].forEach((id) => fd.append(id, $(id).value));
    try {
      await getJson("/haptic/test", { method: "POST", body: fd });
    } catch (e) {
      showToast(e.message, true);
    }
  });
  ["ledBrightness", "ledPin"].forEach((id) => $(id).addEventListener("input", queueLedPreview));

  // Speaker (Sounds page): sound pickers, Test buttons, WAV files.
  function updateTimerLocalFields() {
    $("timerLocalFileField").classList.toggle("hidden", $("timerLocalRow").classList.contains("hidden") || !$("timerLocal").checked);
  }
  async function loadTimerLocalSounds(selected) {
    const select = $("timerLocalFile");
    const value = selected === undefined ? select.value : selected;
    try {
      const d = await getJson("/api/audio?t=" + Date.now());
      select.replaceChildren(new Option("Built-in chime", ""));
      for (const file of d.files || []) if (!file.error)
        select.add(new Option(file.name + " · " + (file.ms/1000).toFixed(2) + " s", file.name));
      if (value && !Array.from(select.options).some(o => o.value === value))
        select.add(new Option(value + " (missing)", value));
      select.value = value;
    } catch (e) { showToast(e.message, true); }
  }
  $("timerLocal").addEventListener("change", () => {
    updateTimerLocalFields();
    if ($("timerLocal").checked) loadTimerLocalSounds();
  });
  $("timerLocalPick").addEventListener("click", () => $("timerLocalUpload").click());
  $("timerLocalTest").addEventListener("click", () => audioTest("timer", $("timerLocalFile").value));
  $("notifyLocalTest").addEventListener("click", () => audioTest("timer", $("notifyLocalFile").value));
  $("timerLocalUpload").addEventListener("change", async e => {
    e.stopPropagation();
    const file = e.target.files[0]; e.target.value = "";
    if (!file) return;
    const name = (file.name.toLowerCase().replace(/\.wave?$/, "").replace(/[^a-z0-9._-]+/g,"-").slice(0,35) || "sound") + ".wav";
    const form = new FormData(); form.append("sound",file,name);
    const button = $("timerLocalPick"); button.disabled = true;
    try {
      await getJson("/api/audio/upload?n=" + encodeURIComponent(name), {method:"POST",body:form});
      await loadTimerLocalSounds(name);
      markDirty();
      showToast("Sound uploaded. Save date & time to select it.",false);
    } catch (err) { showToast(err.message,true); }
    finally { button.disabled = false; }
  });
  const AUDIO_PICKS = ["notifyLocalFile"];
  let audioFiles = [];
  function updateAudioFields() {
    $("audioFields").classList.toggle("hidden", !$("audioEnabled").checked);
  }
  $("audioEnabled").addEventListener("change", updateAudioFields);
  $("audioSpeakerTest").addEventListener("click", () => audioTest("timer", ""));
  const audioPickValues = () => AUDIO_PICKS.map((id) => $(id).value);
  function fillAudioPicks(values) {
    AUDIO_PICKS.forEach((id, i) => {
      const sel = $(id),
        v = values[i] || "";
      sel.innerHTML = "";
      sel.add(new Option("Built-in", ""));
      audioFiles.filter((f) => !f.error).forEach((f) => sel.add(new Option(f.name, f.name)));
      if (v && !audioFiles.some((f) => f.name === v && !f.error)) sel.add(new Option(v + " (missing)", v));
      sel.value = v;
    });
  }
  function audioFileText(f) {
    if (f.error) return f.error;
    return (
      (f.ms / 1000).toFixed(1) +
      " s, " +
      f.rate / 1000 +
      " kHz " +
      (f.channels === 2 ? "stereo" : "mono") +
      ", " +
      fmtBytes(f.size)
    );
  }
  function renderAudioFiles() {
    $("audioFiles").innerHTML = audioFiles.length
      ? audioFiles
          .map(
            (f) =>
              '<div class="audio-file"><span class="audio-file-name"><b>' +
              esc(f.name) +
              "</b><small>" +
              esc(audioFileText(f)) +
              '</small></span><span class="audio-file-btns">' +
              (f.error ? "" :
                (!String(config?.board || "").includes("jc8012p4a1c") ? '<button type="button" class="btn" data-audio-play="' + esc(f.name) + '">Local</button>' : "") +
                '<button type="button" class="btn" data-audio-remote="' + esc(f.name) + '">Play via HA</button>') +
              '<button type="button" class="btn" data-audio-del="' +
              esc(f.name) +
              '">Delete</button></span></div>',
          )
          .join("")
      : '<p class="field-hint">No sound files yet. The built-in sounds are used.</p>';
  }
  async function loadAudio(values) {
    try {
      const d = await getJson("/api/audio?t=" + Date.now());
      audioFiles = d.files || [];
      renderAudioFiles();
      if (timerCompanionPaired && !timerSounds.length && Array.isArray(d.companion)) timerSounds = d.companion;
      renderCompanionAudio();
      const was = populating;
      populating = true;
      fillAudioPicks(values || audioPickValues());
      populating = was;
      const st = d.status || {};
      $("audioState").textContent = !(config && config.audio && config.audio.enabled)
        ? "disabled"
        : st.night_mute
          ? "quiet (night)"
          : "on";
    } catch (e) {
      showToast(e.message, true);
    }
  }
  $("audioTtsTest").addEventListener("click", async () => {
    try {
      const result = await getJson("/api/audio/test", {method:"POST",body:new URLSearchParams({kind:"tts",message:$("audioTtsTestMessage").value})});
      showToast(result.message || "Speech requested.", false);
    } catch (e) { showToast(e.message,true); }
  });
  async function audioTest(kind, file) {
    const fd = new URLSearchParams({ kind: kind, vol: $("audioVolume").value });
    if (file) fd.append("file", file);
    try {
      const result = await getJson("/api/audio/test", { method: "POST", body: fd });
      if (kind === "remote") showToast(result.message || "Remote playback requested.", false);
    } catch (e) {
      showToast(e.message, true);
    }
  }
  document.addEventListener("click", async (e) => {
    const t = e.target.closest("[data-audio-test],[data-audio-play],[data-audio-remote],[data-audio-del]");
    if (!t) return;
    if (t.dataset.audioTest) {
      const k = t.dataset.audioTest,
        pick = null;
      audioTest(k, pick ? $(pick).value : "");
    } else if (t.dataset.audioRemote) {
      audioTest("remote", t.dataset.audioRemote);
    } else if (t.dataset.audioPlay) {
      audioTest("click", t.dataset.audioPlay);
    } else {
      const name = t.dataset.audioDel;
      if (!confirm("Delete " + name + "?")) return;
      try {
        const d = await getJson("/api/audio/delete", { method: "POST", body: new URLSearchParams({ n: name }) });
        showToast(d.message || "Deleted", false);
        if (config && config.audio)
          ["fileFinished", "fileError", "fileCooled"].forEach((k) => {
            if (config.audio[k] === name) config.audio[k] = "";
          });
        await loadAudio(audioPickValues().map((v) => (v === name ? "" : v)));
      } catch (err) {
        showToast(err.message, true);
      }
    }
  });
  $("audioPick").addEventListener("click", () => $("audioFile").click());
  $("audioFile").addEventListener("change", async (e) => {
    e.stopPropagation(); /* a picked file is an upload, not an unsaved form change */
    const f = e.target.files[0];
    e.target.value = "";
    if (!f) return;
    const base = f.name
      .toLowerCase()
      .replace(/\.wave?$/, "")
      .replace(/[^a-z0-9._-]+/g, "-")
      .slice(0, 35);
    const name = (base || "sound") + ".wav";
    const fd = new FormData();
    fd.append("sound", f, name);
    $("audioPick").disabled = true;
    try {
      const d = await getJson("/api/audio/upload?n=" + encodeURIComponent(name), { method: "POST", body: fd });
      showToast(d.message || "Sound stored", false);
      await loadAudio();
    } catch (err) {
      showToast(err.message, true);
    } finally {
      $("audioPick").disabled = false;
    }
  });


  {{include:timezone-rules.js}}
  function syncTimezoneFields() {
    const automatic = $("timezoneMode").value === "auto";
    $("timezone").readOnly = automatic;
    $("timezonePreset").disabled = automatic;
    const detected = browserTimezone();
    $("timezoneDetected").textContent = automatic
      ? (detected.rule ? "Browser timezone: " + detected.name + ". Saved rule is kept until you detect again." :
          "Browser timezone not supported automatically. Select Manual override to set a timezone.")
      : "Manual override is retained across reboots and browser visits.";
  }


  // First-run setup is entirely browser-side. The firmware guards creation
  // against replacing any saved dashboard, including a damaged saved file.
  let setupEntities = [], setupSelected = new Set(), setupBusy = false;
  let setupPollGeneration = 0, setupCatalogueUrl = null, setupConnected = false;
  const setupDomains = new Set(["light", "switch", "input_boolean", "sensor", "binary_sensor"]);
  const setupDomain = e => String(e.id || "").split(".")[0];
  function setupStatus(message) { $("setupHaStatus").textContent = message; }
  function setupResetEntities() {
    setupEntities = [];
    setupSelected.clear();
    setupCatalogueUrl = null;
    $("setupWeather").replaceChildren(new Option("Clock only (no weather)", ""));
    $("setupEntitySearch").value = "";
    renderSetupEntities();
  }
  function renderSetupEntities() {
    const q = $("setupEntitySearch").value.trim().toLowerCase();
    const matching = setupEntities.filter(e => setupDomains.has(setupDomain(e)) &&
      (String(e.name || "") + " " + e.id).toLowerCase().includes(q));
    const selected = matching.filter(e => setupSelected.has(e.id));
    const others = matching.filter(e => !setupSelected.has(e.id));
    const list = $("setupEntityList");
    list.replaceChildren();
    for (const e of selected.concat(others).slice(0, 80)) {
      const row = document.createElement("label");
      row.className = "check-row standalone";
      const check = document.createElement("input");
      check.type = "checkbox";
      check.checked = setupSelected.has(e.id);
      check.disabled = !check.checked && setupSelected.size >= 4;
      const box = document.createElement("span"); box.className = "check-box";
      const label = document.createElement("span"); label.className = "check-text";
      const name = document.createElement("strong"); name.textContent = e.name || e.id;
      const id = document.createElement("span"); id.className = "ct-hint"; id.textContent = e.id;
      label.append(name, id); row.append(check, box, label); list.append(row);
      check.addEventListener("change", () => {
        if (check.checked && setupSelected.size < 4) setupSelected.add(e.id);
        else setupSelected.delete(e.id);
        // Keep scroll position and focus when updating selection limits.
        $("setupEntityCount").textContent = setupSelected.size + " of 4 selected";
        for (const input of list.querySelectorAll("input")) input.disabled = !input.checked && setupSelected.size >= 4;
      });
    }
    if (!matching.length) {
      const hint = document.createElement("p"); hint.className = "field-hint";
      hint.textContent = setupEntities.length ? "No matching entities." : "Load entities to choose controls, or create a clock-only dashboard.";
      list.append(hint);
    } else if (matching.length > 80) {
      const hint = document.createElement("p"); hint.className = "field-hint";
      hint.textContent = "Showing 80 of " + matching.length + " matches. Search to narrow the list.";
      list.append(hint);
    }
    $("setupEntityCount").textContent = setupSelected.size + " of 4 selected";
  }
  function applySetupConnection(info, populate) {
    if (!info.available) {
      $("welcomeSetup").classList.add("hidden");
      ++setupPollGeneration;
      return false;
    }
    if (populate) $("setupHaUrl").value = info.url || "";
    $("setupHaToken").placeholder = info.has_token ? "Saved - leave blank to keep" : "Paste token";
    setupConnected = info.link === "connected";
    $("setupStarterStep").classList.toggle("hidden", !setupConnected);
    setupStatus((setupConnected ? "Connected to Home Assistant." : (info.link || "Not connected")) +
      (info.error ? " - " + info.error : ""));
    if (setupCatalogueUrl !== null && setupCatalogueUrl !== info.url) setupResetEntities();
    return setupConnected;
  }
  async function checkSetupConnection(populate = false) {
    try { return applySetupConnection(await getJson("/api/onboarding", {cache:"no-store"}), populate); }
    catch (e) { setupStatus(e.message); return false; }
  }
  async function waitSetupConnection(generation) {
    // Poll only while explicitly connecting, without a permanent second poller.
    for (let i = 0; i < 20 && generation === setupPollGeneration; ++i) {
      await new Promise(resolve => setTimeout(resolve, 1500));
      if (generation !== setupPollGeneration) return;
      try {
        const info = await getJson("/api/onboarding", {cache:"no-store"});
        if (generation !== setupPollGeneration) return;
        const ready = applySetupConnection(info, false);
        // Wait at least two polls for the HA worker to consume changed credentials.
        if (!info.available || (i >= 1 && (ready || info.link === "token rejected"))) return;
      } catch (e) { setupStatus(e.message); }
    }
    if (generation === setupPollGeneration && !setupConnected) setupStatus("Still not connected. Check the address, token and network, then retry.");
  }
  $("setupHaConnect").addEventListener("click", async () => {
    if (setupBusy) return;
    const url = $("setupHaUrl").value.trim(), token = $("setupHaToken").value.trim();
    if (!/^http:\/\/[^\s/]+/i.test(url)) { setupStatus("Enter the local Home Assistant HTTP address, for example http://192.168.1.10:8123. HTTPS is not supported by the device."); return; }
    setupBusy = true;
    $("setupHaConnect").disabled = true;
    const generation = ++setupPollGeneration;
    try {
      const info = await getJson("/api/onboarding", {cache:"no-store"});
      if (!info.available) { applySetupConnection(info, false); return; }
      if (!token && !info.has_token) { setupStatus("Paste a long-lived access token first."); return; }
      setupResetEntities();
      setupConnected = false;
      $("setupStarterStep").classList.add("hidden");
      await getJson("/api/ha/config", {method:"POST", body:new URLSearchParams({url,token})});
      $("setupHaToken").value = "";
      setupStatus("Saved. Connecting...");
      await waitSetupConnection(generation);
    } catch (e) { setupStatus(e.message); }
    finally { setupBusy = false; $("setupHaConnect").disabled = false; }
  });
  $("setupHaCheck").addEventListener("click", () => { if (!setupBusy) checkSetupConnection(); });
  $("setupEntitySearch").addEventListener("input", renderSetupEntities);
  $("setupFetchEntities").addEventListener("click", async () => {
    if (setupBusy) return;
    setupBusy = true;
    $("setupFetchEntities").disabled = true;
    $("setupStarterStatus").textContent = "Loading Home Assistant entities...";
    try {
      const info = await getJson("/api/onboarding", {cache:"no-store"});
      if (!applySetupConnection(info, false)) throw new Error("Home Assistant is not connected.");
      const result = await getJson("/api/ha/entities?refresh=1", {cache:"no-store"});
      if (!Array.isArray(result.entities)) throw new Error("No entity catalogue received.");
      setupEntities = result.entities.filter(e => e && typeof e.id === "string" &&
        /^[a-z_][a-z0-9_]*\.[a-z0-9_]+$/.test(e.id))
        .sort((a,b) => String(a.name || a.id).localeCompare(String(b.name || b.id)));
      setupCatalogueUrl = info.url;
      const existing = new Set(setupEntities.map(e => e.id));
      setupSelected = new Set([...setupSelected].filter(id => existing.has(id)));
      const weather = $("setupWeather"), old = weather.value;
      weather.replaceChildren(new Option("Clock only (no weather)", ""),
        ...setupEntities.filter(e => setupDomain(e) === "weather").map(e => new Option((e.name || e.id) + " (" + e.id + ")", e.id)));
      weather.value = existing.has(old) ? old : "";
      renderSetupEntities();
      $("setupStarterStatus").textContent = setupEntities.length + " entities loaded. Choose the ones you want.";
    } catch (e) { $("setupStarterStatus").textContent = e.message; }
    finally { setupBusy = false; $("setupFetchEntities").disabled = false; }
  });
  function makeStarterDashboard(weather, ids) {
    const clock = {id:"clock", type:weather ? "weather-clock" : "clock", label:"", box:false,
      pos:{landscape:{x:0,y:0,w:4,h:2},portrait:{x:0,y:0,w:4,h:2}}};
    if (weather) { clock.entity = weather; clock.weatherIcons = "meteocons-fill"; }
    else clock.date = "always";
    const tiles = [clock];
    ids.slice(0,4).forEach((id,i) => {
      const domain = id.split(".")[0];
      const type = ["light","switch","input_boolean"].includes(domain) ? "toggle" : "sensor";
      tiles.push({id:"starter"+(i+1),type,entity:id,
        pos:{landscape:{x:i,y:2,w:1,h:1},portrait:{x:(i%2)*2,y:2+Math.floor(i/2),w:2,h:1}}});
    });
    return {schema:1,theme:"glass",pages:[{id:"home",name:"Home",
      layouts:{landscape:{cols:4,rows:3},portrait:{cols:4,rows:4}},tiles}]};
  }
  $("setupCreateDashboard").addEventListener("click", async () => {
    if (setupBusy) return;
    setupBusy = true;
    $("setupCreateDashboard").disabled = true;
    try {
      const info = await getJson("/api/onboarding", {cache:"no-store"});
      if (!applySetupConnection(info,false)) throw new Error("Connect Home Assistant first.");
      const weather = $("setupWeather").value;
      const ids = [...setupSelected];
      if ((weather || ids.length) && setupCatalogueUrl !== info.url) throw new Error("Reload entities from the connected server.");
      const deck = makeStarterDashboard(weather,ids);
      await getJson("/api/onboarding/starter", {method:"POST",headers:{"Content-Type":"application/json"},body:JSON.stringify(deck)});
      $("setupStarterStatus").textContent = "Dashboard created.";
      showToast("Starter dashboard created. Reloading portal...");
      // The deck editor caches its configuration at script initialization.
      // Reload rather than allowing a stale editor to overwrite the new deck.
      try { localStorage.setItem("sn_page","overview"); } catch (_) {}
      location.reload();
    } catch (e) { $("setupStarterStatus").textContent = e.message; }
    finally { setupBusy = false; $("setupCreateDashboard").disabled = false; }
  });
  $("setupSkip").addEventListener("click", async () => {
    if (setupBusy || !confirm("Skip guided setup? You can still configure everything from the portal.")) return;
    setupBusy = true;
    try {
      await getJson("/api/onboarding/dismiss", {method:"POST"});
      ++setupPollGeneration;
      $("setupHaToken").value = "";
      $("welcomeSetup").classList.add("hidden");
    } catch (e) { showToast(e.message,true); }
    finally { setupBusy = false; }
  });
  function fillSetup(c) {
    const available = c.onboarding_available === true;
    $("welcomeSetup").classList.toggle("hidden", !available);
    if (!available) return;
    $("setupBambuHint").classList.toggle("hidden", c.bambu_available !== true);
    $("setupDeviceInfo").textContent = "Device: " + (c.network?.hostname || "Tactula") +
      " | IP: " + (c.ip || "") + " | Timezone: " + (c.clock?.timezone || "not configured");
    renderSetupEntities();
  }

  function fillPageReturn(nav) {
    const minutes = $("pageReturnMinutes"), select = $("pageReturnPage");
    minutes.disabled = select.disabled = !nav;
    if (!nav) return;
    minutes.value = nav.returnMinutes ?? 0;
    select.replaceChildren(new Option("First available normal page", ""));
    for (const page of nav.pages || []) {
      if (page.id) select.add(new Option(page.name || page.id, page.id));
    }
    select.value = Array.from(select.options).some(option => option.value === nav.returnPage) ? nav.returnPage : "";
  }

  function fillConfig(c) {
    config = c;
    populating = true;
    $("topVersion").textContent = "v" + c.version;
    $("aboutVersion").textContent = "v" + c.version;
    $("aboutBoard").textContent = c.board;
    $("maintVersion").textContent = c.version;
    $("maintBoard").textContent = c.board;
    $("maintIp").textContent = c.ip || "--";
    $("diagBoard").textContent = c.board;
    $("scanoutHoldControls").classList.toggle("hidden", !c.display.cinematicAvailable);
    p4DiagnosticsAvailable = !!c.display.cinematicAvailable;
    updateDebugVisibility();
    setVal("rotation", c.display.rotation);
    $("legacyThemeField").classList.add("hidden");
    $("modernPaletteField").classList.remove("hidden");
    $("modernGlassField").classList.remove("hidden");
    for (const option of $("theme").options) {
      const modern = modernThemeIds.includes(Number(option.value));
      option.disabled = option.hidden = !modern;
    }
    const selectedTheme = Number(c.display.theme ?? 2);
    const migrated = modernThemeIds.includes(selectedTheme) ? selectedTheme :
      (selectedTheme === 0 || selectedTheme === 1 || selectedTheme === 3) ? 6 : 8;
    setVal("theme", migrated);
    setVal("tactulaPalette", Object.keys(tactulaPaletteIds).find(key => tactulaPaletteIds[key].includes(migrated)) || "ocean");
    setCheck("tactulaGlass", glassThemeIds.includes(migrated));
    setVal("tileFx", c.display.tileFx || 0);
    FX_IDS.forEach((id) => setVal(id, c.display[id] || 0));
    setVal("brightness", c.display.brightness);
    setVal("wallEvery", c.display.wallEvery ?? 5);
    setVal("wallOrder", c.display.wallOrder ?? 0);
    const pictureSource = c.display.wallSource ?? (c.display.wallDaily ? 1 : 0);
    setVal("wallSource", pictureSource);
    setCheck("sdCard", c.display.sdCard ?? false);
    $("sdSave").disabled = true;
    setVal("dailyMax", c.display.dailyMax ?? 100);
    setWallSource(pictureSource);
    setVal("dailyMirror", c.display.dailyMirror ?? 0);
    setVal("dailyOrient", c.display.dailyOrient ?? 0);
    setVal("dailyCount", c.display.dailyCount ?? 12);
    setVal("dailyHour", c.display.dailyHour ?? 3);
    updateDailyFields();
    setVal("tactulaRadius", c.display.tactulaRadius ?? 22);
    setVal("tactulaPadding", c.display.tactulaPadding ?? 9);
    setVal("glassTint", c.display.glassTint);
    setVal("glassBlur", c.display.glassBlur);
    setVal("glassDim", c.display.glassDim);
    setVal("glassOn", c.display.glassOn || 80);
    setCheck("glassAutoText", c.display.glassAutoText === true);
    updateGlassFields();
    updateFxFields();
    {
      const nd = $("navDeck");
      if (nd) nd.classList.toggle("hidden", !c.deck);
      document.querySelector('[data-quick-nav="deck"]')?.classList.toggle("hidden", !c.deck);
      const ni = $("navIcons");
      if (ni) ni.classList.toggle("hidden", !c.deck);
    }
    const b = c.backlight || {};
    setCheck("nightEnabled", b.nightEnabled);
    setVal("nightBrightness", b.nightBrightness == null ? 32 : b.nightBrightness);
    setVal("nightStart", b.nightStart || "22:00");
    setVal("nightEnd", b.nightEnd || "07:00");
    updateNightFields();
    const l = c.led || {};
    setCheck("ledEnabled", l.enabled);
    setVal("ledPin", l.pin == null ? 0 : l.pin);
    setVal("ledBrightness", l.brightness == null ? 160 : l.brightness);
    setCheck("ledNightEnabled", l.nightEnabled);
    setVal("ledNightBrightness", l.nightBrightness == null ? 24 : l.nightBrightness);
    setVal("ledNightStart", l.nightStart || "22:00");
    setVal("ledNightEnd", l.nightEnd || "07:00");
    setCheck("ledFollowDisplay", l.followDisplay);
    $("ledAllowedPins").textContent = (l.allowedPins || []).join(", ") || "none";
    const hp = c.haptic || {};
    setCheck("hapticEnabled", hp.enabled);
    setVal("hapticPin", hp.pin == null ? 0 : hp.pin);
    setVal("hapticStrength", hp.strength == null ? 100 : hp.strength);
    setVal("hapticMs", hp.pulseMs == null ? 40 : hp.pulseMs);
    $("hapticAllowedPins").textContent = $("ledAllowedPins").textContent;
    updateHapticFields();
    const au = c.audio || {};
    setCheck("audioEnabled", au.enabled);
    setVal("audioVolume", au.volume == null ? 70 : au.volume);
    setCheck("audioNight", au.nightMute !== false);
    setCheck("audioClick", au.click);
    setCheck("audioRemoteEnabled", au.remoteEnabled !== false);
    setVal("audioRemotePlayback", au.remoteAnnounce === true ? "announce" : "normal");
    setVal("audioDefaultPlayer", au.defaultPlayer || "");
    setCheck("audioTtsEnabled", au.ttsEnabled === true);
    setCheck("audioTtsCache", au.ttsCache !== false);
    setVal("audioTtsProvider", au.ttsProvider || "");
    setVal("audioTtsPlayer", au.ttsPlayer || "");
    setVal("audioTtsLanguage", au.ttsLanguage || "");
    setVal("audioTtsVoice", au.ttsVoice || "");

    updateAudioFields();
    $("audioState").textContent = au.enabled ? "on" : "disabled";
    setVal("ledEntity", l.entity || "");
    updateLedFields();
    window.snLedEntity = l.entity || "";
    if (window.dkLedSync) window.dkLedSync();
    const p = c.presence || {};
    fillPageReturn(c.pageReturn);
    setVal("sleepMin", p.sleep || 0);
    setVal("sleepMode", p.frame ? "frame" : p.dim ? "dim" : "off");
    setVal("frameEvery", p.frameEvery || 5);
    setCheck("frameClock", p.frameClock !== false);
    setVal("frameClockSize", p.frameClockLarge ? "large" : "small");
    setCheck("frameWeatherIcon", p.frameWeatherIcon !== false);
    setVal("frameWeatherEntity", p.frameWeatherEntity || "");
    setVal("frameWeatherTemperature", String(p.frameWeatherTemperature || 0));
    setCheck("frameClockBackground", p.frameClockBackground !== false);
    setCheck("frameAnim", p.frameAnim !== false);
    setCheck("frameClockMove", p.frameClockMove !== false);
    setCheck("mediaKeepAwake", p.mediaKeepAwake === true);
    setCheck("notifyEnabled", p.notifyEnabled !== false);
    setVal("notifyMode", p.notifyPersistent === true ? "persistent" : "auto");
    setVal("notifySeconds", p.notifySeconds || 6);
    setCheck("notifyWake", p.notifyWake !== false);
    setCheck("notifyQuiet", p.notifyQuiet !== false);
    setCheck("notifySound", p.notifySound === true);
    setVal("notifySpeechMode", String(p.notifySpeechMode ?? 0));
    setCheck("notifySpeakTitle", p.notifySpeakTitle === true);
    setVal("notifyStyle", String(p.notifyStyle ?? 0));
    setCheck("notifyLocal", p.notifyLocal !== false);
    setCheck("notifyRemote", p.notifyRemote === true);
    setVal("notifyPlayer", p.notifyPlayer || "");
    $("notifyPlayer").placeholder = au.defaultPlayer || "Use default from Audio";
    setVal("notifyMedia", p.notifyMedia || "");
    const notifyFile = p.notifyLocalFile || "";
    const notifySelect = $("notifyLocalFile");
    if (notifyFile && !Array.from(notifySelect.options).some(o => o.value === notifyFile))
      notifySelect.add(new Option(notifyFile, notifyFile));
    notifySelect.value = notifyFile;
    const noSpeaker = String(c.board || "").includes("jc8012p4a1c");
    $("audioCard").classList.toggle("hidden", noSpeaker);
    $("soundLibrary").classList.remove("hidden");
    $("notifyLocalRow").classList.toggle("hidden", noSpeaker);
    $("notifyLocalFileField").classList.toggle("hidden", noSpeaker);

    setCheck("timerLocal", p.timerLocal !== false);
    setCheck("timerRemote", p.timerRemote === true);
    updateTimerCompanion(timerCompanionPaired);
    setCheck("timerRepeat", p.timerRepeat === true);
    setVal("timerDurationMs", p.timerDurationMs || 0);
    setCheck("timerQuiet", p.timerQuiet === true);
    setVal("timerPlayer", p.timerPlayer || "");
    $("timerPlayer").placeholder = au.defaultPlayer || "Use default from Audio";
    setVal("timerMedia", p.timerMedia || "");
    $("timerSoundChoice").value = timerSounds.some(x => x.url === $("timerMedia").value) ? $("timerMedia").value : "";
    $("timerLocalRow").classList.toggle("hidden", String(c.board || "").includes("jc8012p4a1c"));
    const localFile = p.timerLocalFile || "";
    const localSelect = $("timerLocalFile");
    if (localFile && !Array.from(localSelect.options).some(o => o.value === localFile))
      localSelect.add(new Option(localFile, localFile));
    localSelect.value = localFile;
    updateTimerLocalFields();
    setVal("sleepDim", p.dim || 10);
    for (let i = 0; i < 4; i++) setVal("presence" + i, (p.entities || [])[i] || "");
    setCheck("nightWake", p.nightWake);
    setVal("nightWakeLevel", p.nightWakeLevel == null ? 128 : p.nightWakeLevel);
    updateSleepFields();
    updateNightWakeFields();
    const adv = c.advanced || {};
    const mqtt = c.mqtt || {};
    setCheck("mqttEnabled", mqtt.enabled);
    setVal("mqttHost", mqtt.host || "");
    setVal("mqttPort", mqtt.port || 1883);
    setVal("mqttUser", mqtt.user || "");
    setVal("mqttPass", "");
    $("mqttPass").placeholder = mqtt.has_pass ? "unchanged" : "";
    setCheck("mqttClearPass", false);
    setVal("mqttPrefix", mqtt.prefix || "homeassistant");
    setVal("mqttDeviceName", mqtt.deviceName || "tactula");
    setVal("timeFormat", c.clock.use24h ? "24" : "12");
    setVal("dateFormat", String(c.clock.dateFormat ?? 0));
    setVal("dateOrdinal", c.clock.dateOrdinal ? "1" : "0");
    setVal("timezoneMode", c.clock.timezoneMode || (c.clock.timezone ? "manual" : "auto"));
    setVal("timezone", c.clock.timezone || "");
    const tz = qa("#timezonePreset option").find((o) => o.value === (c.clock.timezone || ""));
    setVal("timezonePreset", tz ? tz.value : "");
    syncTimezoneFields();
    setVal("wifiSsid", c.network.ssid || "");
    setVal("wifiPass", "");
    setVal("hostname", c.network.hostname || "tactula");
    setCheck("mdns", c.network.mdns);
    setCheck("showIp", c.network.showIp);
    setVal("ipMode", c.network.dhcp ? "dhcp" : "static");
    setVal("staticIp", c.network.staticIp || "");
    setVal("gateway", c.network.gateway || "");
    setVal("subnet", c.network.subnet || "");
    setVal("dns", c.network.dns || "");
    $("staticFields").classList.toggle("hidden", c.network.dhcp);
    updateRangeLabels();
    populating = false;
    dirty = false;
    updateSaveBar();
  }

  $("ipMode").addEventListener("change", () =>
    $("staticFields").classList.toggle("hidden", $("ipMode").value !== "static"),
  );
  $("timezoneMode").addEventListener("change", () => {
    if ($("timezoneMode").value === "auto") {
      const detected = browserTimezone();
      if (detected.rule) setVal("timezone", detected.rule);
      else showToast("Timezone not supported automatically. Use manual override.", true);
    } else if (!$("timezone").value) setVal("timezone", "UTC0");
    syncTimezoneFields();
    markDirty();
  });
  $("timezoneDetect").addEventListener("click", () => {
    const detected = browserTimezone();
    if (!detected.rule) { showToast("Timezone not supported automatically. Use manual override.", true); return; }
    setVal("timezoneMode", "auto");
    setVal("timezone", detected.rule);
    const preset = qa("#timezonePreset option").find(o => o.value === detected.rule);
    setVal("timezonePreset", preset ? preset.value : "");
    syncTimezoneFields();
    markDirty();
  });
  $("timezonePreset").addEventListener("change", () => {
    if ($("timezonePreset").value) setVal("timezone", $("timezonePreset").value);
    markDirty();
  });

  async function loadConfig() {
    try {
      let c = await getJson("/api/config?t=" + Date.now());
      if (c.clock && c.clock.timezoneMode === "auto" && !c.clock.timezone) {
        const detected = browserTimezone();
        if (detected.rule) {
          try {
            await getJson("/api/clock/detect", {method:"POST",body:new URLSearchParams({timezone:detected.rule})});
            c = await getJson("/api/config?t=" + Date.now());
          } catch (e) { showToast("Timezone detection: " + e.message, true); }
        }
      }
      fillConfig(c);
      fillSetup(c);
      if (c.onboarding_available === true && !setupBusy) await checkSetupConnection(true);
      printerAvailable = c.bambu_available === true;
      $("navPrinter").classList.toggle("hidden", !printerAvailable);
      return true;
    } catch (e) {
      showToast(e.message, true);
      return false;
    }
  }
  /* URLSearchParams, NOT FormData: a multipart POST goes through the ESP32 WebServer's _parseForm, which allocates a FIXED RequestArgument[32] for post args and drops the connection past it (ERR_EMPTY_RESPONSE, no crash). The layout form alone posts 42 fields for 8 slots. Urlencoded uses _parseArguments, which sizes itself from the body. Keep this urlencoded, and keep file uploads (backup import, OTA) on their own handlers. */
  async function saveActive() {
    const f = activeForm();
    if (!f || settingsSaving) return false;
    if (f.id === "lightForm" && !$("pageReturnMinutes").reportValidity()) return false;
    settingsSaving = true;
    const done = beginRequest();
    try {
      $("saveBtn").disabled = true;
      $("revertBtn").disabled = true;
      $("saveBtnText").textContent = "Saving…";
      const body = new URLSearchParams(new FormData(f));
      const data = await getJson(f.dataset.endpoint, {method:"POST",body});
      ledPreviewOn = false;
      /* the save re-inits the LED, which drops the preview server-side */ dirty = false;
      updateSaveBar();
      showToast(data.message || "Settings saved", false);
      if (data.restarting) {
        $("saveBtnText").textContent = "Restarting...";
        setTimeout(() => location.reload(), 5000);
      } else {
        await loadConfig();
      }
      return true;
    } catch (e) {
      showToast(e.message, true);
      return false;
    } finally {
      settingsSaving = false;
      done();
      $("saveBtn").disabled = false;
      $("revertBtn").disabled = false;
      if ($("saveBtnText").textContent !== "Restarting...") updateSaveBar();
    }
  }
  $("mqttSaveInline").addEventListener("click", async () => {
    const button = $("mqttSaveInline");
    button.disabled = true;
    const label = button.textContent;button.textContent = "Saving…";
    try {
      await saveActive(); // same validated /save/advanced endpoint, no second handler
    } finally {
      button.disabled = false;button.textContent = label;
    }
  });
  $("saveBtn").addEventListener("click", saveActive);
  $("revertBtn").addEventListener("click", loadConfig);

  function connectionState(id, value, state, detailId, detail) {
    const node = $(id);
    node.textContent = value;
    node.dataset.state = state;
    if (detailId) $(detailId).textContent = detail || "";
  }

  // Poll the existing printer API only on Overview, every 15 seconds rather
  // than with the 2-second general status poll: Bambu status includes AMS
  // details and is substantially heavier than the normal /api/status reply.
  let overviewBambuPolling = false;
  let overviewBambuConfigured = false;
  let overviewBambuSource = "";
  function overviewBambuUnavailable() {
    if (!overviewBambuConfigured) return;
    connectionState("factBambu", "Status unavailable", "error");
    connectionState("factBambuAvailability", "Printer: Unknown", "neutral");
    $("factBambuError").textContent = "Unable to retrieve connection status";
  }
  async function refreshOverviewBambuConnection(force = false) {
    if ((!force && (!portalReady || pageLoading || previewBusy || statusBusy)) || awaitingOtaRestart || !printerAvailable || overviewBambuPolling ||
        document.hidden ||
        document.querySelector(".page.active")?.dataset.page !== "overview") return;
    overviewBambuPolling = true;
    lastOverviewBambu = Date.now();
    try {
      const p = await getJson("/api/office/bambu?t=" + Date.now());
      // An error/overflow response is not proof that configuration was removed.
      if (typeof p.configured !== "boolean") {
        overviewBambuUnavailable();
        return;
      }
      overviewBambuConfigured = p.configured;
      $("factBambuRow").classList.toggle("hidden", !overviewBambuConfigured);
      if (!overviewBambuConfigured) return;
      overviewBambuSource = p.source;
      $("factBambuLabel").textContent = p.display_name || "Bambu printer";
      const connection = p.connection || "unknown";
      const label = connection === "connected" ? "Connected" :
        connection === "connecting" ? "Connecting" :
        connection === "failed" ? "Connection failed" :
        connection === "disconnected" ? "Disconnected" : "Unavailable";
      connectionState("factBambu", label,
        connection === "connected" ? "connected" :
        connection === "connecting" ? "pending" : "error",
        "factBambuDetail", p.source === "ha" ? "Via Home Assistant" :
          p.source === "lan" ? "Via LAN" : "Unknown connection method");
      const availability = p.availability || "unknown";
      const printerLabel = availability === "online" ? "Online" :
        availability === "offline" ? "Offline" :
        availability === "unreachable" ? "Offline / unreachable" : "Unknown";
      connectionState("factBambuAvailability", "Printer: " + printerLabel,
        availability === "online" ? "connected" :
        availability === "offline" ? "neutral" :
        availability === "unreachable" ? "error" : "neutral");
      $("factBambuError").textContent = connection === "failed" ? (p.error || "") : "";
    } catch (error) {
      overviewBambuUnavailable();
    } finally {
      overviewBambuPolling = false;
    }
  }

  // Warnings share the existing status and native inventory responses.
  // Do not add polling or scan extension storage for the Overview.
  function setOverviewWarning(id, visible) {
    $(id).classList.toggle("hidden", !visible);
    const any = ["overviewNativeRecovery", "overviewNativeFailures", "overviewUnexpectedReset", "overviewDmaRecovery"]
      .some(key => !$(key).classList.contains("hidden"));
    $("overviewWarnings").classList.toggle("hidden", !any);
  }
  function updateOverviewRecovery(active) {
    if (typeof active !== "boolean") return;
    setOverviewWarning("overviewNativeRecovery", active);
    $("nativeRecovery").classList.toggle("hidden", !active);
  }
  function updateOverviewNativeWarnings(data) {
    updateOverviewRecovery(data.autostart_recovery);
    if (!Array.isArray(data.modules)) return;
    const failed = data.modules.filter(m => !m.running && m.last_error && !data.autostart_pending);
    $("overviewNativeFailureDetails").textContent = failed.map(m =>
      String(m.installed_id) + ": " + String(m.last_error)).join(" · ");
    setOverviewWarning("overviewNativeFailures", failed.length > 0);
  }
  let dmaActionBusy = false;
  function updateDmaRecovery(s) {
    const trialSupported = typeof s.waveshare_dma_live === "boolean";
    $("waveshareDmaTrialCard").classList.toggle("hidden",!trialSupported);
    $("waveshareDmaTry").classList.toggle("hidden",!trialSupported);
    if(trialSupported){
      $("waveshareDmaTrialStatus").textContent = "Hardware underrun probe: " + (s.waveshare_underrun_probe ? "active" : "unavailable") +
        "; observed underruns: " + (s.waveshare_underrun_probe ? (s.waveshare_observed_underruns ?? 0) : "unknown") +
        "; handoff timeouts: " + (s.waveshare_handoff_timeouts ?? 0) +
        "; slow reload bands: " + (s.waveshare_reload_slow_bands ?? 0) + ".";
      $("waveshareDmaTry").disabled=s.p4_dma_mode==="disabled" || dmaActionBusy || awaitingOtaRestart;
    }
    const supported = typeof s.p4_dma_mode === "string" && typeof s.p4_dma_live === "boolean";
    $("p4DmaRecoveryCard").classList.toggle("hidden", !supported);
    const details = {
      active: "Live DMA is active.",
      validating: "Live DMA is active; startup validation is in progress.",
      recovering: "Legacy display mode. The device will automatically retry live DMA after a healthy recovery boot.",
      locked: "Legacy display mode. The automatic retry failed; live DMA is locked for this firmware build.",
      disabled: "Live DMA was explicitly disabled.",
      armed: "Live DMA is enabled for the next restart.",
      unavailable: "Live DMA status is unavailable. The device has retained its legacy display mode."
    };
    const description = supported ? (details[s.p4_dma_mode] || details.unavailable) : "";
    $("p4DmaRecoveryStatus").textContent = description;
    $("overviewDmaDetails").textContent = description;
    setOverviewWarning("overviewDmaRecovery", supported && !s.p4_dma_live);
    $("p4DmaEnable").disabled = $("overviewDmaEnable").disabled =
      !supported || s.p4_dma_live || dmaActionBusy || awaitingOtaRestart;
    $("p4DmaEnable").classList.toggle("hidden", supported && s.p4_dma_live);
  }
  async function enableLiveDma() {
    if (dmaActionBusy || awaitingOtaRestart || firmwareUploadInProgress) return;
    if (!confirm("Enable live DMA and restart the device? If startup fails, automatic recovery will remain enabled.")) return;
    dmaActionBusy = true;
    $("p4DmaEnable").disabled = $("overviewDmaEnable").disabled = true;
    try {
      const result = await getJson("/api/deck/dma-enable-boot", {
        method: "POST", body: new URLSearchParams({restart: "1"})
      });
      showToast(result.message || "Live DMA enabled. Restarting...", false);
      waitForOtaRestart();
    } catch (error) {
      dmaActionBusy = false;
      showToast(error.message, true);
      $("p4DmaEnable").disabled = $("overviewDmaEnable").disabled = false;
    }
  }
  $("waveshareDmaTry").addEventListener("click",async()=>{
    if(dmaActionBusy || awaitingOtaRestart || firmwareUploadInProgress)return;
    if(!confirm("Use the original Waveshare display driver and restart? Live DMA will remain disabled until you enable it again."))return;
    dmaActionBusy=true;$("waveshareDmaTry").disabled=true;
    try{
      const result=await getJson("/api/deck/dma-enable-boot",{method:"POST",body:new URLSearchParams({enabled:"0",restart:"1"})});
      showToast(result.message || "Original driver selected. Restarting...",false);
      waitForOtaRestart();
    }catch(error){dmaActionBusy=false;$("waveshareDmaTry").disabled=false;showToast(error.message,true);}
  });
  $("p4DmaEnable").addEventListener("click", enableLiveDma);
  $("overviewDmaEnable").addEventListener("click", enableLiveDma);
  function updateExtensionTraceStatus(s) {
    const supported=typeof s.extension_sha_software==="boolean";
    $("extensionTraceCard").classList.toggle("hidden",!supported);
    if(!supported)return;
    $("extensionShaStatus").textContent="Extension SHA-256: "+(s.extension_sha_software?"software (default)":"hardware (this boot only)");
  }
  async function refreshExtensionTrace(){
    try{
      const data=await getJson("/api/deck/extension-trace");
      updateExtensionTraceStatus({extension_sha_software:data.software});
      $("extensionTraceOutput").textContent=[data.last_crash,data.trace].filter(Boolean).join("\n\n")||"No recorded extension crash trace.";
    }catch(e){showToast(e.message,true);}
  }
  $("extensionTraceRefresh").addEventListener("click",refreshExtensionTrace);
  function updateOverviewStatusWarnings(s) {
    const crash = typeof s.last_crash === "string" && s.last_crash ? s.last_crash : "No crash recorded.";
    const output = $("lastCrashOutput");
    if (output && output.textContent !== crash) output.textContent = crash;
    updateExtensionTraceStatus(s);
    updateOverviewRecovery(s.native_autostart_recovery);
    updateDmaRecovery(s);
    const reasons = {panic:"Firmware panic", int_wdt:"Interrupt watchdog", task_wdt:"Task watchdog",
      wdt:"Watchdog", brownout:"Power supply brownout"};
    const reason = Object.prototype.hasOwnProperty.call(reasons,s.reset_reason) ? reasons[s.reset_reason] : "";
    $("overviewResetDetails").textContent = reason ? reason + " caused the most recent restart." : "";
    setOverviewWarning("overviewUnexpectedReset", Boolean(reason));
  }
  async function reviewOverviewExtensions() {
    if (await showPage("modules")) $("extensionInstalledTab").click();
  }
  $("overviewReviewExtensions").addEventListener("click", reviewOverviewExtensions);
  $("overviewExtensionErrorsLink").addEventListener("click", e => {
    e.preventDefault(); e.stopPropagation(); reviewOverviewExtensions();
  });

  let statusBusy = false, lastStatusPoll = 0;
  async function pollStatus(force = false) {
    if ((!force && (!portalReady || pageLoading)) || statusBusy || previewBusy || overviewBambuPolling || (document.hidden && !awaitingOtaRestart)) return;
    statusBusy = true;
    lastStatusPoll = Date.now();
    try {
      const s = await getJson("/api/status?t=" + Date.now());
      updateOverviewStatusWarnings(s);
      if(Number.isInteger(s.native_menu_revision)&&s.native_menu_revision!==nativeMenuRevision){
        invalidateNativeCache();
        await detectNativeModules();
      }
      const version = typeof s.version === "string" ? s.version : null;
      if ((observedFirmwareVersion !== null && version && version !== observedFirmwareVersion) ||
          (previousUptime !== null && Number(s.uptime_seconds) + 5 < previousUptime))
        waitForOtaRestart();
      if (Number.isFinite(Number(s.uptime_seconds))) previousUptime = Number(s.uptime_seconds);
      else if (observedFirmwareVersion === null && version) observedFirmwareVersion = version;
      if (awaitingOtaRestart && Date.now() >= otaReloadNotBefore) {
        // The successful status response proves the device is responding.
        location.reload();
        return;
      }
      $("srLed").classList.remove("offline");
      $("srTitle").textContent = s.ap_mode ? "setup access point" : "device online";
      $("srIp").textContent = s.ip || "--";
      const hostname = String(s.hostname || "tactula").replace(/\.local$/i, "");
      $("srHost").textContent = hostname + ".local";
      $("topHostname").textContent = hostname;
      $("topHostname").title = hostname;
      document.title = "tactula | " + hostname;
      const ha = String(s.ha_link || "unknown");
      connectionState("factHa", ha.charAt(0).toUpperCase() + ha.slice(1),
        ha === "connected" ? "connected" :
        ["connecting", "authenticating", "waiting for WiFi"].includes(ha) ? "pending" :
        ha === "not set up" ? "neutral" : "error",
        "factHaDetail", s.ha_url || "");
      if (overviewBambuConfigured && overviewBambuSource === "ha" && ha !== "connected") {
        connectionState("factBambu", "Disconnected", "error");
        connectionState("factBambuAvailability", "Printer: Unknown", "neutral");
        $("factBambuError").textContent = "";
      }
      const mqtt = s.mqtt || {};
      updateTimerCompanion(mqtt.companion_paired === true);
      const mqttState = mqtt.state || "off";
      connectionState("factMqtt", mqttState === "off" ? "Disabled" :
        mqttState === "connected" ? "Connected" :
        mqttState === "connecting" ? "Connecting" :
        mqttState === "error" ? "Connection failed" : mqttState,
        mqttState === "connected" ? "connected" :
        mqttState === "connecting" ? "pending" :
        mqttState === "off" ? "neutral" : "error",
        "factMqttDetail", mqttState === "off" ? "MQTT discovery is disabled" :
          mqtt.error || mqtt.broker || "");
      $("mqttStatus").textContent = mqttState + (mqtt.error ? " - " + mqtt.error : "");
      if (typeof mqtt.companion_connected !== "boolean" || typeof mqtt.companion_paired !== "boolean") {
        connectionState("factCompanion", "Status unavailable", "neutral", "factCompanionDetail", "");
      } else if (!mqtt.companion_paired) {
        connectionState("factCompanion", "Not paired", "neutral", "factCompanionDetail", "Optional Home Assistant app");
      } else if (mqttState !== "connected") {
        connectionState("factCompanion", "Disconnected", "error", "factCompanionDetail", "Waiting for MQTT broker");
      } else if (mqtt.companion_connected) {
        connectionState("factCompanion", "Connected", "connected", "factCompanionDetail", "Via MQTT");
      } else if (typeof mqtt.companion_last_seen_s === "number") {
        connectionState("factCompanion", "Offline", "error", "factCompanionDetail", "Last seen " + fmtUptime(mqtt.companion_last_seen_s) + " ago");
      } else {
        connectionState("factCompanion", "Waiting for heartbeat", "pending", "factCompanionDetail", "Paired via MQTT");
      }
      const mem = s.memory || {}, internal = mem.internal || {}, psram = mem.psram || {};
      // A missing status field is unknown, not 0 KB (e.g. older firmware).
      const ramBytes = (value) => typeof value === "number" && Number.isFinite(value)
        ? fmtBytes(value) : "--";
      $("diagInternalTotal").textContent = ramBytes(internal.total);
      $("diagInternalFree").textContent = ramBytes(internal.free);
      $("diagInternalBlock").textContent = ramBytes(internal.largest_block);
      $("diagInternalMin").textContent = ramBytes(internal.minimum_free);
      $("diagPsramTotal").textContent = ramBytes(psram.total);
      $("diagPsramFree").textContent = ramBytes(psram.free);
      $("diagPsramBlock").textContent = ramBytes(psram.largest_block);
      $("diagPsramMin").textContent = ramBytes(psram.minimum_free);
      $("diagRssi").textContent = s.rssi + " dBm";
      $("diagUptime").textContent = fmtUptime(s.uptime_seconds);
      $("maintIp").textContent = s.ip || "--";
      const pct = Math.round((Number(s.backlight || 0) * 100) / 255);
      $("backlightState").textContent = s.manual_display_off
        ? "screen off"
        : s.night_wake
          ? "night wake " + pct + "%"
          : s.night_active
            ? "night " + pct + "%"
            : !s.time_valid && $("nightEnabled").checked
              ? "day / time pending"
              : "day " + pct + "%";
      const pr = s.presence || {};
      $("sleepState").textContent = !pr.sleep_min
        ? "off"
        : pr.asleep
          ? "asleep"
          : pr.present
            ? "present"
            : "sleeps in " + Math.max(0, Math.ceil((pr.sleep_min * 60 - pr.idle_s) / 60)) + " min";
      if ($("ledState"))
        $("ledState").textContent = !s.led_enabled
          ? "disabled"
          : !s.led_pin_valid
            ? "invalid pin"
            : Number(s.led_duty) === 0
              ? "off"
              : (s.led_night ? "night " : "") + Math.round((Number(s.led_duty) * 100) / 255) + "%";
    } catch (e) {
      $("srLed").classList.add("offline");
      $("srTitle").textContent = "device unavailable";
      connectionState("factHa", "Unavailable", "error", "factHaDetail", "");
      connectionState("factMqtt", "Unavailable", "error", "factMqttDetail", "");
      connectionState("factCompanion", "Unavailable", "error", "factCompanionDetail", "");
      overviewBambuUnavailable();
    } finally {
      statusBusy = false;
    }
  }

  let previewObjectUrl = null;
  async function refreshPreview(force = false) {
    if ((!force && (!portalReady || pageLoading)) || awaitingOtaRestart || document.hidden || activePage() !== "overview" || previewBusy || statusBusy || overviewBambuPolling) return;
    previewBusy = true;
    lastPreview = Date.now();
    let nextUrl = null;
    try {
      let response = await fetch("/screen_live.jpg?t=" + Date.now(), { cache: "no-store" });
      // Fall back only if JPEG is unavailable, not after a truncated transfer.
      // A transport failure should leave the last good image visible.
      if (response.status === 404 || response.status === 503)
        response = await fetch("/screen_live.bmp?t=" + Date.now(), { cache: "no-store" });
      if (!response.ok) throw new Error("Preview HTTP " + response.status);
      nextUrl = URL.createObjectURL(await response.blob());
      const img = new Image();
      await new Promise((resolve, reject) => {
        img.onload = resolve;
        img.onerror = reject;
        img.src = nextUrl;
      });
      const target = $("screenPreview"), size = $("previewSize");
      target.src = nextUrl;
      if (previewObjectUrl) URL.revokeObjectURL(previewObjectUrl);
      previewObjectUrl = nextUrl;
      nextUrl = null;
      const sh = target.closest(".screen-shell");
      if (sh && img.naturalWidth && img.naturalHeight)
        sh.style.setProperty("--shell-ar", img.naturalWidth + "/" + img.naturalHeight);
      if (img.naturalWidth) size.textContent = img.naturalWidth + " x " + img.naturalHeight;
    } catch (e) {
      // Preserve the last successful image; the next scheduled refresh retries.
    } finally {
      if (nextUrl) URL.revokeObjectURL(nextUrl);
      previewBusy = false;
    }
  }
  $("previewNow").addEventListener("click", () => refreshPreview());


  // Firmware release checks are independent of the manual OTA upload.
  let firmwareStatusRequest = 0;
  async function refreshFirmwareUpdateStatus(options) {
    const request = ++firmwareStatusRequest;
    try {
      const data = await getJson("/api/firmware/updates?t=" + Date.now(), options);
      if (request !== firmwareStatusRequest) return data;
      $("fwChecksEnabled").checked = !!data.checksEnabled;
      $("fwShowBadge").checked = !!data.showBadge;
      $("fwAutoDownload").checked = !!data.autoDownload;
      $("fwAllowBeta").checked = !!data.allowBeta;
      $("fwAllowTouchUpdates").checked = data.allowTouchUpdates !== false;
      $("fwRequireTouchPin").disabled = data.firmwarePinConfigured !== true;
      $("fwRequireTouchPin").checked = data.firmwarePinConfigured === true && data.requireTouchPin !== false;
      $("fwAllowHaUpdates").checked = data.allowHaUpdates === true;
      const fwAction = $("fwDownloadNow");
      fwAction.dataset.action = data.staged ? "confirm" : "download";
      fwAction.textContent = data.staged ? "Install firmware" : "Download verified OTA";
      fwAction.disabled = data.otaSupported === false || data.downloading || (!data.staged && !data.available);
      $("fwDownloadStatus").textContent = data.downloading
        ? "Downloading to Tactula and verifying: " + fmtBytes(data.downloadedBytes) + " / " + fmtBytes(data.totalBytes)
        : data.staged
          ? (data.allowTouchUpdates === false
            ? "Verified firmware ready. Select Install firmware here to authorise physical confirmation for two minutes."
            : "Verified firmware stored in Tactula's inactive OTA partition. Select Install firmware to confirm on the touchscreen.")
          : data.error
            ? "Firmware update error: " + data.error
            : data.available
              ? "Update found, but NOT downloaded to Tactula. Select Download verified OTA, then wait for verification before installing."
              : "";
      $("fwUpdateStatus").textContent = data.otaSupported === false
        ? "OTA unavailable: this device has no inactive OTA partition. Preserve NVS and check the partition layout before USB recovery."
        : data.checking
        ? "Checking the " + (data.allowBeta ? "beta" : "stable") + " firmware release feed..."
        : data.checkPending
          ? "Update check queued..."
        : data.available
          ? "Update available: " + data.latest + " (installed: " + data.current + ")"
          : data.error
            ? "Update check: " + data.error
            : "Installed: " + data.current + " · No newer compatible release found.";
      return data;
    } catch (error) {
      if (request === firmwareStatusRequest)
        $("fwUpdateStatus").textContent = "Unable to read firmware update status.";
      return null;
    }
  }
  async function saveFirmwareUpdatePreferences() {
    const body = new URLSearchParams({
      checksEnabled: $("fwChecksEnabled").checked ? "1" : "0",
      showBadge: $("fwShowBadge").checked ? "1" : "0",
      autoDownload: $("fwAutoDownload").checked ? "1" : "0",
      allowBeta: $("fwAllowBeta").checked ? "1" : "0",
      allowTouchUpdates: $("fwAllowTouchUpdates").checked ? "1" : "0",
      allowHaUpdates: $("fwAllowHaUpdates").checked ? "1" : "0"
    });
    // Preserve the saved policy when no PIN exists; the disabled control is
    // showing effective protection, not an instruction to turn it off.
    if (!$("fwRequireTouchPin").disabled)
      body.set("requireTouchPin", $("fwRequireTouchPin").checked ? "1" : "0");
    try {
      await getJson("/api/firmware/updates/preferences", {
        method: "POST", body
      });
      await refreshFirmwareUpdateStatus();
    } catch (error) {
      showToast("Failed to save firmware update preferences", true);
      await refreshFirmwareUpdateStatus();
    }
  }
  $("fwChecksEnabled").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwShowBadge").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwAutoDownload").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwAllowBeta").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwAllowTouchUpdates").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwRequireTouchPin").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwAllowHaUpdates").addEventListener("change", saveFirmwareUpdatePreferences);
  $("fwDownloadNow").addEventListener("click", async () => {
    const button = $("fwDownloadNow");
    const install = button.dataset.action === "confirm";
    try {
      await getJson(install
        ? "/api/firmware/updates/confirm-on-device"
        : "/api/firmware/updates/download", { method: "POST" });
      $("fwDownloadStatus").textContent = install
        ? "Installation requested. Confirm Install and restart on the physical touchscreen."
        : "Downloading verified firmware...";
      button.disabled = true;
      // The request itself cannot reboot or install from the web UI.
      // A refresh restores the button if confirmation is postponed.
      if (install) await refreshFirmwareUpdateStatus();
    } catch (error) {
      showToast((install ? "Unable to request touchscreen confirmation: " :
        "Unable to begin firmware download: ") + error.message, true);
      await refreshFirmwareUpdateStatus();
    }
  });
  $("fwCheckNow").addEventListener("click", async () => {
    const button = $("fwCheckNow");
    button.disabled = true;
    try {
      await getJson("/api/firmware/updates/check", { method: "POST" });
      $("fwUpdateStatus").textContent = "Update check requested...";
      const deadline = Date.now() + 45000;
      while (Date.now() < deadline) {
        const data = await refreshFirmwareUpdateStatus({ signal: AbortSignal.timeout(5000) });
        if (data && !data.checkPending && !data.checking) break;
        await new Promise((resolve) => setTimeout(resolve, 1000));
      }
    } catch (error) {
      showToast("Cannot start update check", true);
    } finally {
      button.disabled = false;
    }
  });
  setInterval(() => {
    if (portalReady && !pageLoading && !requestBusy() && !document.hidden && activePage() === "maintenance")
      refreshFirmwareUpdateStatus();
  }, 15000);

  let firmwareUploadInProgress = false;
  async function uploadFirmware(file) {
    if (!file || !file.name.toLowerCase().endsWith(".bin")) {
      showToast("Choose a firmware .bin file", true);
      return;
    }
    if (firmwareUploadInProgress) {
      showToast("A firmware upload is already running.", true);
      return;
    }
    firmwareUploadInProgress = true;
    try {
      const readiness = await getJson("/api/firmware/updates?t=" + Date.now());
      if (readiness.otaSupported === false)
        throw new Error("No inactive OTA partition. An application-only USB recovery may be needed; do not erase P4 NVS.");
      if (readiness.otaSlotBytes && file.size > readiness.otaSlotBytes)
        throw new Error("Firmware exceeds the inactive OTA partition (" + fmtBytes(readiness.otaSlotBytes) + ").");
    } catch (error) {
      firmwareUploadInProgress = false;
      showToast("Cannot start firmware upload: " + error.message, true);
      return;
    }
    const fd = new FormData();
    fd.append("firmware", file);
    const xhr = new XMLHttpRequest();
    $("otaProgress").classList.add("show");
    $("otaBar").style.width = "0%";
    $("otaText").textContent = "Starting upload...";
    xhr.upload.onprogress = (e) => {
      if (e.lengthComputable) {
        const p = Math.round((e.loaded * 100) / e.total);
        $("otaBar").style.width = p + "%";
        $("otaText").textContent = "Uploading " + p + "%";
      }
    };
    xhr.onload = () => {
      firmwareUploadInProgress = false;
      let data = {};
      try {
        data = JSON.parse(xhr.responseText);
      } catch (e) {}
      if (xhr.status >= 200 && xhr.status < 300) {
        $("otaBar").style.width = "100%";
        $("otaText").textContent = "Update complete. Device is restarting. This page will refresh when it is back online.";
        showToast(data.message || "Firmware installed", false);
        waitForOtaRestart();
      } else {
        $("otaText").textContent = data.message || "Update failed";
        showToast($("otaText").textContent, true);
      }
    };
    xhr.onerror = () => {
      firmwareUploadInProgress = false;
      showToast("Firmware upload failed", true);
      $("otaText").textContent = "Upload failed";
    };
    xhr.onabort = () => {
      firmwareUploadInProgress = false;
      $("otaText").textContent = "Firmware upload cancelled";
    };
    xhr.open("POST", "/ota/upload");
    xhr.send(fd);
  }
  $("otaBrowse").addEventListener("click", () => $("otaFile").click());
  $("otaFile").addEventListener("change", () => uploadFirmware($("otaFile").files[0]));
  ["dragenter", "dragover"].forEach((n) =>
    $("otaDrop").addEventListener(n, (e) => {
      e.preventDefault();
      $("otaDrop").classList.add("drag");
    }),
  );
  ["dragleave", "drop"].forEach((n) =>
    $("otaDrop").addEventListener(n, (e) => {
      e.preventDefault();
      $("otaDrop").classList.remove("drag");
    }),
  );
  $("otaDrop").addEventListener("drop", (e) => uploadFirmware(e.dataTransfer.files[0]));

  function exportConfiguration() {
    const a = document.createElement("a");
    a.href = "/api/config/export?t=" + Date.now();
    a.download = "tactula-config-" + new Date().toISOString().slice(0, 10) + ".json";
    document.body.appendChild(a);
    a.click();
    a.remove();
    showToast("Configuration backup download started", false);
  }
  async function importConfiguration(file) {
    if (!file) return;
    if (file.size > 98304) {
      showToast("The configuration backup is too large", true);
      $("backupFile").value = "";
      return;
    }
    try {
      const raw = await file.text();
      let parsed;
      try {
        parsed = JSON.parse(raw);
      } catch (e) {
        throw new Error("The selected file is not valid JSON");
      }
      if (!parsed || !["tactula-config", "touchdeck-config"].includes(parsed.format))
        throw new Error("This is not a tactula-compatible configuration backup");
      if (!confirm("Restore this configuration and restart the device? WiFi credentials will be preserved."))
        return;
      $("backupImport").disabled = true;
      const data = await getJson("/api/config/import", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: raw,
      });
      showToast(data.message || "Configuration restored", false);
      $("backupImport").textContent = "Restarting...";
    } catch (e) {
      showToast(e.message, true);
      $("backupImport").disabled = false;
    } finally {
      $("backupFile").value = "";
    }
  }
  let nvsInspectBusy = false;
  let nvsInspectGeneration = 0;
  async function inspectNvsKeys(name, target, offset = 0) {
    if (nvsInspectBusy) return;
    nvsInspectBusy = true;
    const generation = nvsInspectGeneration;
    target.textContent = "Loading key metadata...";
    try {
      const data = await getJson("/api/nvs/keys?" + new URLSearchParams({namespace: name, offset: String(offset)}));
      if (generation !== nvsInspectGeneration) return;
      target.replaceChildren();
      const hint = document.createElement("p");
      hint.className = "field-hint";
      hint.textContent = "Payload bytes, not flash allocation. String sizes include the terminator. Values are never displayed.";
      target.append(hint);
      const list = document.createElement("dl");
      list.className = "nvs-key-list";
      for (const item of data.keys || []) {
        const row = document.createElement("div");
        const key = document.createElement("dt"), meta = document.createElement("dd");
        key.textContent = item.key;
        meta.textContent = item.type + (Number.isInteger(item.bytes) ? " · " + item.bytes + " bytes" : " · size unavailable") +
          (item.purpose ? " · " + item.purpose : "");
        row.append(key, meta);
        list.append(row);
      }
      target.append(list);
      if (!(data.keys || []).length) {
        const empty = document.createElement("p"); empty.textContent = "No keys on this page."; target.append(empty);
      }
      const controls = document.createElement("div"); controls.className = "nvs-actions";
      for (const [label, next, enabled] of [["Previous", Math.max(0, offset - 24), offset > 0],
          ["Next", offset + 24, data.more === true]]) {
        const b = document.createElement("button"); b.type = "button"; b.className = "btn";
        b.textContent = label; b.disabled = !enabled;
        b.addEventListener("click", () => inspectNvsKeys(name, target, next));
        controls.append(b);
      }
      target.append(controls);
    } catch (e) {
      if (generation === nvsInspectGeneration) target.textContent = "Could not inspect keys: " + e.message;
    } finally { nvsInspectBusy = false; }
  }
  async function refreshNvsStorage() {
    if (nvsInspectBusy) return;
    nvsInspectBusy = true;
    ++nvsInspectGeneration;
    const summary = $("nvsSummary"), rows = $("nvsNamespaces");
    $("nvsRefresh").disabled = true;
    rows.replaceChildren();
    summary.textContent = "Checking storage...";
    try {
      const data = await getJson("/api/nvs");
      const portable = data.portableSettings;
      const descriptions = {
        nvs: "No eligible saved settings have been migrated yet. Migration is automatic on boot.",
        prepared: "Settings file prepared. Cleanup will follow a verified healthy boot.",
        verified: "Verified settings file loaded. Cleanup will run automatically after healthy runtime and firmware verification.",
        active: "Automatic migration complete. Selected scalar settings use LittleFS.",
        paused: "Settings restored to NVS for downgrade. Automatic migration is paused.",
        prepare_failed: "Migration could not prepare the settings file or marker. Original settings retained; see debug logs.",
        cleanup_pending: "Settings file is active; cleanup was interrupted and will resume on the next healthy boot.",
        error: "Settings file unavailable or a save failed. Automatic cleanup blocked; see debug logs."
      };
      $("nvsPortableStatus").textContent = descriptions[portable] || "Migration not supported by this firmware.";
      const retry = portable === "paused" || portable === "prepare_failed";
      $("nvsPortablePrepare").classList.toggle("hidden", !retry);
      $("nvsPortablePrepare").disabled = !retry;
      $("nvsPortableRestore").disabled = !["verified", "active", "cleanup_pending"].includes(portable);
      summary.replaceChildren();
      const metrics = document.createElement("dl");
      metrics.className = "nvs-metrics";
      const metric = (label, value) => {
        const item = document.createElement("div");
        const title = document.createElement("dt"), number = document.createElement("dd");
        title.textContent = label; number.textContent = value;
        item.append(title, number); metrics.append(item);
      };
      metric("Entries used", data.used + " / " + data.total);
      metric("Available for storage", Number.isInteger(data.available) ? data.available : "Unavailable");
      metric("Total free", data.free);
      if (Number.isInteger(data.reserved)) metric("Reserved entries", data.reserved);
      summary.append(metrics);
      if (Number.isFinite(data.used) && Number.isFinite(data.total) && data.total > 0) {
        const meter = document.createElement("progress");
        meter.className = "nvs-meter";
        meter.max = data.total;
        meter.value = Math.max(0, Math.min(data.used, data.total));
        meter.setAttribute("aria-label", "NVS entries used");
        summary.append(meter);
      }
      const migration = document.createElement("p");
      migration.className = "field-hint";
      migration.textContent = "Legacy migration: " + (data.migrationComplete ? "verified" : "not marked complete") + ".";
      summary.append(migration);
      if (Number.isInteger(data.available) && data.available < 16) {
        const warning = document.createElement("p");
        warning.className = "nvs-low";
        warning.textContent = "Low available storage: saving settings may fail.";
        summary.append(warning);
      }
      const namespaces = Object.entries(data.namespaces || {}).sort(([a], [b]) => a.localeCompare(b));
      if (!namespaces.length) {
        const empty = document.createElement("p");
        empty.className = "field-hint"; empty.textContent = "No namespaces reported.";
        rows.append(empty);
      }
      for (const [name, info] of namespaces) {
        const group = document.createElement("div");
        group.className = "nvs-namespace";
        const row = document.createElement("div");
        row.className = "nvs-namespace-row";
        const identity = document.createElement("div");
        identity.className = "nvs-namespace-identity";
        const label = document.createElement("span");
        label.className = "nvs-namespace-name";
        label.textContent = name;
        identity.append(label);
        if (name === "jc8012") {
          const protectedLabel = document.createElement("span");
          protectedLabel.className = "nvs-namespace-note";
          protectedLabel.textContent = "Protected touchscreen firmware";
          identity.append(protectedLabel);
        }
        const count = document.createElement("span");
        count.className = "nvs-namespace-count";
        count.textContent = info.entries + (info.entries === 1 ? " entry" : " entries");
        const actions = document.createElement("div");
        actions.className = "nvs-actions";
        row.append(identity, count, actions);
        const detail = document.createElement("div");
        detail.className = "nvs-key-detail hidden";
        detail.id = "nvs-key-detail-" + rows.childElementCount;
        const inspect = document.createElement("button");
        inspect.type = "button"; inspect.className = "btn"; inspect.textContent = "Inspect keys";
        inspect.setAttribute("aria-expanded", "false");
        inspect.setAttribute("aria-controls", detail.id);
        inspect.addEventListener("click", () => {
          if (!detail.classList.contains("hidden")) {
            detail.classList.add("hidden"); inspect.textContent = "Inspect keys";
            inspect.setAttribute("aria-expanded", "false"); return;
          }
          if (nvsInspectBusy) return;
          detail.classList.remove("hidden"); inspect.textContent = "Hide keys";
          inspect.setAttribute("aria-expanded", "true");
          inspectNvsKeys(name, detail);
        });
        actions.append(inspect);
        if (info.cleanupAllowed) {
          const button = document.createElement("button");
          button.type = "button";
          button.className = "btn btn-danger";
          button.textContent = "Clear retired settings";
          button.addEventListener("click", async () => {
            const warning = name === "officebambu"
              ? "This permanently removes legacy printer credentials and configuration; you may need them again on older firmware or to configure the extension."
              : "This permanently removes the old bedroomdeck settings. Firmware that predates the migration may need reconfiguration.";
            const confirmation = prompt(warning + "\n\nType " + name + " to confirm.");
            if (confirmation !== name) return;
            button.disabled = true;
            try {
              const result = await getJson("/api/nvs/cleanup", {
                method: "POST",
                headers: {"X-Tactula-Cleanup": "1"},
                body: new URLSearchParams({namespace: name, confirmation})
              });
              showToast(result.message || "Retired settings cleared.");
            } catch (e) { showToast(e.message, true); }
            finally { await refreshNvsStorage(); }
          });
          actions.append(button);
        }
        group.append(row, detail);
        rows.append(group);
      }
    } catch (e) { summary.textContent = "Could not inspect storage: " + e.message; }
    finally { nvsInspectBusy = false; $("nvsRefresh").disabled = false; }
  }
  $("nvsRefresh").addEventListener("click", refreshNvsStorage);
  async function migrateNvsSettings(action) {
    if (nvsInspectBusy || firmwareUploadInProgress || awaitingOtaRestart) return;
    const warning = action === "prepare"
      ? "Retry or resume automatic migration? The device will restart and reclaim verified settings after a healthy boot."
      : "Restore all migrated values to NVS and pause automatic migration? This requires sufficient NVS space. The LittleFS file remains authoritative if any write fails.";
    if (prompt(warning + "\n\nType " + action + " to confirm.") !== action) return;
    nvsInspectBusy = true;
    $("nvsPortablePrepare").disabled = $("nvsPortableRestore").disabled = true;
    try {
      const result = await getJson("/api/nvs/migrate", {
        method: "POST", headers: {"X-Tactula-Cleanup": "1"},
        body: new URLSearchParams({action, confirmation: action})
      });
      showToast(result.message);
      waitForOtaRestart();
    } catch (e) { showToast(e.message, true); }
    finally {
      nvsInspectBusy = false;
      if (!awaitingOtaRestart) await refreshNvsStorage();
    }
  }
  $("nvsPortablePrepare").addEventListener("click", () => migrateNvsSettings("prepare"));
  $("nvsPortableRestore").addEventListener("click", () => migrateNvsSettings("restore"));
  $("backupExport").addEventListener("click", exportConfiguration);
  $("backupImport").addEventListener("click", () => $("backupFile").click());
  $("backupFile").addEventListener("change", () => importConfiguration($("backupFile").files[0]));

  // Bedroom PNG icons: upload to microSD, list, preview, and remove.
  const bedroomIconValid = (name) =>
    /^[a-z0-9_]+_(on|off)\.png$/.test(name) && name.length <= 64;
  // Weather artwork is managed by the pack installer, not the custom gallery.
  // Keep the complete device list for compatibility with existing tile artwork.
  const bedroomIconIsWeatherPack = (name) =>
    /^wc_(?:sky_|outline_anim_|outline_hd_|fill_|flat_).+_off\.png$/.test(name);
  let bedroomIconListRequest = 0;
  async function loadBedroomIcons(refresh = false) {
    const request = ++bedroomIconListRequest;
    const status = $("bedroomIconsStatus"), list = $("bedroomIconsList");
    try {
      const data = await getJson("/api/bedroom/icons?names=1" + (refresh ? "&refresh=1" : ""));
      if (request !== bedroomIconListRequest) return;
      const allNames = [...new Set((data.files || []).map((file) => file.name).filter(bedroomIconValid))];
      window.dispatchEvent(new CustomEvent("tactula:png-icons", { detail: { names: allNames, mounted: !!data.mounted } }));
      const names = allNames.filter(name => !bedroomIconIsWeatherPack(name));
      list.replaceChildren();
      const mounted = !!data.mounted;
      $("bedroomIconsBrowse").disabled = !mounted;
      status.textContent = mounted
        ? "microSD connected • " + names.length + " icon(s) saved"
        : "microSD not mounted. Enable it above, save and restart before uploading.";
      for (const name of names) {
        const card = document.createElement("div");
        card.style.cssText = "width:128px;padding:10px;border:1px solid var(--border,#444);border-radius:12px;text-align:center";
        const img = document.createElement("img");
        img.loading = "lazy";
        img.decoding = "async";
        img.src = "/api/bedroom/icons/file?n=" + encodeURIComponent(name) + "&v=" + Date.now();
        img.alt = name;
        img.style.cssText = "width:78px;height:78px;object-fit:contain;display:block;margin:auto auto 8px";
        const label = document.createElement("div");
        label.textContent = name;
        label.style.cssText = "overflow-wrap:anywhere;font-size:12px;margin-bottom:6px";
        const remove = document.createElement("button");
        remove.type = "button";
        remove.className = "btn btn-danger";
        remove.textContent = "Delete";
        remove.addEventListener("click", async () => {
          if (!confirm("Delete " + name + " from the microSD card?")) return;
          remove.disabled = true;
          try {
            const body = new URLSearchParams({ n: name });
            await getJson("/api/bedroom/icons/delete", { method: "POST", body });
            showToast("Deleted " + name, false);
            await loadBedroomIcons();
          } catch (e) { showToast(e.message, true); remove.disabled = false; }
        });
        card.append(img, label, remove);
        list.append(card);
      }
    } catch (e) {
      if (request !== bedroomIconListRequest) return;
      status.textContent = "Could not read icons: " + e.message;
      $("bedroomIconsBrowse").disabled = true;
    }
  }
  const weatherPackCard = $("weatherIconPacksCard");
  if (weatherPackCard) {
    // Install weather icon packs through the existing validated microSD PNG API.
    // Browser-side conversion keeps SVG parsing and animation off the ESP32.
    const WEATHER_SVGS = ['clear-day','clear-night','partly-cloudy-day','partly-cloudy-night',
      'cloudy','fog','hail','rain','thunderstorms','snow','wind'];
    async function weatherPng(style, slug) {
      const url='https://cdn.jsdelivr.net/npm/@meteocons/svg-static@0.1.0/'+style+'/'+slug+'.svg';
      const response=await fetch(url);
      if (!response.ok) throw new Error('Meteocons '+slug+': HTTP '+response.status);
      const svg=await response.blob();
      if (svg.size>250000 || !((svg.type||'').includes('svg') || svg.type==='text/plain'))
        throw new Error('Unexpected Meteocons SVG '+slug);
      const objectUrl=URL.createObjectURL(svg);
      try {
        const img=new Image();
        await new Promise((resolve,reject)=>{img.onload=resolve;img.onerror=()=>reject(new Error('Could not decode '+slug));img.src=objectUrl;});
        const canvas=document.createElement('canvas');
        canvas.width=canvas.height=64;
        const ctx=canvas.getContext('2d');
        if (!ctx) throw new Error('Canvas unavailable');
        ctx.drawImage(img,0,0,64,64);
        return await new Promise((resolve,reject)=>canvas.toBlob(b=>b?resolve(b):reject(new Error('Could not convert '+slug)),'image/png'));
      } finally { URL.revokeObjectURL(objectUrl); }
    }
    weatherPackCard.querySelectorAll('[data-wclock-install]').forEach(x=>{
      x.onclick=async()=>{
        const style=x.dataset.wclockInstall;
        const status=x.closest('.field').querySelector('[data-wclock-status]');
        const buttons=[...weatherPackCard.querySelectorAll('button')];
        buttons.forEach(b=>b.disabled=true);
        try {
          const check=await getJson('/api/bedroom/icons?names=1');
          if (!check.mounted) throw new Error('Insert or mount the microSD card first.');
          for(let i=0;i<WEATHER_SVGS.length;i++){
            const slug=WEATHER_SVGS[i];
            status.textContent='Installing '+style+' '+(i+1)+'/'+WEATHER_SVGS.length+': '+slug;
            const png=await weatherPng(style,slug);
            const name='wc_'+style+'_'+slug.replace(/-/g,'_')+'_off.png';
            const fd=new FormData();
            fd.append('icon',png,name);
            await getJson('/api/bedroom/icons/upload?n='+encodeURIComponent(name),{method:'POST',body:fd});
          }
          status.textContent='Meteocons '+style+' installed ('+WEATHER_SVGS.length+' icons).';
          await loadBedroomIcons();
        }catch(e){status.textContent='Install failed: '+e.message;}
        finally {buttons.forEach(b=>b.disabled=false);}
      };
    });
    const SKYCONS_STATES = ['clear-day','clear-night','partly-cloudy-day','partly-cloudy-night',
      'cloudy','rain','pouring','lightning','thunderstorms','hail','sleet','snow','wind','windy-variant','fog','exceptional'];
    // Original Tactula outline artwork. Render only in the browser installer;
    // the device uses its existing eight-frame PNG playback pipeline.
    function drawTactulaWeather(ctx,slug,index,size) {
      const t=2*Math.PI*index/8;
      ctx.save();ctx.scale(size/64,size/64);
      ctx.strokeStyle='#fff';ctx.fillStyle='#fff';
      ctx.lineWidth=2.8;ctx.lineCap='round';ctx.lineJoin='round';
      function line(x,y,a,b){ctx.beginPath();ctx.moveTo(x,y);ctx.lineTo(a,b);ctx.stroke();}
      function circle(x,y,r){ctx.beginPath();ctx.arc(x,y,r,0,Math.PI*2);ctx.stroke();}
      function star(x,y,r,phase){
        ctx.save();ctx.globalAlpha=.72+.28*Math.cos(t+phase);
        ctx.translate(x,y);ctx.scale(r,r);
        ctx.beginPath();ctx.moveTo(0,-1);ctx.quadraticCurveTo(.12,-.12,1,0);
        ctx.quadraticCurveTo(.12,.12,0,1);ctx.quadraticCurveTo(-.12,.12,-1,0);
        ctx.quadraticCurveTo(-.12,-.12,0,-1);ctx.closePath();ctx.fill();ctx.restore();
      }
      function moon(x,y,s){
        ctx.save();ctx.translate(x,y);ctx.scale(s,s);
        ctx.beginPath();ctx.moveTo(3,-18);
        ctx.bezierCurveTo(-23,-21,-28,14,-6,22);
        ctx.bezierCurveTo(5,26,18,19,21,8);
        ctx.bezierCurveTo(1,15,-9,-3,3,-18);
        ctx.closePath();ctx.stroke();ctx.restore();
      }
      function sun(x,y,s){
        ctx.save();ctx.translate(x,y);ctx.scale(s,s);circle(0,0,12);
        ctx.rotate(t/8);
        for(let k=0;k<8;k++){let a=k*Math.PI/4;line(Math.cos(a)*18,Math.sin(a)*18,Math.cos(a)*24,Math.sin(a)*24);}
        ctx.restore();
      }
      function cloud(x,y,s){
        ctx.save();ctx.translate(x,y);ctx.scale(s,s);
        ctx.beginPath();ctx.moveTo(-17,11);
        ctx.bezierCurveTo(-31,11,-31,-7,-18,-9);
        ctx.bezierCurveTo(-14,-25,6,-26,13,-10);
        ctx.bezierCurveTo(29,-13,34,11,18,11);
        ctx.closePath();ctx.stroke();ctx.restore();
      }
      if(slug==='clear-night'){
        moon(28,31,.94);star(47,14,4.8,0);star(54,29,3.2,2);star(35,8,2.6,4);
      }else if(slug==='clear-day'){sun(32,32,1);
      }else if(slug.startsWith('partly-cloudy')){
        const shift=2*Math.sin(t);
        if(slug.endsWith('night')){moon(22,22,.65);star(40,9,3.3,0);star(48,19,2.5,2);}
        else sun(22,23,.73);
        // Mask the rear icon with the cloud silhouette, retaining transparency.
        ctx.save();ctx.translate(36+shift,40);ctx.scale(.82,.82);
        ctx.globalCompositeOperation='destination-out';
        ctx.beginPath();ctx.moveTo(-17,11);ctx.bezierCurveTo(-31,11,-31,-7,-18,-9);
        ctx.bezierCurveTo(-14,-25,6,-26,13,-10);ctx.bezierCurveTo(29,-13,34,11,18,11);ctx.closePath();
        ctx.fill();ctx.lineWidth=5;ctx.stroke();ctx.restore();
        cloud(36+shift,40,.82);
      }else if(slug==='cloudy'){
        // Readable motion even when the weather clock scales to ~32px.
        cloud(32+5*Math.sin(t),32+2*Math.cos(t),.85);
      }else if(slug==='fog'){
        cloud(32,23,.78);
        for(let k=0;k<3;k++){let x=3*Math.sin(t+k);line(12+x,42+k*7,51+x,42+k*7);}
      }else if(slug==='exceptional'){
        // Rotating storm spiral for the generic exceptional condition.
        ctx.save();ctx.translate(32,32);ctx.rotate(t);circle(0,0,4);
        for(let k=0;k<3;k++){
          ctx.rotate(2*Math.PI/3);ctx.beginPath();ctx.moveTo(7,0);
          ctx.bezierCurveTo(24,-12,29,8,17,20);ctx.stroke();
        }
        ctx.restore();
      }else if(slug==='wind'||slug==='windy-variant'){
        if(slug==='windy-variant')cloud(32,17,.52);
        for(let k=0;k<3;k++){
          const y=(slug==='windy-variant'?34:17)+k*(slug==='windy-variant'?10:14),x=3*Math.sin(t+k);
          ctx.beginPath();ctx.moveTo(7+x,y);ctx.lineTo(39+x,y);
          ctx.bezierCurveTo(54+x,y,56+x,y-12,47+x,y-10);ctx.stroke();
        }
      }else{
        cloud(32,23,.85);
        const storm=slug==='lightning'||slug==='thunderstorms';
        if(storm){
          // Keep the bolt recognisable throughout the loop, with a subtle pulse.
          ctx.save();ctx.globalAlpha=.52+.48*Math.pow(Math.max(0,Math.cos(t)),2);
          ctx.beginPath();ctx.moveTo(31,34);ctx.lineTo(23,46);ctx.lineTo(33,46);
          ctx.lineTo(28,60);ctx.lineTo(43,42);ctx.lineTo(33,42);ctx.lineTo(38,34);
          ctx.stroke();ctx.restore();
        }
        const n=slug==='lightning'?0:slug==='pouring'?6:slug==='thunderstorms'?2:3;
        for(let k=0;k<n;k++){
          const phase=(index/8+k/Math.max(1,n))%1;
          const x=storm?(k===0?12:52):n===6?10+k*8.8:17+k*15;
          const y=39+phase*15;
          ctx.save();ctx.globalAlpha=Math.min(1,phase*5,(1-phase)*5);
          if(slug==='snow'||(slug==='sleet'&&k===1)){
            for(let a=0;a<3;a++){let q=a*Math.PI/3;line(x-4*Math.cos(q),y-4*Math.sin(q),x+4*Math.cos(q),y+4*Math.sin(q));}
          }else if(slug==='hail'){
            circle(x,y,2.7);
          }else if(slug==='pouring'){
            line(x+3,y-5,x-3,y+5);
          }else line(x+2,y-3,x-2,y+4);
          ctx.restore();
        }
      }
      ctx.restore();
    }
    async function skyconsAtlas(slug,size=64) {
      const frame=document.createElement('canvas');frame.width=frame.height=size;
      const ctx=frame.getContext('2d');
      const atlas=document.createElement('canvas');atlas.width=8*size;atlas.height=size;
      const output=atlas.getContext('2d');
      if(!ctx||!output) throw new Error('Canvas unavailable');
      for(let i=0;i<8;i++){
        ctx.clearRect(0,0,size,size);
        drawTactulaWeather(ctx,slug,i,size);
        output.drawImage(frame,i*size,0);
      }
      const blob=await new Promise((resolve,reject)=>
        atlas.toBlob(x=>x?resolve(x):reject(new Error('PNG conversion failed')),'image/png'));
      if (blob.size>512*1024) throw new Error('Sprite PNG exceeds 512 KB');
      return blob;
    }
    weatherPackCard.querySelectorAll('[data-skycons-install]').forEach(button=>{
      button.onclick=async()=>{
        const status=button.closest('.field').querySelector('[data-wclock-status]');
        const buttons=[...weatherPackCard.querySelectorAll('button')];
        buttons.forEach(b=>b.disabled=true);
        try {
          const check=await getJson('/api/bedroom/icons?names=1');
          if(!check.mounted) throw new Error('Insert or mount the microSD card first.');
          for(let i=0;i<SKYCONS_STATES.length;i++){
            const slug=SKYCONS_STATES[i];
            status.textContent='Installing animated Tactula '+(i+1)+'/'+SKYCONS_STATES.length+': '+slug;
            const png=await skyconsAtlas(slug);
            const name='wc_outline_anim_'+slug.replace(/-/g,'_')+'_off.png';
            const form=new FormData();
            form.append('icon',png,name);
            await getJson('/api/bedroom/icons/upload?n='+encodeURIComponent(name),{method:'POST',body:form});
            if(check.skyconsHdFrameSize===160){
              status.textContent='Installing HD Tactula '+(i+1)+'/'+SKYCONS_STATES.length+': '+slug;
              // Install individually decoded HD frames, avoiding the 1280px atlas.
              const canvas=document.createElement('canvas');
              canvas.width=canvas.height=160;
              const ctx=canvas.getContext('2d');
              if(!ctx) throw new Error('Cannot render HD weather '+slug);
              for(let f=0;f<8;f++){
                status.textContent='Installing HD Tactula '+(i+1)+'/'+SKYCONS_STATES.length+': '+slug+' ('+(f+1)+'/8)';
                ctx.clearRect(0,0,160,160);
                drawTactulaWeather(ctx,slug,f,160);
                const hd=await new Promise((resolve,reject)=>canvas.toBlob(b=>b?resolve(b):reject(new Error('HD PNG conversion failed')),'image/png'));
                const hdName='wc_outline_hd_'+slug.replace(/-/g,'_')+'_f'+f+'_off.png';
                const hdForm=new FormData();
                hdForm.append('icon',hd,hdName);
                await getJson('/api/bedroom/icons/upload?n='+encodeURIComponent(hdName),{method:'POST',body:hdForm});
              }
            }
          }
          status.textContent='Animated Tactula weather installed ('+SKYCONS_STATES.length+' icons'+(check.skyconsHdFrameSize===160?' + HD pack':'')+').';
          await loadBedroomIcons();
        }catch(e){status.textContent='Weather installation failed: '+e.message;}
        finally {buttons.forEach(b=>b.disabled=false);}
      };
    });
  }
  $("bedroomIconsBrowse").addEventListener("click", () => $("bedroomIconsFiles").click());
  $("bedroomIconsRefresh").addEventListener("click", () => loadBedroomIcons(true));
  $("bedroomIconsFiles").addEventListener("change", async () => {
    const files = Array.from($("bedroomIconsFiles").files || []);
    if (!files.length) return;
    const reserved = files.find(file => bedroomIconIsWeatherPack(file.name));
    if (reserved) {
      showToast("Weather pack filename is reserved: " + reserved.name, true);
      $("bedroomIconsFiles").value = "";
      return;
    }
    const invalid = files.find((file) => !bedroomIconValid(file.name) ||
      file.size < 33 || file.size > 512 * 1024 || file.type && file.type !== "image/png");
    if (invalid) {
      showToast("Invalid PNG: " + invalid.name + " (use lowercase name_on/off.png, max 512 KB)", true);
      $("bedroomIconsFiles").value = "";
      return;
    }
    $("bedroomIconsBrowse").disabled = true;
    try {
      for (const file of files) {
        // PNG's leading IHDR chunk stores width and height as big-endian values.
        const header = new DataView(await file.slice(0, 24).arrayBuffer());
        if (header.getUint32(0) !== 0x89504e47 || header.getUint32(4) !== 0x0d0a1a0a ||
            header.getUint32(8) !== 13 || header.getUint32(12) !== 0x49484452)
          throw new Error(file.name + ": invalid PNG header");
        const width = header.getUint32(16), height = header.getUint32(20);
        if (!width || !height || width > 256 || height > 256)
          throw new Error(file.name + ": " + width + "×" + height + " pixels. Maximum is 256×256.");
      }
    } catch (e) {
      showToast(e.message, true);
      $("bedroomIconsFiles").value = "";
      $("bedroomIconsBrowse").disabled = false;
      return;
    }
    let uploaded = 0;
    for (const file of files) {
      try {
        $("bedroomIconsStatus").textContent = "Uploading " + file.name + " (" + (uploaded + 1) + "/" + files.length + ")...";
        const fd = new FormData();
        fd.append("icon", file, file.name);
        await getJson("/api/bedroom/icons/upload?n=" + encodeURIComponent(file.name), {
          method: "POST", body: fd
        });
        uploaded++;
      } catch (e) {
        showToast(file.name + ": " + e.message, true);
        break;
      }
    }
    $("bedroomIconsFiles").value = "";
    await loadBedroomIcons();
    if (uploaded === files.length) showToast(uploaded + " icon(s) saved to microSD", false);
  });
  // Internal flash LittleFS: never auto-format a failed mount, because the
  // partition may contain recoverable user files from an older installation.
  async function loadFlashStorage() {
    try {
      const data = await getJson("/api/storage?t=" + Date.now());
      $("flashStorageRecovery").classList.toggle("hidden", !!data.mounted);
      $("flashStorageStatus").textContent = data.mounted
        ? "Mounted · " + fmtBytes(data.used) + " used of " + fmtBytes(data.total)
        : "Not mounted. Pages and tiles cannot be saved until storage is repaired or initialized.";
    } catch (e) {
      $("flashStorageStatus").textContent = "Unable to check storage: " + e.message;
      $("flashStorageRecovery").classList.add("hidden");
    }
  }
  async function loadStorageStatus() {
    await loadFlashStorage();
    try {
      const data = await wallApi("walls?o=l&gallery=m&limit=1");
      const sd = data.sd;
      $("sdFormat").classList.toggle("hidden", !sd.enabled || sd.supported === false);
      if (sd.supported === false) {
        $("sdState").textContent = "microSD unavailable on this firmware. Use internal flash storage.";
        return;
      }
      $("sdState").textContent =
        (sd.format ? "Format at the last restart: " + sd.format + "\n" : "") +
        (!sd.enabled
        ? "Not enabled"
        : !sd.mounted
          ? "Card not mounted" +
            (sd.error ? " (" + sd.error + ")" : "") +
            " - using internal storage. " +
            (/not accepted/.test(sd.error || "")
              ? "Format card below erases it and makes it readable."
              : "Power the deck off and on to retry.") +
            (sd.log ? "\n" + sd.log : "")
          : "Mounted" +
            (sd.mode ? " (" + sd.mode + ")" : "") +
            ": " +
            Math.floor(data.free / 1048576) +
            " MB free of " +
            Math.floor(data.total / 1048576) +
            " MB - My pictures: " +
            sd.own.join(" landscape / ") +
            " portrait; Daily: " +
            sd.daily.join(" landscape / ") +
            " portrait" +
            (sd.root ? "\nStorage root: " + sd.root : "") +
            (sd.migration ? "\n" + sd.migration : ""));
    } catch (e) {
      $("sdState").textContent = "Unable to check microSD card: " + e.message;
    }
  }
  $("flashInitializeConfirm").addEventListener("input", () => {
    $("flashInitialize").disabled =
      $("flashInitializeConfirm").value.trim() !== "FORMAT INTERNAL FLASH";
  });
  $("flashInitialize").addEventListener("click", async () => {
    if ($("flashInitializeConfirm").value.trim() !== "FORMAT INTERNAL FLASH") return;
    if (!confirm("PERMANENTLY ERASE the internal flash filesystem? Existing deck.json, icons and pictures will be lost. This cannot be undone.")) return;
    const button = $("flashInitialize");
    button.disabled = true;
    try {
      const response = await getJson("/api/storage/initialize", {
        method: "POST",
        body: new URLSearchParams({confirmation: "FORMAT INTERNAL FLASH"}),
      });
      $("flashInitializeConfirm").value = "";
      showToast(response.message || "Internal flash initialized", false);
      await loadFlashStorage();
    } catch (e) {
      showToast(e.message, true);
      button.disabled = false;
    }
  });
  function updateFactoryReset() {
    const ready = $("factoryConfirm").value.trim() === "RESET";
    $("factoryReset").disabled = !ready;
  }
  $("factoryConfirm").addEventListener("input", updateFactoryReset);
  $("sdCard").addEventListener("change", () => {
    $("sdSave").disabled = $("sdCard").checked === !!config.display.sdCard;
  });
  $("sdSave").addEventListener("click", async () => {
    try {
      $("sdSave").disabled = true;
      const body = new URLSearchParams($("sdCard").checked ? { sdCard: "1" } : {});
      const data = await getJson("/save/sd", { method: "POST", body });
      showToast(data.message || "Saved", false);
      if (data.restarting) {
        $("sdSave").textContent = "Restarting...";
        setTimeout(() => location.reload(), 5000);
      }
    } catch (e) {
      showToast(e.message, true);
      $("sdSave").disabled = false;
    }
  });
  $("sdFormat").addEventListener("click", async () => {
    if (!confirm("Erase everything on the microSD card (pictures, brand icons) and create a new FAT file system?"))
      return;
    try {
      $("sdFormat").disabled = true;
      const body = new URLSearchParams({ confirmation: "FORMAT" });
      const data = await getJson("/api/sd/format", { method: "POST", body });
      showToast(data.message || "Formatting", false);
      $("sdFormat").textContent = "Restarting...";
      setTimeout(() => location.reload(), 8000);
    } catch (e) {
      showToast(e.message, true);
      $("sdFormat").disabled = false;
    }
  });
  $("factoryReset").addEventListener("click", async () => {
    if ($("factoryConfirm").value.trim() !== "RESET") return;
    if (!confirm("Erase all settings and WiFi credentials? The device will restart in setup mode.")) return;
    try {
      $("factoryReset").disabled = true;
      $("factoryConfirm").disabled = true;
      const body = new URLSearchParams({ confirmation: "RESET" });
      const data = await getJson("/api/factory-reset", {
        method: "POST",
        headers: { "Content-Type": "application/x-www-form-urlencoded" },
        body,
      });
      showToast(data.message || "Factory reset complete", false);
      $("factoryReset").textContent = "Restarting...";
    } catch (e) {
      showToast(e.message, true);
      $("factoryConfirm").disabled = false;
      updateFactoryReset();
    }
  });

  /* Glass galleries: crop and upload sequentially to bound device memory use. */
  /* Help tips: long hints (or ones marked data-tip) fold behind a "?" next to
   their label, card title or check text. Hints with an id are filled by code,
   and hints with nothing to hang on stay as they are. */
  function tipButton(target) {
    const b = document.createElement("button");
    b.type = "button";
    b.className = "tip-btn";
    b.textContent = "?";
    b.setAttribute("aria-label", "More info");
    b.setAttribute("aria-expanded", "false");
    b.onclick = (e) => {
      e.preventDefault();
      e.stopPropagation();
      const open = target.classList.toggle("tip-open");
      b.setAttribute("aria-expanded", open ? "true" : "false");
    };
    return b;
  }
  function initHelpTips() {
    const fold = (el) =>
      !el.id && (el.hasAttribute("data-tip") || el.textContent.replace(/\s+/g, " ").trim().length >= 80);
    qa(".ct-hint").forEach((el) => {
      const host = el.closest(".check-text")?.querySelector("strong");
      if (!fold(el) || !host || host.querySelector(".tip-btn")) return;
      host.appendChild(tipButton(el));
      el.classList.add("tip");
    });
    qa("p.field-hint").forEach((el) => {
      const prev = el.previousElementSibling;
      const title = prev?.classList.contains("card-head") ? prev.querySelector(".card-title") : prev;
      const host = title?.classList.contains("card-title")
        ? title
        : el.closest(".field")?.querySelector(".field-label") ||
          (prev?.classList.contains("field") ? prev.querySelector(".field-label") : null);
      if (!fold(el) || !host || host.querySelector(".tip-btn")) return;
      host.appendChild(tipButton(el));
      el.classList.add("tip");
    });
  }
  const walls = {
    l: { files: [], selected: new Set(), loaded: 24 },
    p: { files: [], selected: new Set(), loaded: 24 },
  };
  let wallSource = 0,
    wallView = 0;
  function wallGallery() {
    return wallSource === 2 ? $("wallBrowse").value : (wallSource === 1 || wallSource === 3) ? "d" : "m";
  }
  function resetWalls() {
    wallView++;
    wallCache = Math.max(Date.now(), wallCache + 1);
    for (const o of ["l", "p"]) {
      walls[o].loaded = 24;
      walls[o].files = [];
      walls[o].selected.clear();
      wallRender(o);
    }
    if (portalReady && activePage() === "wallpapers") wallStatus();
  }
  function setWallSource(source) {
    $("wallBrowseField").classList.toggle("hidden", source !== 2);
    if (wallSource === source) return;
    wallSource = source;
    resetWalls();
  }
  $("wallBrowse").onchange = (e) => {
    e.stopPropagation();
    resetWalls();
  };
  $("wallBrowse").oninput = (e) => e.stopPropagation();
  let wallBusy = false,
    wallRefreshing = false,
    wallRefreshPending = false,
    wallCache = Date.now();
  async function wallApi(path, method = "GET", body) {
    const r = await fetch("/api/deck/" + path, { method, body, cache: "no-store" });
    const j = await r.json().catch(() => ({}));
    if (!r.ok) throw new Error(j.message || "HTTP " + r.status);
    return j;
  }
  function wallButtons() {
    $("wallBrowse").disabled = wallBusy;
    for (const o of ["l", "p"]) {
      const s = walls[o];
      $("wallMore_" + o).disabled = wallBusy || wallRefreshing;
      $("wallPick_" + o).disabled = wallBusy || wallSource === 1 || wallSource === 3;
      $("wallHint_" + o).textContent =
        wallGallery() === "d"
          ? (wallSource === 3 ? "Pictures downloaded from your assigned Companion galleries." : "Daily pictures, downloaded by the deck. Uploads go to My pictures.")
          : "Add pictures or drop them here.";
      $("wallShow_" + o).disabled = wallBusy || s.selected.size !== 1 ||
        (wallSource === 3 && !s.files.some(f => s.selected.has(f.n) && ((f.usage ?? 3) & 1)));
      $("wallDelete_" + o).disabled = wallBusy || !s.selected.size;
      $("wallAll_" + o).disabled = wallBusy || !s.files.length;
      qa("button", $("wallLegacy_" + o)).forEach((b) => (b.disabled = wallBusy));
    }
  }
  const wallThumbQueue = new Set();
  let wallThumbLoading = false;
  const wallThumbObserver = new IntersectionObserver((entries) => {
    for (const { target, isIntersecting } of entries) {
      if (isIntersecting) wallThumbQueue.add(target);
      else wallThumbQueue.delete(target);
    }
    loadWallThumbnails();
  }, { rootMargin: "200px" });

  function requestWallThumbnail(img, url) {
    return new Promise((resolve) => {
      const finish = (loaded) => {
        clearTimeout(timeout);
        img.onload = img.onerror = null;
        resolve(loaded);
      };
      const timeout = setTimeout(() => {
        finish(false);
        img.removeAttribute("src");
      }, 12000);
      img.onload = () => finish(true);
      img.onerror = () => finish(false);
      img.src = url;
    });
  }

  async function loadWallThumbnails() {
    if (wallThumbLoading) return;
    wallThumbLoading = true;
    try {
      // The ESP32 serves one request at a time. Load visible thumbnails in
      // sequence and give transient failures a fresh request.
      for (const img of wallThumbQueue) {
        wallThumbQueue.delete(img);
        wallThumbObserver.unobserve(img);
        if (!img.isConnected) continue;
        const thumbnail = img.parentElement;
        thumbnail.dataset.state = "loading";
        const url = img.dataset.wallSrc;
        let loaded = false;
        for (let attempt = 0; attempt < 3 && img.isConnected && !loaded; attempt++) {
          if (attempt) await new Promise((resolve) => setTimeout(resolve, 300 * attempt));
          if (!img.isConnected) break;
          loaded = await requestWallThumbnail(img, attempt ? url + "&retry=" + attempt : url);
        }
        thumbnail.dataset.state = loaded ? "ready" : "error";
      }
    } finally {
      wallThumbLoading = false;
    }
  }

  function wallRender(o) {
    const s = walls[o],
      grid = $("wallGrid_" + o);
    s.selected = new Set([...s.selected].filter((n) => s.files.some((f) => f.n === n)));
    // The status poll re-renders every 5 s: skip when nothing changed and reuse
    // the <img> nodes, or the one-request-at-a-time device restarts every thumbnail.
    const sig = [
      wallCache,
      s.current,
      s.pinned,
      s.free,
      s.legacy,
      s.count,
      ...s.files.map((f) => f.n + ":" + (f.usage ?? 3)),
      "|",
      ...s.selected,
    ].join(",");
    if (sig === s.sig) return;
    s.sig = sig;
    if (s.imgsFor !== wallCache) {
      for (const img of s.imgs?.values() ?? []) {
        wallThumbObserver.unobserve(img);
        wallThumbQueue.delete(img);
      }
      s.imgs = new Map();
      s.imgsFor = wallCache;
    }
    grid.replaceChildren();
    for (const f of s.files) {
      const button = document.createElement("button");
      button.type = "button";
      button.className = "btn";
      const sel = s.selected.has(f.n);
      button.style.cssText =
        "position:relative;display:flex;flex-direction:column;gap:5px;padding:5px;white-space:normal;border-width:2px";
      button.setAttribute("aria-pressed", sel ? "true" : "false");
      button.title = f.n;
      let img = s.imgs.get(f.n);
      if (!img) {
        img = document.createElement("img");
        img.alt = f.n;
        img.dataset.wallSrc =
          "/api/deck/walls/file?o=" +
          o +
          "&gallery=" +
          wallGallery() +
          "&n=" +
          encodeURIComponent(f.n) +
          "&v=" +
          wallCache;
        const thumbnail = document.createElement("span");
        thumbnail.className = "wall-thumbnail";
        thumbnail.dataset.state = "queued";
        thumbnail.appendChild(img);
        s.imgs.set(f.n, img);
        wallThumbObserver.observe(img);
      }
      const label = document.createElement("span");
      label.style.cssText = "font-size:11px;min-height:14px;color:var(--accent)";
      const usage = wallSource === 3 ? ({0:"Pending",1:"Wallpaper",2:"Photo frame",3:"Both"}[f.usage ?? 3] || "") : "";
      label.textContent = [usage, s.current === f.n ? "Current" : "", s.pinned === f.n ? "Pinned" : ""]
        .filter(Boolean)
        .join(" - ");
      button.style.borderColor = sel ? "var(--accent)" : "";
      const mark = document.createElement("span");
      mark.textContent = sel ? "\u2713" : "";
      mark.style.cssText =
        "position:absolute;top:9px;right:9px;width:20px;height:20px;border-radius:50%;display:" +
        (sel ? "flex" : "none") +
        ";align-items:center;justify-content:center;font-size:13px;background:var(--accent);color:#fff";
      button.append(img.parentElement, label, mark);
      button.onclick = () => {
        if (wallBusy) return;
        if (s.selected.has(f.n)) s.selected.delete(f.n);
        else s.selected.add(f.n);
        wallRender(o);
      };
      grid.appendChild(button);
    }
    $("wallSpace_" + o).textContent =
      (wallSource === 2 ? (wallGallery() === "d" ? "Daily: " : "My pictures: ") : "") +
      s.files.length +
      " of " +
      (s.count || 0) +
      " pictures - about " +
      Math.max(0, Math.floor(((s.free || 0) - 256 * 1024) / (60 * 1024))) +
      " more pictures fit";
    $("wallMore_" + o).classList.toggle("hidden", s.files.length >= (s.count || 0));
    $("wallMore_" + o).disabled = wallBusy || wallRefreshing;
    const legacy = $("wallLegacy_" + o);
    legacy.replaceChildren();
    if (s.legacy) {
      legacy.append(document.createTextNode("Old single picture in use - "));
      const remove = document.createElement("button");
      remove.type = "button";
      remove.className = "btn";
      remove.textContent = "Remove";
      remove.onclick = () => wallAction(o, "wallpaper/remove?o=" + o);
      legacy.appendChild(remove);
    }
    wallButtons();
  }
  async function wallStatus() {
    if (wallRefreshing) { wallRefreshPending = true; return; }
    wallRefreshing = true;
    const view = wallView,
      gallery = wallGallery();
    try {
      for (const o of ["l", "p"]) {
        const s = walls[o];
        let data,
          files = [];
        for (let offset = 0; offset < s.loaded; offset += 24) {
          data = await wallApi("walls?o=" + o + "&gallery=" + gallery + "&offset=" + offset + "&limit=24");
          if (view !== wallView) return;
          files.push(...data.files);
          if (offset + 24 >= data.count) break;
        }
        Object.assign(s, data, { files });
        const sd = data.sd;
        wallpaperSdMounted = !!sd.mounted;
        updateDailyFields();
        $("sdWallState").innerHTML = !sd.enabled
          ? 'Pictures are stored internally. To use a microSD card, enable it in <a href="#" data-page="storage">Storage &gt; microSD card</a>.'
          : !sd.mounted
            ? 'microSD card not mounted, using internal storage. See <a href="#" data-page="storage">Storage &gt; microSD card</a>.'
            : "Stored on the microSD card.";
        wallRender(o);
      }
    } catch (e) {
      showToast(e.message, true);
    } finally {
      wallRefreshing = false;
      for (const o of ["l", "p"]) $("wallMore_" + o).disabled = wallBusy;
      if (view !== wallView || wallRefreshPending) {
        wallRefreshPending = false;
        wallStatus();
      }
    }
  }
  // bust: after deletes, as names are reused once the newest files are gone.
  async function wallAction(o, path, bust = true) {
    if (wallBusy) return;
    wallBusy = true;
    wallButtons();
    try {
      await wallApi(path + "&gallery=" + wallGallery(), "POST");
      if (bust) wallCache = Date.now();
      await wallStatus();
    } catch (e) {
      showToast(e.message, true);
    } finally {
      wallBusy = false;
      wallButtons();
    }
  }
  async function wallJpeg(file, o) {
    const img = await createImageBitmap(file);
    try {
      const c = document.createElement("canvas");
      c.width = o === "l" ? 480 : 320;
      c.height = o === "l" ? 320 : 480;
      const scale = Math.max(c.width / img.width, c.height / img.height),
        w = img.width * scale,
        h = img.height * scale;
      const ctx = c.getContext("2d");
      ctx.imageSmoothingEnabled = true;
      ctx.imageSmoothingQuality = "high";
      ctx.drawImage(img, (c.width - w) / 2, (c.height - h) / 2, w, h);
      return await new Promise((resolve, reject) =>
        c.toBlob(
          (blob) => (blob ? resolve(blob) : reject(new Error("JPEG conversion failed"))),
          "image/jpeg",
          0.9,
        ),
      );
    } finally {
      img.close();
    }
  }
  async function wallBatch(o, files) {
    if (wallBusy || !files.length) return;
    wallBusy = true;
    wallButtons();
    $("wallErrors_" + o).replaceChildren();
    let stored = 0,
      attempted = 0;
    try {
      for (let i = 0; i < files.length; i++) {
        attempted = i + 1;
        $("wallProgress_" + o).textContent = i + 1 + " / " + files.length;
        try {
          const blob = await wallJpeg(files[i], o),
            form = new FormData();
          form.append("wall", blob, "wall.jpg");
          await wallApi("walls?o=" + o + "&i=" + (i + 1) + "&c=" + files.length, "POST", form);
          stored++;
        } catch (e) {
          const line = document.createElement("div");
          line.textContent = files[i].name + ": " + e.message;
          $("wallErrors_" + o).appendChild(line);
          if (e.message === "flash full") break;
        }
      }
    } finally {
      $("wallProgress_" + o).textContent = attempted + " / " + files.length + " - " + stored + " stored";
      wallCache = Date.now();
      // Uploads land in My pictures: show them when Both was browsing Daily.
      if (wallSource === 2 && stored && $("wallBrowse").value !== "m") {
        $("wallBrowse").value = "m";
        resetWalls();
      } else await wallStatus();
      wallBusy = false;
      wallButtons();
    }
  }
  for (const o of ["l", "p"]) {
    $("wallMore_" + o).onclick = () => {
      if (wallBusy || wallRefreshing) return;
      walls[o].loaded += 24;
      wallStatus();
    };
    $("wallPick_" + o).onclick = () => $("wallFile_" + o).click();
    $("wallFile_" + o).oninput = (e) => e.stopPropagation();
    $("wallFile_" + o).onchange = (e) => {
      e.stopPropagation();
      const files = [...e.target.files];
      e.target.value = "";
      wallBatch(o, files);
    };
    const gallery = $("wallGallery_" + o);
    gallery.ondragover = (e) => {
      e.preventDefault();
      e.dataTransfer.dropEffect = wallBusy || wallSource === 1 || wallSource === 3 ? "none" : "copy";
    };
    gallery.ondrop = (e) => {
      e.preventDefault();
      if (wallSource !== 1 && wallSource !== 3) wallBatch(o, [...e.dataTransfer.files]);
    };
    $("wallShow_" + o).onclick = () =>
      wallAction(o, "walls/show?o=" + o + "&n=" + encodeURIComponent([...walls[o].selected][0]), false);
    $("wallDelete_" + o).onclick = () =>
      wallAction(o, "walls/delete?o=" + o + "&n=" + encodeURIComponent([...walls[o].selected].join(",")));
    $("wallAll_" + o).onclick = () => {
      if (confirm("Delete all " + (o === "l" ? "landscape" : "portrait") + " pictures?"))
        wallAction(o, "walls/delete?o=" + o + "&n=*");
    };
  }
  /* Daily pictures: status line, Download now, gallery refresh when the source or set changes. */
  let dailyActive = false,
    dailyRunning = false,
    dailyTick = 0,
    dailySnapshot = null,
    dailyPolling = false;
  function dailyText(d) {
    if (d.running) return d.step + " - " + ((d.got?.[0] || 0) + (d.got?.[1] || 0)) + " of " + ((d.want?.[0] || 0) + (d.want?.[1] || 0)) + " stored";
    if (d.source === 3 && d.fullGallery) {
      const parts = [d.companionReady ? "Companion connected" : "Companion unavailable — using cache", d.syncCurrent ? "Up to date" : "Synchronisation pending", "Automatic · microSD", `${d.files[0]} landscape / ${d.files[1]} portrait cached`];
      if (d.want) parts.push(`${d.want[0]+d.want[1]} assigned (last manifest)`, `${Math.max(0,d.want[0]+d.want[1]-(d.got?.[0]||0)-(d.got?.[1]||0))} pending (last sync)`);
      parts.push(d.lastRun ? "Last synchronised " + new Date(d.lastRun*1000).toLocaleString() : "Not synchronised yet");
      if (d.error) parts.push(d.error);
      return parts.join(" · ");
    }
    const parts = [d.files[0] + " landscape and " + d.files[1] + " portrait pictures on the device"];
    parts.push(d.lastRun ? "last download " + new Date(d.lastRun * 1000).toLocaleString() : "not downloaded yet");
    if (d.error) parts.push(d.error);
    return parts.join(" - ");
  }
  async function dailyStatus() {
    if (dailyPolling) return;
    dailyPolling = true;
    try {
      const d = await wallApi("daily");
      const snapshot = JSON.stringify([d.source, d.files, d.lastRun, d.syncCurrent, d.removed]);
      const refresh = dailyActive !== d.active || (dailyRunning && !d.running) || snapshot !== dailySnapshot;
      dailySnapshot = snapshot;
      wallpaperSdMounted = !!d.sdMounted;
      updateDailyFields();
      dailyActive = d.active;
      setWallSource(d.source ?? (d.active ? 1 : 0));
      dailyRunning = d.running;
      $("dailyState").textContent = dailyText(d);
      $("dailyFetch").disabled = d.running;
      if (refresh) {
        wallCache = Math.max(Date.now(), wallCache + 1);
        await wallStatus();
      }
      wallButtons();
    } catch (e) {} finally { dailyPolling = false; }
  }
  $("dailyFetch").onclick = async () => {
    try {
      showToast((await wallApi("daily/run", "POST")).message, false);
      await dailyStatus();
    } catch (e) {
      showToast(e.message, true);
    }
  };
  setInterval(() => {
    if (portalReady && !pageLoading && !requestBusy() && !statusBusy && !document.hidden && !wallBusy && activePage() === "wallpapers") wallStatus();
  }, 5000);
  setInterval(() => {
    if (!portalReady || pageLoading || requestBusy() || statusBusy || wallRefreshing || document.hidden || activePage() !== "wallpapers") return;
    if (wallSource === 3 || dailyRunning || ++dailyTick % 5 === 0) dailyStatus();
  }, 2000);

  /* Bambu-capable firmware only: printer is a normal portal page, not /printer.
     The backend still owns credentials and endpoints; no access code comes back
     from its status API. Never update form fields during polling after initial load. */
  // Printer data is untrusted, even when it comes from the device itself.
  // Build the AMS view with text nodes, not HTML interpolation: corrupted or
  // exceptionally long filament names must never flood/reshape the portal.
  let printerPolling = false;
  // Temperatures are numeric fields; keep this formatter separate from
  // the text-only, bounded AMS filament-name renderer.
  const printerTemp = (value, target) => {
    const n = Number(value);
    const t = Number(target);
    return value != null && Number.isFinite(n)
      ? n.toFixed(1) + "°C" +
        (target != null && Number.isFinite(t) ? " / " + t.toFixed(0) + "°C" : "")
      : "—";
  };
  const printerText = (value, max = 40) => {
    if (typeof value !== "string" && typeof value !== "number") return "";
    const text = String(value).trim();
    if (!text || text.length > max ||
        /[{}[\]\\\\]/.test(text)) return "";
    return text;
  };
  function renderPrinterAms(units) {
    const target = $("prAms");
    target.replaceChildren();
    if (!Array.isArray(units) || !units.length) {
      target.textContent = "No AMS data yet";
      return;
    }
    for (const unit of units.slice(0, 6)) {
      if (!unit || typeof unit !== "object") continue;
      const card = document.createElement("div");
      card.className = "pr-ams-unit";
      const title = document.createElement("strong");
      const humidity = Number(unit.humidity);
      title.textContent = "AMS " + (printerText(unit.unit, 3) || "—") +
        " · humidity " + (Number.isFinite(humidity) && humidity >= 0 && humidity <= 100
            ? humidity + "%" : "—");
      card.appendChild(title);
      for (const tray of (Array.isArray(unit.slots) ? unit.slots.slice(0, 4) : [])) {
        if (!tray || typeof tray !== "object") continue;
        const line = document.createElement("div");
        line.className = "pr-ams-slot";
        const dot = document.createElement("span");
        dot.className = "pr-ams-dot";
        dot.style.background = /^#[0-9a-fA-F]{6}$/.test(tray.colour || "")
          ? tray.colour : "#444963";
        const label = document.createElement("span");
        const material = tray.present ? printerText(tray.type, 32) || "Loaded" : "Empty";
        label.textContent = "Slot " + (printerText(tray.slot, 2) || "?") + ": " + material;
        line.append(dot, label);
        card.appendChild(line);
      }
      target.appendChild(card);
    }
  }

  async function refreshPrinter() {
    if (!printerAvailable || printerPolling) return;
    printerPolling = true;
    try {
      const data = await getJson("/api/office/bambu");
      $("prState").textContent = data.status || "unknown";
      $("prFault").textContent = data.error || "";
      $("prJob").textContent = data.job || data.state || "No job";
      $("prProgress").value = Math.min(100, Math.max(0, Number(data.progress) || 0));
      $("prPct").textContent = (data.progress ?? 0) + "%";
      $("prTime").textContent = data.remaining_minutes != null
        ? Math.floor(data.remaining_minutes / 60) + "h " + (data.remaining_minutes % 60) + "m" : "—";
      $("prLayer").textContent = (data.layer ?? "—") + " / " + (data.total_layers ?? "—");
      $("prNozzle").textContent = printerTemp(data.nozzle, data.nozzle_target);
      $("prBed").textContent = printerTemp(data.bed, data.bed_target);
      $("prChamber").textContent = printerTemp(data.chamber);
      $("prLightOn").disabled = $("prLightOff").disabled = data.status !== "online";
      renderPrinterAms(data.ams);
      if (!printerConfigLoaded) {
        printerConfigLoaded = true;
        $("prEnabled").checked = Boolean(data.enabled);
        $("prSource").value = data.source || "lan";
        $("prAddress").value = data.address || "";
        $("prDisplayName").value = data.display_name || "";
        $("prCamera").value = data.camera || "";
        $("prCameraRefresh").value = data.camera_refresh || 60;
        $("prHasCode").textContent = data.access_code_set ? "(saved)" : "(not set)";
        // Serial number is write-only in the backend; never invent its contents.
        $("prSerial").placeholder = data.serial_set
          ? "Saved — re-enter to change" : "Printer serial number";
      }
    } catch (e) {
      $("prState").textContent = "Unavailable";
      $("prFault").textContent = e.message;
    } finally {
      printerPolling = false;
    }
  }
  $("prConfig").addEventListener("submit", async (event) => {
    event.preventDefault();
    const button = $("prSave");
    const body = new URLSearchParams();
    body.set("enabled", $("prEnabled").checked ? "1" : "0");
    for (const [key, id] of [["source", "prSource"], ["address", "prAddress"],
                            ["display_name", "prDisplayName"], ["camera", "prCamera"], ["camera_refresh", "prCameraRefresh"],
                            ["serial", "prSerial"], ["code", "prCode"]]) {
      body.set(key, $(id).value);
    }
    button.disabled = true;
    try {
      await getJson("/api/office/bambu", {method:"POST", body});
      $("prCode").value = "";
      $("prMessage").textContent = "Printer settings saved";
      await refreshPrinter();
      refreshOverviewBambuConnection();
    } catch (e) {
      $("prMessage").textContent = "Not saved: " + e.message;
    } finally {
      button.disabled = false;
    }
  });
  $("prDiscover").addEventListener("click", async () => {
    try {
      const data = await getJson("/api/office/bambu/discover");
      const found = data.printers || [];
      $("prMessage").textContent = found.map(p => p.name + ": " + p.serial)
        .join(" · ") || "No Bambu printers found in Home Assistant. Switch on your printer, wait for it to become available in Home Assistant, then try again.";
      if (found.length === 1) {
        $("prSerial").value = found[0].serial;
        $("prSource").value = "ha";
        if (!$("prDisplayName").value.trim() && found[0].name)
          $("prDisplayName").value = found[0].name;
      }
    } catch (e) {
      $("prMessage").textContent = e.message;
    }
  });
  for (const [id, on] of [["prLightOn","1"], ["prLightOff","0"]]) {
    $(id).addEventListener("click", async () => {
      try {
        await getJson("/api/office/bambu/light", {
          method: "POST", body: new URLSearchParams({on}),
        });
        await refreshPrinter();
      } catch (e) {
        $("prMessage").textContent = e.message;
      }
    });
  }
  setInterval(() => {
    if (printerAvailable && !pageLoading && !requestBusy() && !document.hidden &&
        document.querySelector(".page.active")?.dataset.page === "printer")
      refreshPrinter();
  }, 4000);

  // name -> codepoint from the font's own glyph names (post v2 + cmap format 12).
  function parseMdi(buf) {
    const d = new DataView(buf),
      u = new Uint8Array(buf),
      T = {};
    const n = d.getUint16(4);
    for (let i = 0; i < n; i++) {
      const r = 12 + 16 * i;
      T[String.fromCharCode(u[r], u[r + 1], u[r + 2], u[r + 3])] = [d.getUint32(r + 8), d.getUint32(r + 12)];
    }
    const [po, pl] = T.post,
      co = T.cmap[0],
      g = d.getUint16(po + 32),
      cu = [];
    for (let p = po + 34 + 2 * g; p < po + pl; p += 1 + u[p])
      cu.push(String.fromCharCode.apply(null, u.subarray(p + 1, p + 1 + u[p])));
    const nm = (gi) => {
      if (gi >= g) return "";
      const k = d.getUint16(po + 34 + 2 * gi);
      return k >= 258 ? cu[k - 258] || "" : "";
    };
    const m = new Map();
    for (let i = 0, ns = d.getUint16(co + 2); i < ns; i++) {
      const so = co + d.getUint32(co + 8 + 8 * i);
      if (d.getUint16(so) !== 12) continue;
      for (let k = 0, ng = d.getUint32(so + 12); k < ng; k++) {
        const b = so + 16 + 12 * k,
          s0 = d.getUint32(b),
          e0 = d.getUint32(b + 4),
          g0 = d.getUint32(b + 8);
        for (let c = s0; c <= e0; c++) {
          const x = nm(g0 + c - s0);
          if (x && !m.has(x)) m.set(x, c);
        }
      }
      break;
    }
    return m;
  }
  // One shared MDI font and glyph map for the editor and module navigation.
  let mdiFontPromise=null,mdiFontFace=null,mdiGeneration=0,mdiRetryTimer=null,mdiAutoRetries=0;
  function mdiCrc32(bytes){
    const table=new Uint32Array(256);
    for(let i=0;i<256;i++){
      let x=i;for(let bit=0;bit<8;bit++)x=(x>>>1)^((x&1)?0xedb88320:0);
      table[i]=x;
    }
    let crc=0xffffffff;
    for(const byte of bytes)crc=(crc>>>8)^table[(crc^byte)&255];
    return ((crc^0xffffffff)>>>0).toString(16).padStart(8,"0");
  }
  // Persist only the complete, validated font. One record per origin keeps
  // storage bounded; cache failures (private mode, quota, etc.) are harmless.
  function mdiCache(record){
    return new Promise(resolve=>{
      if(!window.indexedDB){resolve(null);return;}
      let db=null,tx=null,finished=false;
      const finish=value=>{
        if(finished)return;
        finished=true;clearTimeout(timer);
        if(db)db.close();
        resolve(value);
      };
      const timer=setTimeout(()=>{
        if(tx)try{tx.abort();}catch(_){}
        finish(null);
      },1500);
      try{
        const req=indexedDB.open("tactula-mdi",1);
        req.onupgradeneeded=()=>req.result.createObjectStore("fonts");
        req.onerror=req.onblocked=()=>finish(null);
        req.onsuccess=()=>{
          if(finished){req.result.close();return;}
          db=req.result;
          try{
            tx=db.transaction("fonts",record?"readwrite":"readonly");
            const store=tx.objectStore("fonts");
            const op=record?store.put(record,"verified"):store.get("verified");
            tx.oncomplete=()=>finish(record?null:op.result);
            tx.onabort=tx.onerror=()=>finish(null);
          }catch(_){finish(null);}
        };
      }catch(_){finish(null);}
    });
  }
  function loadPortalMdi(size){
    if(mdiFontPromise)return mdiFontPromise;
    const generation=mdiGeneration;
    const promise=(async()=>{
      const state=await getJson("/api/deck/icons",{cache:"no-store"});
      if(!state.loaded)throw new Error("MDI font not installed");
      size=state.size;
      const crc=/^[0-9a-f]{8}$/.test(state.crc32||"")?state.crc32:"";
      const cacheKey=crc?"&crc="+crc:"";
      size=Number(size);
      if(!Number.isSafeInteger(size)||size<=0||size>16*1024*1024)throw new Error("Invalid MDI font size");
      // Older firmware returns no chunk size and expects its original 8 KiB.
      const chunkSize=state.chunk_size===4096?4096:8192;
      const lengthArg=chunkSize===4096?"&length=4096":"";
      let font=null,fromCache=false;
      if(crc){
        const cached=await mdiCache();
        if(cached&&cached.crc===crc&&cached.size===size&&
           cached.buffer instanceof ArrayBuffer&&cached.buffer.byteLength===size){
          const bytes=new Uint8Array(cached.buffer);
          if(mdiCrc32(bytes)===crc){font=bytes;fromCache=true;}
        }
      }
      if(generation!==mdiGeneration)throw new Error("MDI font changed");
      if(!font){
        font=new Uint8Array(size);
        // Bounded requests let the firmware process touch, LVGL and HA between
        // chunks. Fetch sequentially, not in parallel, and retry short writes.
        for(let offset=0;offset<size;){
          if(generation!==mdiGeneration)throw new Error("MDI font changed");
          let chunk=null,lastError;
          for(let attempt=0;attempt<5;attempt++){
            if(generation!==mdiGeneration)throw new Error("MDI font changed");
            try{
              // Never use the HTTP cache for individual chunks; only the
              // complete checksum-verified font is persisted in IndexedDB.
              const response=await fetch("/mdi.ttf?v="+encodeURIComponent(size)+cacheKey+"&chunk="+offset+lengthArg,
                {cache:"no-store"});
              if(!response.ok)throw new Error("HTTP "+response.status);
              const bytes=new Uint8Array(await response.arrayBuffer());
              const start=response.headers.get("X-Tactula-Font-Offset");
              const total=response.headers.get("X-Tactula-Font-Size");
              if(response.status===200&&start===null&&offset===0&&bytes.length===size){chunk=bytes;break;} // older firmware
              const expected=Math.min(chunkSize,size-offset);
              if(response.status!==200||start!==String(offset)||total!==String(size)||bytes.length!==expected)
                throw new Error("Incomplete MDI font chunk at "+offset+" ("+bytes.length+"/"+expected+" bytes)");
              chunk=bytes;break;
            }catch(e){lastError=e;if(attempt<4)await new Promise(resolve=>setTimeout(resolve,150*(attempt+1)));}
          }
          if(!chunk)throw lastError||new Error("MDI font download failed");
          font.set(chunk,offset);offset+=chunk.length;
          if(offset<size)await new Promise(resolve=>setTimeout(resolve,0));
        }
      }
      const actualCrc=mdiCrc32(font);
      if(crc&&actualCrc!==crc)throw new Error("MDI checksum mismatch: device="+crc+", downloaded="+actualCrc);
      const buf=font.buffer,map=parseMdi(buf);
      let face;
      try{face=await new FontFace("dkmdi",buf).load();}
      catch(error){
        throw new Error("MDI font rejected by browser; "+(crc?"device/download checksums match "+crc:"download CRC32 "+actualCrc)+"; "+size+" bytes. Reinstall the icon font if it is invalid. "+error.message);
      }
      if(generation!==mdiGeneration)throw new Error("MDI font changed");
      document.fonts.add(face);mdiFontFace=face;mdiAutoRetries=0;
      if(crc&&!fromCache)void mdiCache({crc,size,buffer:buf});
      return map;
    })();
    mdiFontPromise=promise;
    // A rejected shared promise must not permanently disable every module
    // icon or the editor's icon picker until the browser is reloaded.
    promise.catch(error=>{
      if(generation!==mdiGeneration||mdiFontPromise!==promise)return;
      mdiFontPromise=null;
      console.warn("Tactula MDI font download failed:",error);
      if(mdiAutoRetries>=1||mdiRetryTimer!==null)return;
      ++mdiAutoRetries;
      mdiRetryTimer=setTimeout(()=>{
        mdiRetryTimer=null;
        if(generation!==mdiGeneration)return;
        for(const node of document.querySelectorAll("[data-extension-mdi]"))paintExtensionGlyph(node);
      },1500);
    });
    return promise;
  }
  window.tactulaMdi={
    load:loadPortalMdi,
    reset(){
      ++mdiGeneration;mdiFontPromise=null;mdiAutoRetries=0;
      if(mdiRetryTimer!==null){clearTimeout(mdiRetryTimer);mdiRetryTimer=null;}
      if(mdiFontFace)document.fonts.delete(mdiFontFace);
      mdiFontFace=null;
      for(const node of document.querySelectorAll("[data-extension-mdi]"))paintExtensionGlyph(node);
    }
  };
  // Native module management is exposed only by experimental firmware.
  let nativeAvailable=false, nativeBusy=false, nativeMenuRevision=-1;
  const nativePrefix="/api/modules/native";
  const nativeIdValid=id=>/^[a-z0-9_-]{1,31}$/.test(id);
  function nativeUrl(action,id,prefix) {
    const params=new URLSearchParams({id});
    if(prefix) params.set("prefix",prefix);
    return nativePrefix+"/"+action+"?"+params;
  }
  // Volatile browser cache only. The device remains authoritative for
  // lifecycle operations, signed catalogue verification and live status.
  const NATIVE_CACHE_MS=30000, OPTION_CACHE_MS=60000;
  let nativeSnapshot=null,nativeSnapshotAt=0,nativeSnapshotRequest=null,nativeCacheEpoch=0;
  let extensionViewAt=0,extensionViewRevision=-1,widgetSnapshot=null,widgetSnapshotAt=0,widgetRequest=null;
  const nativeOptionCache=new Map(),nativeOptionRequests=new Map(),nativeStaticAssets=new Map();
  function invalidateNativeCache(){
    nativeCacheEpoch++;
    nativeSnapshot=null;nativeSnapshotAt=0;nativeSnapshotRequest=null;
    extensionViewAt=0;widgetSnapshot=null;widgetSnapshotAt=0;widgetRequest=null;
    nativeOptionCache.clear();nativeOptionRequests.clear();nativeStaticAssets.clear();
  }
  async function fetchNativeInventory(force=false){
    if(!force&&nativeSnapshot&&Date.now()-nativeSnapshotAt<NATIVE_CACHE_MS)return nativeSnapshot;
    if(nativeSnapshotRequest)return nativeSnapshotRequest;
    const epoch=nativeCacheEpoch;
    const pending=(async()=>{
      const data=await getJson(nativePrefix,{cache:"no-store"});
      if(data.abi!==1||!Array.isArray(data.modules))throw new Error("Native module inventory unavailable");
      if(epoch===nativeCacheEpoch){
        if(Number.isInteger(data.menu_revision)&&data.menu_revision!==nativeMenuRevision){
          nativeCacheEpoch++;
          nativeOptionCache.clear();nativeOptionRequests.clear();nativeStaticAssets.clear();extensionViewAt=0;widgetSnapshot=null;widgetSnapshotAt=0;widgetRequest=null;
          nativeMenuRevision=data.menu_revision;
        }
        nativeSnapshot=data;nativeSnapshotAt=Date.now();
      }
      return data;
    })();
    nativeSnapshotRequest=pending;
    try{return await pending;}finally{if(nativeSnapshotRequest===pending)nativeSnapshotRequest=null;}
  }
  async function getNativeOptions(id,force=false){
    const cached=nativeOptionCache.get(id);
    if(!force&&cached&&Date.now()-cached.at<(cached.data.options.length?OPTION_CACHE_MS:5000))return cached.data;
    if(nativeOptionRequests.has(id))return nativeOptionRequests.get(id);
    const epoch=nativeCacheEpoch;
    const pending=(async()=>{
      const data=await getJson(nativeUrl("options",id),{cache:"no-store"});
      if(!Array.isArray(data.options))throw new Error(data.message||"Module options unavailable");
      if(epoch===nativeCacheEpoch)nativeOptionCache.set(id,{data,at:Date.now()});
      return data;
    })();
    nativeOptionRequests.set(id,pending);
    try{return await pending;}finally{if(nativeOptionRequests.get(id)===pending)nativeOptionRequests.delete(id);}
  }
  // Assist-specific choices: transcript options are device-associated by HA.
  // Never carry a prior satellite's sensor into a new pairing.
  function fillAssistPairSelect(input,options,role,satellite,saved,autoSelect){
    const matches=options.filter(o=>o.role===role&&(role==="satellite"||o.satellite===satellite));
    input.replaceChildren(new Option("Not configured",""));
    for(const o of matches)input.add(new Option(o.label,o.value));
    const satelliteKnown=options.some(o=>o.role==="satellite"&&o.value===satellite);
    if(saved&&!matches.some(o=>o.value===saved)&&(role==="satellite"||(satellite&&!satelliteKnown)))
      input.add(new Option(saved+" (saved, not discovered)",saved));
    if(saved&&[...input.options].some(o=>o.value===saved))input.value=saved;
    else if(autoSelect&&role!=="satellite"&&satellite&&matches.length===1)input.value=matches[0].value;
    else input.value="";
    if(role!=="satellite")input.disabled=!satellite;
  }
  window.tactulaModuleOptions=getNativeOptions;
  window.tactulaModuleWidgets=async(force=false)=>{
    if(!force&&widgetSnapshot&&Date.now()-widgetSnapshotAt<NATIVE_CACHE_MS)return widgetSnapshot;
    if(widgetRequest)return widgetRequest;
    const epoch=nativeCacheEpoch;
    const pending=(async()=>{
      const data=await getJson("/api/modules/widgets",{cache:"no-store"});
      if(!Array.isArray(data.widgets))throw new Error("Module widget registry unavailable");
      if(epoch===nativeCacheEpoch){widgetSnapshot=data;widgetSnapshotAt=Date.now();}
      return data;
    })();
    widgetRequest=pending;
    try{return await pending;}finally{if(widgetRequest===pending)widgetRequest=null;}
  };
  // HTML/CSS are immutable during a module revision. Keep JS mount/cleanup
  // semantics unchanged, including the fresh import used by custom pages.
  async function nativeStaticAsset(id,name,url){
    const key=id+":"+name;
    if(nativeStaticAssets.has(key))return nativeStaticAssets.get(key);
    const pending=(async()=>{const res=await fetch(url,{cache:"no-store"});if(!res.ok)throw new Error("Module asset unavailable: "+name);return res.text();})();
    nativeStaticAssets.set(key,pending);
    try{return await pending;}catch(e){if(nativeStaticAssets.get(key)===pending)nativeStaticAssets.delete(key);throw e;}
  }
  let lastNativeConnections=0;
  async function refreshNativeConnections(){
    if(!nativeAvailable||activePage()!=="overview"||document.hidden)return;
    lastNativeConnections=Date.now();
    const list=document.querySelector(".connections-list");if(!list)return;
    try{
      const data=await fetchNativeInventory(true);
      syncNativeMenus(data);
      if(activePage()!=="overview")return;
      updateOverviewNativeWarnings(data);
      const fragment=document.createDocumentFragment();
      for(const m of data.modules||[])if(m.running)for(const c of m.connections||[]){
        const row=document.createElement("div");row.className="connection-item";row.dataset.nativeConnection=m.installed_id;
        const label=document.createElement("span");label.className="connection-label";label.textContent=c.title;
        const value=document.createElement("span");value.className="connection-value";value.dataset.state=c.state;value.textContent=c.value;
        const detail=document.createElement("span");detail.className="connection-detail";detail.textContent=c.detail||"";
        row.append(label,value,detail);fragment.append(row);
      }
      list.querySelectorAll("[data-native-connection]").forEach(e=>e.remove());list.append(fragment);
    }catch(e){for(const row of list.querySelectorAll("[data-native-connection]")){const v=row.querySelector(".connection-value");v.textContent="Status unavailable";v.dataset.state="neutral";}}
  }
  async function detectNativeModules() {
    try {
      const data=await fetchNativeInventory(true);
      syncNativeMenus(data);nativeAvailable=true;
      updateOverviewNativeWarnings(data);
      if(Number.isInteger(data.menu_revision))nativeMenuRevision=data.menu_revision;
    } catch(e) { console.warn("Native module inventory:",e.message); }
    $("navModules").classList.toggle("hidden",!nativeAvailable);
    document.querySelector('[data-quick-nav="modules"]')?.classList.toggle("hidden",!nativeAvailable);
  }
  function nativeButton(label,action) {
    const button=document.createElement("button");
    button.type="button";button.className="btn";button.textContent=label;
    button.addEventListener("click",action);return button;
  }
  const nativeMenuPages=new Map();
  function syncNativeMenus(data){
    const wanted=new Set();
    for(const m of data.modules||[]){
      if(!m.running||!m.menu?.title||!nativeIdValid(m.installed_id))continue;
      const id=m.installed_id,key="module-"+id;
      const group=qa("[data-module-section]").find(e=>e.dataset.moduleSection===m.menu.section);
      if(!group)continue;
      wanted.add(key);
      let entry=nativeMenuPages.get(key);
      if(!entry){
        const button=document.createElement("button");button.type="button";button.className="nav-item";button.dataset.nav=key;
        button.addEventListener("click",()=>showPage(key));group.append(button);
        const page=document.createElement("section");page.className="page";page.dataset.page=key;
        document.querySelector(".content-inner").append(page);entry={button,page,module:m};nativeMenuPages.set(key,entry);
      }
      const symbol=extensionSymbol(extensionReleases.get(id),m);
      if(entry.title!==m.menu.title||entry.symbol!==symbol){
        const label=document.createElement("span");label.textContent=m.menu.title;
        const glyph=extensionGraphic(symbol);glyph.classList.add("nav-icon");entry.button.replaceChildren(glyph,label);
        entry.title=m.menu.title;entry.symbol=symbol;
      }
      entry.module=m;
      if(entry.button.parentElement!==group)group.append(entry.button);
    }
    for(const [key,e] of nativeMenuPages)if(!wanted.has(key)){
      if(e.page.classList.contains("active"))showPage("overview");
      if(e.cleanup)e.cleanup();e.button.remove();e.page.remove();nativeMenuPages.delete(key);
    }
    const mediaGroup=$("navMediaGroup");
    if(mediaGroup)mediaGroup.classList.toggle("hidden",!mediaGroup.querySelector("[data-nav]"));
  }
  async function renderNativeMenu(key){
    const data=await fetchNativeInventory();
    syncNativeMenus(data);
    const entry=nativeMenuPages.get(key);if(!entry)return;
    const m=entry.module,menu=m.menu,id=m.installed_id,page=entry.page;
    if(entry.cleanup){entry.cleanup();entry.cleanup=null;}
    page.replaceChildren();
    if(menu.custom_page){
      const asset=name=>nativeUrl("asset",id)+"&"+new URLSearchParams({name});
      const getAsset=name=>nativeStaticAsset(id,name,asset(name));
      try{
        const [html,css]=await Promise.all([getAsset("page.html"),getAsset("page.css")]);
        const style=document.createElement("style");style.textContent=css;
        const root=document.createElement("div");root.innerHTML=html;page.append(style,root);
        if(id==="voice-assist"){
          const header=root.querySelector(".page-header"), saveRow=root.querySelector(".voice-save-row");
          if(header&&saveRow){
            saveRow.classList.add("page-actions");
            saveRow.style.marginTop="0";
            const status=saveRow.querySelector("#voiceMessage");
            if(status)saveRow.prepend(status);
            header.append(saveRow);
          }
        }
        // Installed native modules are already trusted firmware-privileged code.
        // The browser page has equivalent portal permissions, not a sandbox.
        const script=await import(asset("page.js")+"&reload="+Date.now());
        const scoped=(action,scope)=>nativeUrl(action,id)+"&"+new URLSearchParams({scope});
        entry.cleanup=await script.mount({root,menu,isActive:()=>root.isConnected&&activePage()===key,api:{
          options:()=>getNativeOptions(id,true),
          entities:()=>getJson("/api/ha/entities",{cache:"no-store"}),
          status:scope=>getJson(scoped("page",scope),{cache:"no-store"}),
          save:(scope,values)=>nativePost("fields",id,"",new URLSearchParams({scope,values:JSON.stringify(values)})),
          action:(scope,action)=>nativePost("action",id,"",new URLSearchParams({scope,action}))
        }});return;
      }catch(e){page.replaceChildren();showToast(e.message,true);}
    }
    const header=document.createElement("div");header.className="page-header";
    const heading=document.createElement("h1");heading.className="page-h1";heading.textContent=menu.title;header.append(heading);
    const descriptions={
      "climate":"Choose climate controls and their default behaviour.",
      "news":"Configure the news feeds used by your dashboard widgets.",
      "weather-plus":"Configure weather entities and forecast display options.",
      "media-player":"Choose the default Home Assistant media player.",
      "music-assistant":"Configure the Music Assistant connection and player defaults.",
      "calendar":"Choose calendars and configure agenda widgets."
    };
    const description=menu.description||descriptions[id];
    if(description){const lede=document.createElement("p");lede.className="page-lede";lede.textContent=description;header.append(lede);}
    const pageActions=document.createElement("div");pageActions.className="page-actions";header.append(pageActions);page.append(header);
    const card=document.createElement("div");card.className="native-settings";page.append(card);
    const controls=document.createElement("div");controls.className="settings-grid";card.append(controls);
    if(id==="media-player"){
      const defaultCard=document.createElement("div");defaultCard.className="card";card.insertBefore(defaultCard,controls);
      const title=document.createElement("h2");title.className="card-title";title.textContent="Default player";defaultCard.append(title);
      const hint=document.createElement("p");hint.className="field-hint";hint.textContent="Used whenever a Media Player widget is set to Use default. Explicit widget selections are unchanged.";defaultCard.append(hint);
      const player=document.createElement("select");player.setAttribute("aria-label","Default media player");
      const add=(v,t)=>{const o=document.createElement("option");o.value=v;o.textContent=t;player.append(o);};
      add("","Use default from Audio");
      try{const result=await getNativeOptions(id);for(const o of result.options||[])add(o.value,o.label);}
      catch(e){showToast(e.message,true);}
      const saved=m.saved_config??m.config??"";
      if(saved&&![...player.options].some(o=>o.value===saved))add(saved,saved+" (saved)");
      player.value=saved;defaultCard.append(player);
      const effective=document.createElement("p");effective.className="field-hint";defaultCard.append(effective);
      const updateEffective=(entity)=>{effective.textContent=entity?"Current default: "+([...player.options].find(o=>o.value===entity)?.textContent||entity):"No default player configured.";};
      updateEffective(m.effective_default??saved);
      const save=nativeButton("Save default player",async()=>{
        try{
          const status=await getJson(nativePrefix,{cache:"no-store"});
          const latest=status.modules?.find(item=>item.installed_id===id);
          if(!latest)throw new Error("Media Player module unavailable");
          const result=await nativePost("config",id,"",new URLSearchParams({autostart:latest.autostart?"1":"0",config:player.value}));
          const fresh=await getJson(nativePrefix,{cache:"no-store"});
          const actual=fresh.modules?.find(item=>item.installed_id===id);
          if(!actual||actual.saved_config!==player.value)throw new Error("Default player did not persist");
          updateEffective(actual.effective_default??actual.saved_config);showToast(result.message);
        }
        catch(e){showToast(e.message,true);}
      });save.classList.add("btn-accent");const row=document.createElement("div");row.className="settings-actions";row.append(save);defaultCard.append(row);
      if(!(menu.fields||[]).length)return;
    }
    let scope="";
    let entityChoices=[];
    const directAssistPairing=id==="assist-display"&&(menu.fields||[]).some(f=>f.key==="orb_satellite");
    async function loadAssistChoices(){
      const d=await getNativeOptions(id,true);
      entityChoices=d.options;
    }
    if(directAssistPairing){
      try{await loadAssistChoices();}catch(e){showToast(e.message,true);}
    }else if((menu.fields||[]).some(f=>f.kind==="weather_entity"||f.kind==="ha_entity")){
      try{entityChoices=(await getNativeOptions(id)).options||[];}catch(e){showToast(e.message,true);}
    }
    let playerChoices=[];
    if((menu.fields||[]).some(f=>f.kind==="media_player")){
      try{const d=await getJson("/api/ha/entities");playerChoices=(d.entities||[]).filter(e=>typeof e.id==="string"&&e.id.startsWith("media_player."));}catch(e){}
    }
    let soundChoices=[];
    if((menu.fields||[]).some(f=>f.kind==="sound")){
      try{
        const d=await getJson("/api/audio?t="+Date.now());
        soundChoices=[...(d.files||[]).filter(f=>!f.error).map(f=>({value:f.name,label:f.name})),
          ...(d.companion||[]).filter(f=>typeof f.url==="string").map(f=>({value:f.url,label:"Companion: "+f.name}))];
      }catch(e){/* Manual media URI entry remains available. */}
    }
    const scopeSelect=document.createElement("select");
    if(menu.device_selector&&((!menu.entity_policy&&!(menu.fields||[]).some(f=>f.kind==="weather_entity"))||(menu.fields||[]).some(f=>f.per_device))){
      const selectorCard=document.createElement("div");selectorCard.className="card";card.insertBefore(selectorCard,controls);
      const label=document.createElement("label");label.className="field-label";label.textContent=id==="news"?"News feed":"Device";scopeSelect.id="native-scope-"+id;label.htmlFor=scopeSelect.id;selectorCard.append(label,scopeSelect);
      const add=(v,t)=>{const o=document.createElement("option");o.value=v;o.textContent=t;scopeSelect.append(o);};
      add("",id==="news"?"Select news feed":"Select device");
      try{const options=await getNativeOptions(id);for(const o of options.options||[])add(o.value,o.label);}
      catch(e){showToast(e.message,true);}
      for(const v of Object.keys(menu.values||{}))if(v!=="_"&&![...scopeSelect.options].some(o=>o.value===v))add(v,v);
      if(scopeSelect.options.length>1)scopeSelect.selectedIndex=1;
      scope=scopeSelect.value;
    }
    let generation=0;
    async function fields(){
      const gen=++generation;controls.replaceChildren();pageActions.replaceChildren();const inputs=[],liveAreas=new Map();
      const groups=menu.cards?.length?menu.cards:[{key:"",title:"Settings"}];
      for(const group of groups){
        const section=document.createElement("div");section.className="card";controls.append(section);
        const title=document.createElement("h2");title.className="card-title";title.textContent=group.title;section.append(title);
        if(group.help){const hint=document.createElement("p");hint.className="field-hint";hint.textContent=group.help;section.append(hint);}
        const live=document.createElement("div");section.append(live);liveAreas.set(group.key,live);
        const grid=document.createElement("div");grid.style.cssText="display:grid;grid-template-columns:repeat(auto-fit,minmax(200px,1fr));gap:12px";section.append(grid);
        for(const f of menu.fields||[]){
          if((f.card||"")!==group.key||(f.per_device&&!scope))continue;
          if(f.kind==="action"){
            section.append(nativeButton(f.label,async()=>{try{const result=await nativePost("action",id,"",new URLSearchParams({scope,action:f.key}));showToast(result.message);await refreshLive();}catch(e){showToast(e.message,true);}}));continue;
          }
          const row=document.createElement("div");row.className="field";grid.append(row);
          const label=document.createElement("label");label.className="field-label";label.textContent=f.label;row.append(label);
          const value=menu.values?.[f.per_device?scope:"_"]?.[f.key]??f.default??"";
          const input=document.createElement(f.kind==="select"||f.kind==="weather_entity"||f.kind==="ha_entity"?"select":"input");input.id="module-field-"+f.key;label.htmlFor=input.id;
          if(f.kind==="weather_entity"||f.kind==="ha_entity"){
            const add=(v,t)=>{const o=document.createElement("option");o.value=v;o.textContent=t;input.append(o);};
            add("",f.kind==="weather_entity"?"Use widget weather entity":"Not configured");
            if(!directAssistPairing)for(const o of entityChoices)if(o.value.startsWith((f.kind==="weather_entity"?"weather":f.options)+"."))add(o.value,o.label);
            if(value&&![...input.options].some(o=>o.value===value))add(value,value+" (saved)");
          }else if(f.kind==="select"){for(const v of (f.options||"").split("|")){const o=document.createElement("option");o.value=v;o.textContent=v;input.append(o);}}
          else {input.type=f.kind==="number"?"number":f.kind==="checkbox"?"checkbox":f.kind==="password"?"password":"text";input.maxLength=128;if(f.kind==="number"){input.min=f.min;input.max=f.max;input.step=1;}if(f.kind==="camera")input.placeholder="camera.example";if(f.kind==="password"){input.placeholder="Leave blank to keep saved value";input.autocomplete="new-password";}}
          if(f.kind==="color"){
            input.type="hidden";input.value=/^#[0-9a-f]{6}$/i.test(value)?value:"auto";
            const picker=document.createElement("input");picker.type="color";picker.value=input.value==="auto"?"#ffffff":input.value;
            const auto=document.createElement("button"),white=document.createElement("button");
            auto.type=white.type="button";auto.textContent="Auto";white.textContent="White";
            const sync=()=>{auto.className="btn"+(input.value==="auto"?" btn-accent":"");white.className="btn"+(input.value.toLowerCase()==="#ffffff"?" btn-accent":"");};
            const choose=v=>{input.value=v;picker.value=v==="auto"?"#ffffff":v;sync();};
            picker.oninput=()=>{input.value=picker.value;sync();};picker.onchange=picker.oninput;
            auto.onclick=()=>choose("auto");white.onclick=()=>choose("#ffffff");
            const line=document.createElement("div");line.style.cssText="display:flex;gap:8px;align-items:center;flex-wrap:wrap";line.append(picker,auto,white);row.append(line);sync();
          }else if(f.kind==="checkbox")input.checked=value==="1";else input.value=f.kind==="password"?"":value;
          row.append(input);
          if(f.kind==="media_player"){
            input.placeholder="Use Audio default player";input.maxLength=63;
            const list=document.createElement("datalist");list.id=input.id+"-choices";
            for(const player of playerChoices)list.append(new Option(player.name||player.id,player.id));
            input.setAttribute("list",list.id);row.append(list);
            const help=document.createElement("p");help.className="field-hint";help.textContent="Choose a Home Assistant media player or enter its entity ID. Used only for Home Assistant or both outputs.";row.append(help);
          }
          if(f.kind==="sound"){
            input.placeholder="Use notification default, or enter a media URI";
            const picker=document.createElement("select");
            picker.add(new Option("Choose uploaded or Companion sound…",""));
            for(const sound of soundChoices)if(sound.value&&sound.value.length<=128)picker.add(new Option(sound.label,sound.value));
            if([...picker.options].some(o=>o.value===value))picker.value=value;
            picker.onchange=()=>{if(picker.value)input.value=picker.value;};
            const help=document.createElement("p");help.className="field-hint";help.textContent="Upload WAVs in Audio, select a Companion sound, or enter an HA media-source/HTTP(S) URI. Clear the field to inherit the notification sound.";
            row.append(picker,help);
          }
          inputs.push([f,input]);
        }
      }
      if(directAssistPairing){
        const satellite=inputs.find(([f])=>f.key==="orb_satellite")?.[1];
        const heard=inputs.find(([f])=>f.key==="orb_heard_entity")?.[1];
        const reply=inputs.find(([f])=>f.key==="orb_reply_entity")?.[1];
        if(satellite&&heard&&reply){
          const updateCaptions=(changed=false)=>{
            fillAssistPairSelect(heard,entityChoices,"heard",satellite.value,changed?"":heard.value,changed);
            fillAssistPairSelect(reply,entityChoices,"reply",satellite.value,changed?"":reply.value,changed);
          };
          const updateSatellite=()=>{
            fillAssistPairSelect(satellite,entityChoices,"satellite","",satellite.value,false);
            updateCaptions();
          };
          updateSatellite();
          satellite.addEventListener("change",()=>updateCaptions(true));
          const refresh=nativeButton("Refresh Home Assistant entities",async()=>{
            refresh.disabled=true;
            try{
              await loadAssistChoices();
              if(gen!==generation)return;
              updateSatellite();
              showToast("Assist satellites refreshed");
            }catch(e){showToast(e.message,true);}finally{refresh.disabled=false;}
          });
          pageActions.append(refresh);
        }
      }
      async function refreshLive(){
        if(gen!==generation||activePage()!==key||(!scope&&!directAssistPairing))return;
        try{
          const rows=await getJson(nativeUrl("page",id)+"&"+new URLSearchParams({scope}),{cache:"no-store"});
          if(gen!==generation||activePage()!==key)return;
          for(const area of liveAreas.values())area.replaceChildren();
          for(const r of rows||[]){
            const area=liveAreas.get(r.card);if(!area)continue;
            const row=document.createElement("div");row.className="field";
            const label=document.createElement("span");label.className="field-label";label.textContent=r.label;
            const value=document.createElement("strong");value.textContent=r.value;
            row.append(label,value);
            if(r.kind==="progress"&&r.progress>=0){const bar=document.createElement("progress");bar.max=100;bar.value=r.progress;bar.style.width="100%";row.append(bar);}
            if(r.detail){const detail=document.createElement("p");detail.className="field-hint";detail.textContent=r.detail;row.append(detail);}
            area.append(row);
          }
        }catch(e){/* status polling must not discard form edits */}
      }
      if(inputs.length){const save=nativeButton("Save settings",async()=>{
        if(inputs.some(([,input])=>!input.reportValidity()))return;
        const values={};for(const [f,input] of inputs)values[f.key]=f.kind==="checkbox"?(input.checked?"1":"0"):input.value.trim();
        save.disabled=true;save.textContent="Saving…";const done=beginRequest();
        try{const result=await nativePost("fields",id,"",new URLSearchParams({scope,values:JSON.stringify(values)}));showToast(result.message);for(const [f,input] of inputs){if(f.kind==="password")input.value="";else{const k=f.per_device?scope:"_";menu.values??={};menu.values[k]??={};menu.values[k][f.key]=values[f.key];}}await refreshLive();}
        catch(e){showToast(e.message,true);}finally{done();save.disabled=false;save.textContent="Save settings";}
      });save.classList.add("btn-accent");
        // A device-scoped menu has one aggregate save. Media default remains
        // independently saved within its own card.
        if(id==="media-player"){
          const row=document.createElement("div");row.className="settings-actions settings-wide";row.append(save);controls.append(row);
        }else pageActions.append(save);
      }
      await refreshLive();
      const poll=async()=>{if(gen!==generation||activePage()!==key||!controls.isConnected)return;if(!document.hidden&&!requestBusy())await refreshLive();setTimeout(poll,5000);};setTimeout(poll,5000);
    }
    scopeSelect.addEventListener("change",()=>{scope=scopeSelect.value;fields();});fields();
  }
  function renderNativeModules(data) {
    syncNativeMenus(data);
    nativeUploadLimit=Number(data.max_elf_bytes)||512*1024;
    $("nativeLimit").textContent="Maximum "+fmtBytes(nativeUploadLimit)+(data.installed_count>=data.capacity?" · Slots full; existing modules can still be replaced":"");
    $("nativeSummary").textContent=data.running_count+" running · "+data.installed_count+" of "+data.capacity+" slots used";
    $("extensionDiagnostics").textContent="ABI "+data.abi+" · "+fmtBytes(data.internal_free)+" internal RAM free · "+fmtBytes(data.psram_free)+" PSRAM free";
    updateOverviewNativeWarnings(data);
    if(data.autostart_pending) $("nativeSummary").textContent+=" · Automatic startup in progress";
    const list=$("nativeList"); list.replaceChildren();
    if(!data.modules.length) {const p=document.createElement("p");p.className="field-hint";p.textContent="No native modules installed.";list.append(p);return;}
    for(const m of data.modules) {
      const id=m.installed_id;
      const row=document.createElement("article");row.className="native-module-item";
      const head=document.createElement("div");head.className="native-module-head";
      const names=document.createElement("div");
      const heading=document.createElement("h3");heading.className="card-title";heading.textContent=extensionReleases.get(id)?.display?.name||m.menu?.title||extensionName(id);names.append(heading);
      if(m.menu?.title&&m.menu.title!==id){const ident=document.createElement("span");ident.className="field-hint";ident.textContent=id;names.append(ident);}
      const state=document.createElement("span");state.className="tag native-state";state.dataset.state=m.running?"connected":"neutral";state.textContent=m.running?"Running":"Stopped";
      head.append(extensionIcon(extensionReleases.get(id)||{id},m),names,state);row.append(head);
      const info=document.createElement("p");info.className="field-hint native-module-meta";
      info.textContent=fmtBytes(m.bytes)+(m.running?" · "+m.widget_count+" widget"+(m.widget_count===1?"":"s"):"");
      const managed=extensionInventory.get(id);
      if(managed?.managed)info.textContent+=" · "+(managed.version||"Unknown version")+" · Verified catalogue"+(managed.revoked?" · REVOKED":"")+(managed.recovery?" · Recovery required":"");else info.textContent+=" · Manual installation";
      const available=extensionReleases.get(id);if(managed?.managed&&available&&Number(available.sequence)>Number(managed.sequence))info.textContent+=" · Update available: "+available.version;
      row.append(info);
      if(m.last_error){const error=document.createElement("p");error.className="native-module-error";error.textContent=m.last_error;row.append(error);}
      const autoLabel=document.createElement("label"),auto=document.createElement("input");
      autoLabel.className="check-row standalone native-autostart";auto.type="checkbox";auto.checked=!!m.autostart;
      const check=document.createElement("span");check.className="check-box";check.setAttribute("aria-hidden","true");
      const checkText=document.createElement("span");checkText.className="check-text";checkText.textContent="Start automatically on boot";
      autoLabel.append(auto,check,checkText);row.append(autoLabel);
      auto.disabled=nativeBusy;
      auto.addEventListener("change",()=>{
        if(nativeBusy){auto.checked=!!m.autostart;return;}
        const requested=auto.checked;auto.disabled=true;
        nativeOperation(async()=>{
          const body=new URLSearchParams({autostart:requested?"1":"0",config:m.saved_config??m.config??""});
          const result=await nativePost("config",id,"",body);
          const status=await getJson(nativePrefix,{cache:"no-store"});
          if(status.modules?.find(item=>item.installed_id===id)?.autostart!==requested)throw new Error("Autostart setting did not persist");
          return result.message;
        });
      });
      const advanced=document.createElement("details");advanced.className="native-advanced";
      const summary=document.createElement("summary");summary.textContent="Advanced configuration";advanced.append(summary);
      const field=document.createElement("div");field.className="field";
      const label=document.createElement("label");label.className="field-label";label.htmlFor="native-config-"+id;label.textContent=m.widget_settings?"Legacy device fallback":"Module configuration";
      const config=document.createElement("input");config.type="text";config.id=label.htmlFor;config.maxLength=63;config.placeholder="Optional";config.value=m.saved_config??m.config??"";
      field.append(label,config);advanced.append(field);
      const diag=document.createElement("p");diag.className="field-hint";diag.textContent=m.running?m.calls+" runtime calls"+(m.value?" · "+m.value:""):"Module is stopped";advanced.append(diag);row.append(advanced);
      const controls=document.createElement("div");controls.className="native-actions";
      controls.append(nativeButton("Save settings",()=>nativeOperation(async()=>{
        if(config.value.trim()&&!(id==="media-player"?/^media_player\.[a-z0-9_]+$/:/^[A-Za-z0-9_-]{1,63}$/).test(config.value.trim())) throw new Error("Invalid module configuration");
        const body=new URLSearchParams({autostart:auto.checked?"1":"0",config:config.value.trim()});
        return (await nativePost("config",id,"",body)).message;
      })));
      if(m.running) {
        controls.append(nativeButton("Stop",()=>nativeAction("stop",id)),nativeButton("Restart",()=>nativeAction("restart",id,config.value.trim())));
      } else {
        controls.append(nativeButton("Start",()=>nativeAction("start",id,config.value.trim())),nativeButton("Uninstall",()=>{
          if(confirm("Uninstall "+id+"? Dashboard placements will remain but show as unavailable.")) {if(managed?.managed)extensionOperation("remove",id);else nativeAction("remove",id);}
        }));
      }
      if(managed?.managed){
        if(available&&available.compatible&&extensionData?.fresh&&Number(available.sequence)>Number(managed.sequence))controls.append(nativeButton("Update",()=>extensionOperation("install",id)));
        if(managed.rollback)controls.append(nativeButton("Rollback",()=>{if(confirm("Restore the previous verified version?"))extensionOperation("rollback",id);}));
      }
      if(m.running)controls.append(nativeButton("Uninstall",()=>{if(confirm("Uninstall "+id+"?")){if(managed?.managed)extensionOperation("remove",id);else nativeOperation(async()=>{await nativePost("stop",id);return (await nativePost("remove",id)).message;});}}));
      row.append(controls);list.append(row);
    }
  }
  let extensionTimer=null, extensionInventory=new Map(),extensionReleases=new Map(),extensionData=null;
  function extensionName(id){return ({"bambu":"Bambu Lab","clock-studio":"Clock Studio","cpp-runtime":"C++ Runtime","native-clock":"Native Clock"})[id]||String(id||"Extension").replace(/[-_]/g," ").replace(/\b[a-z]/g,c=>c.toUpperCase());}
  const mdiName=key=>typeof key==="string"&&/^mdi:[a-z0-9][a-z0-9-]{0,59}$/.test(key)?key.slice(4):"";
  function extensionSymbol(release,module){
    const declared=release?.display?.icon;
    if(mdiName(declared))return declared;
    if(mdiName(module?.icon))return module.icon;
    // Older signed catalogues used bare icon names. Resolve them against
    // the font where possible, without a firmware-maintained alias table.
    return typeof declared==="string"&&/^[a-z0-9][a-z0-9-]{0,59}$/.test(declared)?"mdi:"+declared:"";
  }
  function extensionFallback(){
    const svg=document.createElementNS("http://www.w3.org/2000/svg","svg");
    svg.setAttribute("viewBox","0 0 24 24");svg.setAttribute("fill","none");svg.setAttribute("stroke","currentColor");svg.setAttribute("stroke-width","1.6");svg.setAttribute("stroke-linecap","round");svg.setAttribute("stroke-linejoin","round");svg.setAttribute("aria-hidden","true");
    const path=document.createElementNS("http://www.w3.org/2000/svg","path");
    path.setAttribute("d","M3 4h6a3 3 0 1 1 6 0h6v6a3 3 0 1 0 0 6v5h-6a3 3 0 1 0-6 0H3v-5a3 3 0 1 0 0-6z");svg.append(path);return svg;
  }
  function paintExtensionGlyph(node){
    const key=node.dataset.extensionMdi,generation=mdiGeneration;
    node.replaceChildren(extensionFallback());
    const name=mdiName(key);if(!name)return;
    loadPortalMdi().then(map=>{
      if(generation!==mdiGeneration||node.dataset.extensionMdi!==key)return;
      const cp=map.get(name);if(cp){
        const glyph=document.createElement("span");glyph.className="extension-mdi-glyph";glyph.textContent=String.fromCodePoint(cp);node.replaceChildren(glyph);
      }
    }).catch(()=>{});
  }
  function extensionGraphic(key){
    const node=document.createElement("span");node.className="extension-glyph";node.dataset.extensionMdi=key||"";node.setAttribute("aria-hidden","true");
    paintExtensionGlyph(node);return node;
  }
  function extensionIcon(r,module){
    const box=document.createElement("div");box.className="extension-icon";
    const meta=r?.display||{},symbol=extensionSymbol(r,module);
    box.append(extensionGraphic(symbol));
    // Keep already-signed PNG catalogue artwork compatible; all new built-in
    // modules declare MDI names, and running modules can expose their own MDI.
    if(!mdiName(symbol)&&typeof meta.icon_png==="string"&&meta.icon_png.length<=5464&&/^iVBORw0KGgo[A-Za-z0-9+/=]+$/.test(meta.icon_png)){
      const img=document.createElement("img");img.alt="";img.src="data:image/png;base64,"+meta.icon_png;
      img.addEventListener("load",()=>{box.replaceChildren(img);},{once:true});
    }
    return box;
  }
  for(const tab of qa("[data-extension-tab]"))tab.addEventListener("click",()=>{
    for(const t of qa("[data-extension-tab]")){const active=t===tab;t.classList.toggle("btn-accent",active);t.setAttribute("aria-selected",String(active));}
    for(const panel of qa("[data-extension-panel]"))panel.classList.toggle("hidden",panel.dataset.extensionPanel!==tab.dataset.extensionTab);
  });
  function renderExtensionCatalogue(){
    const data=extensionData;if(!data)return;
    const list=$("extensionList");list.replaceChildren();
    const query=$("extensionSearch").value.trim().toLowerCase(),category=$("extensionCategory").value;
    for(const r of data.extensions||[]){
      const m=extensionInventory.get(r.id),meta=r.display||{};
      const name=meta.name||extensionName(r.id);
      if(category&&(meta.category||"Other")!==category)continue;
      if(query&&![name,r.id,meta.description,meta.author,meta.category].join(" ").toLowerCase().includes(query))continue;
      const row=document.createElement("article");row.className="native-module-item extension-card";
      const heading=document.createElement("h3");heading.className="card-title";heading.textContent=name;
      const description=document.createElement("p");description.className="extension-description";description.textContent=meta.description||"Extension for your Tactula dashboard.";
      const publisher=document.createElement("p");publisher.className="field-hint";publisher.textContent=[meta.author,meta.category].filter(Boolean).join(" · ")||"Signed extension";
      const info=document.createElement("p");info.className="field-hint";info.textContent="v"+r.version+" · "+fmtBytes(r.size)+" · "+(r.compatible?"Compatible":r.reason)+(m?.version?" · Installed v"+m.version:"");
      row.append(extensionIcon(r),heading,description,publisher,info);
      const controls=document.createElement("div");controls.className="native-actions";
      const update=m?.managed&&Number(r.sequence)>Number(m.sequence);
      const manual=!!m&&!m.managed;
      const button=nativeButton(m?(update?"Update":m.managed?"Installed":"Switch to repository version"):"Install",()=>{
        if(manual&&!confirm("Replace the manual "+name+" binary with the signed repository release? Existing settings and dashboard placements will be preserved."))return;
        extensionOperation(manual?"migrate":"install",r.id);
      });
      const slotsFull=Number.isFinite(data.capacity)&&Number.isFinite(data.installed_count)&&data.installed_count>=data.capacity;
      const needsSlot=!(Number(m?.bytes)>0);
      button.disabled=!!data.busy||!data.fresh||!r.compatible||!!(m?.managed&&!update)||(slotsFull&&needsSlot);
      if(slotsFull&&needsSlot)button.title="Installed module limit reached; uninstall a module to free a slot";
      controls.append(button);
      row.append(controls);list.append(row);
    }
    if(!list.children.length){const p=document.createElement("p");p.className="field-hint";p.textContent=query||category?"No matching extensions.":"Check the catalogue to discover available extensions.";list.append(p);}
  }
  $("extensionSearch").addEventListener("input",renderExtensionCatalogue);
  $("extensionCategory").addEventListener("change",renderExtensionCatalogue);
  async function refreshExtensions(){
    const data=await getJson("/api/extensions",{cache:"no-store"});extensionData=data;
    extensionInventory=new Map((data.installed||[]).map(m=>[m.id,m]));
    extensionReleases=new Map((data.extensions||[]).map(r=>[r.id,r]));
    const updates=(data.installed||[]).filter(m=>m.managed&&Number(extensionReleases.get(m.id)?.sequence)>Number(m.sequence)).length;
    const slotCount=Number.isFinite(data.installed_count)&&Number.isFinite(data.capacity)?data.installed_count+"/"+data.capacity:String(extensionInventory.size);
    $("extensionInstalledTab").textContent="Installed ("+slotCount+")"+(updates?" · "+updates+" update"+(updates===1?"":"s"):"");
    $("extensionStatus").textContent=data.inventory_ready===false&&data.busy?"Loading local inventory…":data.fresh?"Catalogue signature verified":data.verified?"Catalogue unavailable — check for updates":"No verified catalogue";
    $("extensionOperationStatus").textContent=[data.busy?"Working…":data.message,data.error].filter(Boolean).join(" · ");
    $("extensionRefresh").disabled=!!data.busy;
    const select=$("extensionCategory"),selected=select.value;
    select.replaceChildren(new Option("All categories",""));
    for(const category of [...new Set((data.extensions||[]).map(r=>r.display?.category||"Other"))].sort())select.add(new Option(category,category));
    if([...select.options].some(o=>o.value===selected))select.value=selected;
    renderExtensionCatalogue();
    if(extensionTimer)clearTimeout(extensionTimer);
    extensionTimer=null;
    if(data.busy&&activePage()==="modules")extensionTimer=setTimeout(pollExtensionProgress,1500);
    return data;
  }
  async function pollExtensionProgress(){
    extensionTimer=null;
    if(activePage()!=="modules")return;
    try{
      const data=await refreshExtensions();
      if(!data.busy&&activePage()==="modules")await refreshNativeModules(true);
    }catch(e){showToast(e.message,true);}
  }
  function renderExtensionRecovery(){
    const list=$("nativeList");
    for(const m of extensionInventory.values()){
      if(!m.recovery)continue;
      const row=document.createElement("article");row.className="native-module-item";
      const p=document.createElement("p");p.textContent=m.id+" — interrupted installation; recovery required";row.append(p);
      if(m.rollback)row.append(nativeButton("Recover previous version",()=>extensionOperation("rollback",m.id)));
      row.append(nativeButton("Remove incomplete installation",()=>{if(confirm("Remove incomplete installation?"))extensionOperation("remove",m.id);}));
      list.append(row);
    }
  }
  async function extensionOperation(action,id="") {
    if(nativeBusy||extensionData?.busy)return;
    invalidateNativeCache();
    try {
      const body=new URLSearchParams({action,id});
      const result=await getJson("/api/extensions/action",{method:"POST",body,cache:"no-store"});
      if(!result.success)throw new Error(result.message||"Extension operation failed");
      await refreshNativeModules();
    }catch(e){showToast(e.message,true);}
  }
  $("extensionRefresh").addEventListener("click",()=>extensionOperation("refresh"));
  async function openExtensionPage(){
    if(extensionData&&!extensionData.busy&&!nativeBusy&&extensionViewRevision===nativeMenuRevision&&
       Date.now()-extensionViewAt<NATIVE_CACHE_MS)return;
    await refreshNativeModules();
  }
  async function refreshNativeModules(skipExtensions=false) {
    const data=await fetchNativeInventory(true);
    syncNativeMenus(data); // Do not wait for catalogue/network requests to update navigation.
    if(!skipExtensions)await refreshExtensions();
    renderNativeModules(data);
    renderExtensionRecovery();
    extensionViewAt=Date.now();extensionViewRevision=nativeMenuRevision;
  }
  async function nativePost(action,id,prefix,body) {
    invalidateNativeCache();
    const data=await getJson(nativeUrl(action,id,prefix),{method:"POST",body,cache:"no-store"});
    if(!data.success) throw new Error(data.message||"Module operation failed");
    if(action==="stop"||action==="remove"){
      // Remove dynamic pages immediately, independently of catalogue fetches.
      const key="module-"+id,entry=nativeMenuPages.get(key);
      if(entry){const wasActive=entry.page.classList.contains("active");if(entry.cleanup)entry.cleanup();entry.button.remove();entry.page.remove();nativeMenuPages.delete(key);if(wasActive)showPage("overview");}
    }
    return data;
  }
  async function nativeOperation(task) {
    if(nativeBusy)return;
    nativeBusy=true;
    const controls=qa("button",document.querySelector('[data-page="modules"]'));
    controls.forEach(b=>b.disabled=true);
    try {
      const message=await task();
      $("nativeMessage").textContent=message;
      showToast(message);
    } catch(e) {
      $("nativeMessage").textContent=e.message;showToast(e.message,true);
    } finally {
      try {await refreshNativeModules();} catch(e) {showToast(e.message,true);}
      controls.forEach(b=>b.disabled=false);nativeBusy=false;qa(".native-autostart input").forEach(b=>b.disabled=false);updateNativeUpload();
    }
  }
  function nativeAction(action,id,prefix) {
    if(prefix && (prefix.length>63 || !(id==="media-player"?/^media_player\.[a-z0-9_]+$/:/^[A-Za-z0-9_-]{1,63}$/).test(prefix))) {showToast("Invalid module configuration",true);return;}
    return nativeOperation(async()=>{
      if(action==="restart") {await nativePost("stop",id);return (await nativePost("start",id,prefix)).message;}
      return (await nativePost(action,id,prefix)).message;
    });
  }
  $("nativeRecover").addEventListener("click",()=>{if(confirm("Clear recovery mode? Review automatic startup settings before rebooting.")) nativeOperation(async()=>(await nativePost("recover","")).message);});
  $("nativeRefresh").addEventListener("click",()=>{if(!nativeBusy)refreshNativeModules().catch(e=>showToast(e.message,true));});
  let nativeUploadLimit=512*1024,nativeSelectedFile=null,nativeSelectedId="",nativeUploadGeneration=0;
  function updateNativeUpload(){
    $("nativeInstall").disabled=nativeBusy||!nativeSelectedFile;
    $("nativeSelected").classList.toggle("hidden",!nativeSelectedFile);
    $("nativeBrowse").disabled=nativeBusy;$("nativeClear").disabled=nativeBusy;
    if(nativeSelectedFile){
      $("nativeFileName").textContent=nativeSelectedFile.name;
      $("nativeFileInfo").textContent=fmtBytes(nativeSelectedFile.size)+(nativeSelectedId?" · Module: "+nativeSelectedId:" · Legacy ID required");
      $("nativeInstall").textContent=nativeSelectedId?"Install or update "+nativeSelectedId:"Install module";
    }else $("nativeInstall").textContent="Install module";
  }
  function clearNativeUpload(){
    ++nativeUploadGeneration;nativeSelectedFile=null;nativeSelectedId="";$("nativeFile").value="";$("nativeId").value="";updateNativeUpload();
  }
  async function selectNativeFile(file){
    if(nativeBusy||!file)return;
    clearNativeUpload();const gen=nativeUploadGeneration;
    if(!/\.elf$/i.test(file.name)||file.size<52||file.size>nativeUploadLimit){showToast("Select a valid ELF file up to "+fmtBytes(nativeUploadLimit),true);return;}
    try{
      const head=new Uint8Array(await file.slice(0,52).arrayBuffer());
      const p4=["waveshare_7b","jc8012p4a1c"].includes(config?.board);
      const machine=p4?243:94,archTag=p4?"P4LE":"S3LE";
      if(head[0]!==127||head[1]!==69||head[2]!==76||head[3]!==70||head[4]!==1||head[5]!==1||head[16]!==3||head[17]!==0||head[18]!==machine||head[19]!==0)throw new Error("Not a compatible ELF for this device");
      let id="";
      if(file.size>=100){
        const tail=new Uint8Array(await file.slice(-48).arrayBuffer());
        const decode=bytes=>String.fromCharCode(...bytes);
        if(decode(tail.slice(0,8))==="TACTMOD1"){
          id=decode(tail.slice(8,40)).split("\0")[0];
          if(!nativeIdValid(id)||id==="legacy"||tail[39]!==0||tail[40]!==1||tail[41]||tail[42]||tail[43]||decode(tail.slice(44))!==archTag)throw new Error("Unsupported module identity or architecture");
        }
      }
      if(gen!==nativeUploadGeneration)return;
      nativeSelectedId=id;nativeSelectedFile=file;$("nativeLegacy").open=!id;updateNativeUpload();
    }catch(e){if(gen===nativeUploadGeneration)showToast(e.message,true);}
  }
  $("nativeBrowse").addEventListener("click",()=>{if(!nativeBusy)$("nativeFile").click();});
  $("nativeFile").addEventListener("change",()=>selectNativeFile($("nativeFile").files[0]));
  $("nativeClear").addEventListener("click",()=>{if(!nativeBusy)clearNativeUpload();});
  const nativeDrop=$("nativeDrop");
  for(const event of ["dragenter","dragover"])nativeDrop.addEventListener(event,e=>{e.preventDefault();if(!nativeBusy)nativeDrop.classList.add("drag");});
  nativeDrop.addEventListener("dragleave",e=>{if(!nativeDrop.contains(e.relatedTarget))nativeDrop.classList.remove("drag");});
  nativeDrop.addEventListener("drop",e=>{e.preventDefault();nativeDrop.classList.remove("drag");if(!nativeBusy){if(e.dataTransfer.files.length!==1){showToast("Choose one ELF file at a time",true);return;}selectNativeFile(e.dataTransfer.files[0]);}});
  $("nativeInstall").addEventListener("click",()=>{
    if(nativeBusy)return;
    const id=nativeSelectedId?"":$("nativeId").value.trim(),file=nativeSelectedFile;
    if(!file)return;
    if(!nativeSelectedId&&(!nativeIdValid(id)||id==="legacy")){showToast("Enter the legacy module ID",true);return;}
    nativeOperation(async()=>{
      $("nativeMessage").textContent="Uploading module…";
      const body=new FormData();body.append("file",file,file.name);
      const result=await nativePost("upload",id,"",body);
      clearNativeUpload();return result.message;
    });
  });
  let initial = "overview";
  try {
    initial = localStorage.getItem("sn_page") || "overview";
  } catch (e) {}
  if (initial === "logs") initial = "debug"; // migrate saved navigation from older firmware
  if (!initial.startsWith("module-") && !document.querySelector('[data-nav="' + initial + '"]')) initial = "overview";
  initHelpTips();
  // The deck editor (deck.js) renders late and re-renders on every edit.
  let tipsQueued = false;
  new MutationObserver(() => {
    if (tipsQueued) return;
    tipsQueued = true;
    setTimeout(() => {
      tipsQueued = false;
      initHelpTips();
    });
  }).observe(document.body, { childList: true, subtree: true });
  (async () => {
    try {
      await loadConfig();
      if (!$("welcomeSetup").classList.contains("hidden")) initial = "overview";
      if (initial === "printer" && !printerAvailable) initial = "overview";
      if (["deck", "icons"].includes(initial) && !config?.deck) initial = "overview";
      await detectNativeModules();
      if(initial==="modules"&&!nativeAvailable) initial="overview";
      if(initial.startsWith("module-")&&!nativeMenuPages.has(initial))initial="overview";
      await pollStatus(true);
      await showPage(initial, true);
    } finally { portalReady = true; }
  })();
  // One scheduler for the Overview traffic. Never launch another status,
  // preview or Bambu request until the previous response has been consumed.
  async function backgroundTick() {
    if (!portalReady || pageLoading || requestBusy() || statusBusy || previewBusy || overviewBambuPolling ||
        (document.hidden && !awaitingOtaRestart)) return;
    const now = Date.now();
    const interval = awaitingOtaRestart ? 2000 : p4DiagnosticsAvailable ? 10000 : 5000;
    if (now - lastStatusPoll >= interval) { await pollStatus(); return; }
    if (awaitingOtaRestart || activePage() !== "overview") return;
    if ($("previewAuto").checked && now - lastPreview >= 5000) { await refreshPreview(); return; }
    if(nativeAvailable && now-lastNativeConnections>=15000){await refreshNativeConnections();return;}
    if (printerAvailable && now - lastOverviewBambu >= 15000) await refreshOverviewBambuConnection();
  }
  setInterval(backgroundTick, 1000);
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden) backgroundTick();
  });
})();
