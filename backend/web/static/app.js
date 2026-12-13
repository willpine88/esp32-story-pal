"use strict";

(function () {
  const VALID_TABS = ["overview", "tasks", "stories", "history", "settings", "firmware"];
  const STORIES_PAGE_SIZE = 8;

  // Global / Header DOM refs
  const toastEl = document.getElementById("toast");
  const healthPill = document.getElementById("health-pill");
  const tabButtons = Array.prototype.slice.call(document.querySelectorAll(".tab-btn"));
  const tabPanels = Array.prototype.slice.call(document.querySelectorAll(".tab-panel"));
  const tabBadgeOverview = document.getElementById("tab-badge-overview");
  const tabBadgeTasks = document.getElementById("tab-badge-tasks");

  // Overview DOM refs
  const statStatus = document.getElementById("stat-status");
  const statModel = document.getElementById("stat-model");
  const statOta = document.getElementById("stat-ota");
  const statStoriesSub = document.getElementById("stat-stories-sub");
  const statSkill = document.getElementById("stat-skill");
  const statModeSub = document.getElementById("stat-mode-sub");
  const statTimeslot = document.getElementById("stat-timeslot");
  const statTimeslotRange = document.getElementById("stat-timeslot-range");
  const batStateBadge = document.getElementById("bat-state-badge");
  const batUpdatedAt = document.getElementById("bat-updated-at");
  const batPercent = document.getElementById("bat-percent");
  const batDetails = document.getElementById("bat-details");
  const batMeter = document.getElementById("bat-meter");
  const batPowerMeta = document.getElementById("bat-power-meta");
  const batHistoryRange = document.getElementById("bat-history-range");
  const batSparkline = document.getElementById("bat-sparkline");

  const onboardingBanner = document.getElementById("onboarding-banner");
  const walletCarrots = document.getElementById("wallet-carrots");
  const walletStars = document.getElementById("wallet-stars");
  const walletTurns = document.getElementById("wallet-turns");
  const walletDeducted = document.getElementById("wallet-deducted");
  const pendingCountBadge = document.getElementById("pending-count-badge");
  const overviewActiveRunBox = document.getElementById("overview-active-run-box");
  const overviewPendingRunsList = document.getElementById("overview-pending-runs-list");
  const overviewIdleBox = document.getElementById("overview-idle-box");

  // Tasks DOM refs
  const tasksPendingBadge = document.getElementById("tasks-pending-badge");
  const tasksActiveRunBox = document.getElementById("tasks-active-run-box");
  const tasksPendingRunsList = document.getElementById("tasks-pending-runs-list");
  const tasksIdleNote = document.getElementById("tasks-idle-note");
  const tasksWalletMini = document.getElementById("tasks-wallet-mini");
  const adjustNoteInput = document.getElementById("wallet-adjust-note");
  const taskLaunchGrid = document.getElementById("task-launch-grid");
  const taskConfigList = document.getElementById("task-config-list");

  // Stories DOM refs
  const storiesSummaryBadge = document.getElementById("stories-summary-badge");
  const storySearchInput = document.getElementById("story-search-input");
  const storySortSelect = document.getElementById("story-sort-select");
  const storiesList = document.getElementById("stories-list");
  const storiesPagination = document.getElementById("stories-pagination");
  const storiesPrevBtn = document.getElementById("stories-prev-btn");
  const storiesNextBtn = document.getElementById("stories-next-btn");
  const storiesPageInfo = document.getElementById("stories-page-info");
  const maxEpisodesPerSeriesInput = document.getElementById("max-episodes-per-series");
  const strictAllowlistInput = document.getElementById("strict-allowlist");
  const allowedChannelsInput = document.getElementById("allowed-channels");
  const blockedKeywordsInput = document.getElementById("blocked-keywords");

  // History DOM refs
  const historyViewButtons = Array.prototype.slice.call(
    document.querySelectorAll("[data-history-view]")
  );
  const historyDaysButtons = Array.prototype.slice.call(
    document.querySelectorAll("[data-days]")
  );
  const historyDaysGroup = document.getElementById("history-days-group");
  const historyPeriodSummary = document.getElementById("history-period-summary");
  const histSumGood = document.getElementById("hist-sum-good");
  const histSumBad = document.getElementById("hist-sum-bad");
  const histSumTurns = document.getElementById("hist-sum-turns");
  const histSumCarrots = document.getElementById("hist-sum-carrots");
  const historyViewDaily = document.getElementById("history-view-daily");
  const historyViewLedger = document.getElementById("history-view-ledger");
  const historyViewChat = document.getElementById("history-view-chat");
  const dailySummaryList = document.getElementById("daily-summary-list");
  const ledgerList = document.getElementById("ledger-list");
  const historyList = document.getElementById("history-list");

  // Settings DOM refs
  const previewFreeSecInput = document.getElementById("preview-free-sec");
  const maxPreviewsTurnInput = document.getElementById("max-previews-turn");
  const starsPerCarrotInput = document.getElementById("stars-per-carrot");
  const dailyListeningCapInput = document.getElementById("daily-listening-cap");
  const maxDailyDeductionInput = document.getElementById("max-daily-deduction");
  const onboardingDaysInput = document.getElementById("onboarding-days");
  const onboardingStartCarrotsInput = document.getElementById("onboarding-start-carrots");
  const streakBonusDaysInput = document.getElementById("streak-bonus-days");
  const streakBonusCarrotsInput = document.getElementById("streak-bonus-carrots");
  const parentConfirmHoldMsInput = document.getElementById("parent-confirm-hold-ms");
  const maxVolInput = document.getElementById("max-volume");
  const maxVolVal = document.getElementById("max-volume-val");
  const screenRotationSelect = document.getElementById("screen-rotation");
  const sleepTimerInput = document.getElementById("sleep-timer");
  const batteryDimMinutesInput = document.getElementById("battery-dim-minutes");
  const batterySleepMinutesInput = document.getElementById("battery-sleep-minutes");
  const batteryCapacityMahInput = document.getElementById("battery-capacity-mah");
  const vadSilenceInput = document.getElementById("vad-silence");
  const vadThresholdInput = document.getElementById("vad-threshold");
  const activeSkillSelect = document.getElementById("active-skill");
  const slotMorningInput = document.getElementById("slot-morning");
  const slotNoonInput = document.getElementById("slot-noon");
  const slotAfternoonInput = document.getElementById("slot-afternoon");
  const slotEveningInput = document.getElementById("slot-evening");
  const slotNightInput = document.getElementById("slot-night");

  // Firmware DOM refs
  const otaInfo = document.getElementById("ota-info");

  // App state
  let activeTab = "overview";
  let toastTimer = null;
  let activeRunSnapshot = null;
  let activeRunFetchedAtMs = 0;
  let activeCountdownEls = [];
  let cachedSettings = null;
  let skillsLoaded = false;
  let taskConfigRenderedOnce = false;

  let allStories = [];
  let storiesPage = 1;

  let historyView = "daily";
  let historyDays = 7;

  // ---- Utilities ----

  function showToast(message, isError) {
    toastEl.textContent = message;
    toastEl.classList.remove("hidden", "error");
    if (isError) {
      toastEl.classList.add("error");
    }
    if (toastTimer) {
      clearTimeout(toastTimer);
    }
    toastTimer = setTimeout(function () {
      toastEl.classList.add("hidden");
    }, 4500);
  }

  function formatBytes(bytes) {
    if (!bytes || bytes <= 0) return "0 B";
    if (bytes < 1024) return bytes + " B";
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + " KB";
    return (bytes / (1024 * 1024)).toFixed(2) + " MB";
  }

  function formatDuration(sec) {
    const total = Math.max(0, Number(sec || 0));
    const m = Math.floor(total / 60);
    const s = total % 60;
    return m + "p " + String(s).padStart(2, "0") + "s";
  }

  function formatMmSs(sec) {
    const total = Math.max(0, Math.floor(Number(sec || 0)));
    const m = Math.floor(total / 60);
    const s = total % 60;
    return String(m).padStart(2, "0") + ":" + String(s).padStart(2, "0");
  }

  function parseLines(raw) {
    return raw
      .split(/\r?\n/)
      .map(function (line) { return line.trim(); })
      .filter(function (line) { return line.length > 0; });
  }

  function hhmmToMinutes(hhmm, fallback) {
    const parts = String(hhmm || "").split(":");
    if (parts.length !== 2) return fallback;
    const h = Number(parts[0]);
    const m = Number(parts[1]);
    if (!Number.isFinite(h) || !Number.isFinite(m)) return fallback;
    return h * 60 + m;
  }

  function computeCurrentTimeSlot(settings) {
    const s = settings || {};
    const mStr = s.slot_morning_start || "05:00";
    const nStr = s.slot_noon_start || "11:00";
    const aStr = s.slot_afternoon_start || "14:00";
    const eStr = s.slot_evening_start || "18:00";
    const niStr = s.slot_night_start || "20:30";

    const mMin = hhmmToMinutes(mStr, 300);
    const nMin = hhmmToMinutes(nStr, 660);
    const aMin = hhmmToMinutes(aStr, 840);
    const eMin = hhmmToMinutes(eStr, 1080);
    const niMin = hhmmToMinutes(niStr, 1230);

    const now = new Date();
    const cur = now.getHours() * 60 + now.getMinutes();

    if (cur >= mMin && cur < nMin) {
      return { name: "Buổi sáng", range: mStr + " – " + nStr };
    }
    if (cur >= nMin && cur < aMin) {
      return { name: "Buổi trưa", range: nStr + " – " + aStr };
    }
    if (cur >= aMin && cur < eMin) {
      return { name: "Buổi chiều", range: aStr + " – " + eStr };
    }
    if (cur >= eMin && cur < niMin) {
      return { name: "Buổi tối", range: eStr + " – " + niStr };
    }
    return { name: "Giờ ngủ đêm", range: niStr + " – " + mStr };
  }

  function updateTimeSlotDisplay() {
    const slot = computeCurrentTimeSlot(cachedSettings);
    statTimeslot.textContent = slot.name;
    statTimeslotRange.textContent = slot.range;
  }

  function ledgerKindLabel(kind) {
    const map = {
      onboarding_init: "Tuần làm quen",
      task_good: "Nhiệm vụ tốt",
      task_bad: "Nhiệm vụ chưa tốt",
      streak_bonus: "Thưởng chuỗi ngày",
      manual_adjust: "Bố mẹ chỉnh tay",
      story_turn: "Nghe truyện",
      story_star: "Nghe trọn (+sao)",
      star_convert: "Đổi sao lấy cà rốt",
    };
    return map[kind] || kind;
  }

  function skillLabel(skillId) {
    const map = {
      fairy_tale: "Kể chuyện cổ tích",
    };
    return map[skillId] || skillId || "—";
  }

  async function apiJson(url, options) {
    const resp = await fetch(url, options);
    const data = await resp.json().catch(function () { return {}; });
    if (!resp.ok) {
      throw new Error(data.detail || "Yêu cầu thất bại (HTTP " + resp.status + ")");
    }
    return data;
  }

  function jsonPostOptions(payload) {
    return {
      method: "POST",
      headers: { "Content-Type": "application/json; charset=utf-8" },
      body: JSON.stringify(payload),
    };
  }

  // ---- Tab Navigation & Hash Routing ----

  function getTabFromHash() {
    const raw = (window.location.hash || "").replace(/^#/, "").trim().toLowerCase();
    return VALID_TABS.indexOf(raw) !== -1 ? raw : "overview";
  }

  function switchTab(tab, updateHash) {
    const target = VALID_TABS.indexOf(tab) !== -1 ? tab : "overview";
    activeTab = target;

    tabButtons.forEach(function (btn) {
      const isActive = btn.dataset.tab === target;
      btn.classList.toggle("active", isActive);
      btn.setAttribute("aria-selected", isActive ? "true" : "false");
    });

    tabPanels.forEach(function (panel) {
      panel.classList.toggle("hidden", panel.dataset.panel !== target);
    });

    if (updateHash !== false) {
      const desiredHash = "#" + target;
      if (window.location.hash !== desiredHash) {
        window.location.hash = desiredHash;
      }
    }

    if (window.scrollY > 90) {
      window.scrollTo({ top: 0, behavior: "smooth" });
    }

    loadTabData(target).catch(function (err) {
      showToast(err.message, true);
    });
  }

  async function loadTabData(tab) {
    if (tab === "overview") {
      await Promise.all([
        loadHealth(),
        loadBatteryStatus(),
        loadMissionsOverview({ days: 7, includeConfig: false }),
        ensureSettingsLoaded(),
      ]);
      updateTimeSlotDisplay();
      return;
    }

    if (tab === "tasks") {
      await Promise.all([
        loadMissionsOverview({ days: 7, includeConfig: true }),
        ensureSettingsLoaded(),
      ]);
      return;
    }

    if (tab === "stories") {
      await Promise.all([
        loadStories(),
        loadSettingsOnly(),
      ]);
      return;
    }

    if (tab === "history") {
      await Promise.all([
        loadHistoryMissions(historyDays),
        loadChatHistory(),
      ]);
      return;
    }

    if (tab === "settings") {
      await loadSkillsAndSettings();
      return;
    }

    if (tab === "firmware") {
      await loadOta();
    }
  }

  // ---- Health ----

  async function loadHealth() {
    try {
      const data = await apiJson("/api/health");
      healthPill.textContent = "Đang chạy • v" + data.version;
      statStatus.textContent = "Trực tuyến • v" + data.version;
      statModel.textContent = "AI: " + data.model;
      statSkill.textContent = skillLabel(data.active_skill);
      statOta.textContent = data.ota_version ? "v" + data.ota_version : "Chưa có";
      statStoriesSub.textContent = String(data.cached_stories) + " truyện lưu máy";
    } catch (_err) {
      healthPill.textContent = "Mất kết nối";
      statStatus.textContent = "Mất kết nối";
    }
  }

  // ---- Device Battery Status & History ----

  function formatRelativeUpdated(isoStr) {
    if (!isoStr) return "Chưa nhận từ thiết bị";
    const dt = new Date(isoStr);
    if (Number.isNaN(dt.getTime())) return isoStr;
    const diffSec = Math.max(0, Math.floor((Date.now() - dt.getTime()) / 1000));
    const hhmmss = dt.toLocaleTimeString("vi-VN", {
      hour: "2-digit",
      minute: "2-digit",
      second: "2-digit",
    });
    if (diffSec < 60) return "Cập nhật " + hhmmss + " (" + diffSec + " giây trước)";
    if (diffSec < 3600) return "Cập nhật " + hhmmss + " (" + Math.floor(diffSec / 60) + " phút trước)";
    return "Cập nhật " + dt.toLocaleString("vi-VN", {
      day: "2-digit",
      month: "2-digit",
      hour: "2-digit",
      minute: "2-digit",
    });
  }

  function formatEtaMinutes(mins) {
    if (mins == null || mins <= 0 || mins > 1440) return "";
    const h = Math.floor(mins / 60);
    const m = mins % 60;
    if (h > 0 && m > 0) return "~" + h + "g " + m + "p";
    if (h > 0) return "~" + h + "g";
    return "~" + m + "p";
  }

  function renderBatterySparkline(history) {
    batSparkline.textContent = "";
    const pts = (history || []).filter(function (p) {
      return p && p.present && typeof p.percent === "number";
    });
    if (pts.length < 2) {
      batHistoryRange.textContent = pts.length === 1 ? "1 mẫu" : "Chưa có lịch sử";
      const note = document.createElement("span");
      note.className = "item-meta";
      note.textContent = pts.length === 1
        ? "Đang tích lũy lịch sử pin..."
        : "Chưa có điểm lịch sử pin.";
      batSparkline.appendChild(note);
      return;
    }

    const firstDt = new Date(pts[0].recorded_at);
    const lastDt = new Date(pts[pts.length - 1].recorded_at);
    const fmtHm = function (d) {
      return Number.isNaN(d.getTime())
        ? ""
        : d.toLocaleTimeString("vi-VN", { hour: "2-digit", minute: "2-digit" });
    };
    batHistoryRange.textContent = fmtHm(firstDt) + " → " + fmtHm(lastDt) + " (" + pts.length + " điểm)";

    const ns = "http://www.w3.org/2000/svg";
    const W = 240;
    const H = 46;
    const padX = 5;
    const padY = 5;
    const svg = document.createElementNS(ns, "svg");
    svg.setAttribute("viewBox", "0 0 " + W + " " + H);
    svg.setAttribute("preserveAspectRatio", "none");

    // 20% low-battery reference guide line
    const y20 = padY + (H - 2 * padY) * (1 - 0.2);
    const guide = document.createElementNS(ns, "line");
    guide.setAttribute("x1", String(padX));
    guide.setAttribute("y1", y20.toFixed(1));
    guide.setAttribute("x2", String(W - padX));
    guide.setAttribute("y2", y20.toFixed(1));
    guide.setAttribute("class", "bat-spark-grid");
    svg.appendChild(guide);

    const coords = pts.map(function (p, idx) {
      const x = padX + ((W - 2 * padX) * idx) / (pts.length - 1);
      const pct = Math.max(0, Math.min(100, p.percent));
      const y = padY + (H - 2 * padY) * (1 - pct / 100);
      return { x: x, y: y, chg: Boolean(p.charging || p.charge_done) };
    });

    const linePts = coords.map(function (c) {
      return c.x.toFixed(1) + "," + c.y.toFixed(1);
    }).join(" ");

    const areaPts =
      coords[0].x.toFixed(1) + "," + String(H - padY) + " " +
      linePts + " " +
      coords[coords.length - 1].x.toFixed(1) + "," + String(H - padY);

    const area = document.createElementNS(ns, "polygon");
    area.setAttribute("points", areaPts);
    area.setAttribute("class", "bat-spark-area");
    svg.appendChild(area);

    const poly = document.createElementNS(ns, "polyline");
    poly.setAttribute("points", linePts);
    poly.setAttribute("class", "bat-spark-line");
    svg.appendChild(poly);

    const last = coords[coords.length - 1];
    const dot = document.createElementNS(ns, "circle");
    dot.setAttribute("cx", last.x.toFixed(1));
    dot.setAttribute("cy", last.y.toFixed(1));
    dot.setAttribute("r", "3.2");
    dot.setAttribute("class", last.chg ? "bat-spark-dot-chg" : "bat-spark-dot");
    svg.appendChild(dot);

    batSparkline.appendChild(svg);
  }

  function powerEventLabel(ev) {
    const map = {
      boot: "Khởi động",
      sleep: "Vào chế độ ngủ",
      wake: "Thức dậy",
      poweroff: "Tắt nguồn",
      critical_poweroff: "Tự tắt bảo vệ pin",
      dim: "Mờ màn hình tiết kiệm pin",
    };
    return map[ev] || ev || "";
  }

  function renderBatteryStatus(payload) {
    const cur = payload && payload.current ? payload.current : null;
    const history = payload && Array.isArray(payload.history) ? payload.history : [];
    const powerEvents = payload && Array.isArray(payload.power_events) ? payload.power_events : [];

    batStateBadge.className = "badge";
    batMeter.className = "bat-meter";

    if (!cur) {
      batStateBadge.classList.add("badge-neutral");
      batStateBadge.textContent = "Chưa có dữ liệu";
      batUpdatedAt.textContent = "Chưa nhận từ thiết bị";
      batPercent.textContent = "—";
      batDetails.textContent = "Thiết bị sẽ tự gửi thông tin pin khi kết nối (fw ≥ 0.7.0).";
      batPowerMeta.textContent = "";
      batMeter.classList.add("bat-usb");
      batMeter.value = 0;
      renderBatterySparkline([]);
      return;
    }

    batUpdatedAt.textContent = formatRelativeUpdated(cur.updated_at);
    const parts = [];
    if (cur.fw_version) parts.push("fw v" + cur.fw_version);

    const pwrMetaParts = [];
    if (cur.last_power_event) {
      const evLabel = powerEventLabel(cur.last_power_event);
      let evTime = "";
      if (cur.last_power_event_at) {
        const edt = new Date(cur.last_power_event_at);
        if (!Number.isNaN(edt.getTime())) {
          evTime = " (" + edt.toLocaleTimeString("vi-VN", { hour: "2-digit", minute: "2-digit" }) + ")";
        }
      }
      pwrMetaParts.push("Trạng thái nguồn gần nhất: " + evLabel + evTime);
    } else if (powerEvents.length > 0) {
      pwrMetaParts.push("Gần nhất: " + powerEventLabel(powerEvents[0].event));
    }
    if (typeof cur.last_sleep_avg_ma === "number" && cur.last_sleep_avg_ma !== 0) {
      pwrMetaParts.push("Dòng khi ngủ: " + cur.last_sleep_avg_ma + " mA");
    }
    batPowerMeta.textContent = pwrMetaParts.join(" • ");

    const pm = cur.power_mode || "awake";

    if (!cur.present) {
      if (pm === "sleeping") {
        batStateBadge.classList.add("badge-sleep");
        batStateBadge.textContent = "Đang ngủ";
      } else if (pm === "off") {
        batStateBadge.classList.add("badge-off");
        batStateBadge.textContent = "Đã tắt nguồn";
      } else {
        batStateBadge.classList.add("badge-usb");
        batStateBadge.textContent = "Nguồn USB";
      }
      batPercent.textContent = "USB";
      parts.unshift("Không gắn pin • Đang chạy bằng nguồn USB");
      batDetails.textContent = parts.join(" • ");
      batMeter.classList.add("bat-usb");
      batMeter.value = 100;
      renderBatterySparkline(history);
      return;
    }

    const pct = typeof cur.percent === "number" ? cur.percent : 0;
    batPercent.textContent = String(pct) + "%";
    batMeter.value = pct;

    if (pm === "off") {
      batStateBadge.classList.add("badge-off");
      batStateBadge.textContent = "Đã tắt nguồn";
      batMeter.classList.add(pct < 8 ? "bat-crit" : (pct < 20 ? "bat-low" : "bat-ok"));
    } else if (pm === "sleeping") {
      batStateBadge.classList.add("badge-sleep");
      batStateBadge.textContent = "Đang ngủ";
      batMeter.classList.add(pct < 20 ? "bat-low" : "bat-ok");
    } else if (cur.charge_done) {
      batStateBadge.classList.add("badge-safe");
      batStateBadge.textContent = "Pin đầy (USB)";
      batMeter.classList.add("bat-ok");
    } else if (cur.charging) {
      batStateBadge.classList.add("badge-safe");
      batStateBadge.textContent = "⚡ Đang sạc";
      batMeter.classList.add("bat-charging");
    } else if (pct < 8) {
      batStateBadge.classList.add("badge-warn");
      batStateBadge.textContent = "Pin rất yếu (<8%)";
      batMeter.classList.add("bat-crit");
    } else if (pct < 20) {
      batStateBadge.classList.add("badge-low");
      batStateBadge.textContent = "Pin yếu (<20%)";
      batMeter.classList.add("bat-low");
    } else if (pm === "dim") {
      batStateBadge.classList.add("badge-sleep");
      batStateBadge.textContent = "Tiết kiệm pin (mờ)";
      batMeter.classList.add("bat-ok");
    } else {
      batStateBadge.classList.add("badge-safe");
      batStateBadge.textContent = "Đang dùng pin";
      batMeter.classList.add("bat-ok");
    }

    if (typeof cur.voltage_mv === "number" && cur.voltage_mv > 0) {
      parts.unshift((cur.voltage_mv / 1000).toFixed(2) + " V");
    }
    if (typeof cur.current_ma === "number") {
      const sign = cur.current_ma > 0 ? "+" : "";
      parts.splice(1, 0, sign + cur.current_ma + " mA");
    }
    if (typeof cur.full_charge_mah === "number" && cur.full_charge_mah > 0) {
      const capStr = typeof cur.remaining_mah === "number"
        ? cur.remaining_mah + "/" + cur.full_charge_mah + " mAh"
        : cur.full_charge_mah + " mAh";
      parts.push(capStr);
    }
    if (cur.charging && cur.time_to_full_min) {
      const eta = formatEtaMinutes(cur.time_to_full_min);
      if (eta) parts.push("Đầy sau " + eta);
    } else if (!cur.usb_present && cur.time_to_empty_min) {
      const eta = formatEtaMinutes(cur.time_to_empty_min);
      if (eta) parts.push("Còn " + eta);
    }
    batDetails.textContent = parts.join(" • ") || "—";
    renderBatterySparkline(history);
  }

  async function loadBatteryStatus() {
    try {
      const data = await apiJson("/api/parent/device/battery?limit=48");
      renderBatteryStatus(data);
    } catch (_err) {
      // Keep previous display on transient network hiccup
    }
  }

  // ---- Wallet, Active Run & Pending Approvals ----

  function updatePendingBadges(count) {
    if (count > 0) {
      const label = String(count) + " chờ duyệt";
      pendingCountBadge.textContent = label;
      pendingCountBadge.classList.remove("hidden");
      tasksPendingBadge.textContent = label;
      tasksPendingBadge.classList.remove("hidden");
      tabBadgeOverview.classList.remove("hidden");
      tabBadgeTasks.textContent = String(count);
      tabBadgeTasks.classList.remove("hidden");
    } else {
      pendingCountBadge.classList.add("hidden");
      tasksPendingBadge.classList.add("hidden");
      tabBadgeOverview.classList.add("hidden");
      tabBadgeTasks.classList.add("hidden");
    }
  }

  function renderWallet(wallet) {
    walletCarrots.textContent = String(wallet.carrots) + " củ";
    walletStars.textContent = String(wallet.stars) + " / " + String(wallet.stars_per_carrot);
    walletTurns.textContent = String(wallet.turns_used_today) + " / " + String(wallet.daily_listening_cap);
    walletDeducted.textContent = String(wallet.carrots_deducted_today) + " / " + String(wallet.max_daily_deduction);

    tasksWalletMini.textContent =
      "Ví: " + wallet.carrots + " cà rốt • " + wallet.stars + "/" + wallet.stars_per_carrot + " sao • " +
      wallet.turns_used_today + "/" + wallet.daily_listening_cap + " lượt";

    if (wallet.onboarding_active) {
      onboardingBanner.textContent =
        "Tuần làm quen đang bật (còn " +
        wallet.onboarding_days_left +
        " ngày • chỉ cộng, không trừ cà rốt)";
      statModeSub.textContent = "Tuần làm quen (" + wallet.onboarding_days_left + " ngày)";
    } else if (!wallet.can_listen && wallet.listening_blocked_reason === "daily_cap") {
      onboardingBanner.textContent = "Bé đã nghe đủ giới hạn lượt hôm nay — ngày mai nghe tiếp nhé!";
      statModeSub.textContent = "Đủ lượt nghe hôm nay";
    } else if (!wallet.can_listen && wallet.listening_blocked_reason === "no_carrots") {
      onboardingBanner.textContent = "Bé đang hết cà rốt — làm nhiệm vụ để có thêm lượt nghe truyện!";
      statModeSub.textContent = "Cần thêm cà rốt";
    } else {
      onboardingBanner.textContent =
        "Chế độ thường • Ví không xuống dưới 0 • Trừ tối đa " + wallet.max_daily_deduction + " cà rốt/ngày";
      statModeSub.textContent = "Chế độ thường";
    }
  }

  function buildActiveRunCard(run) {
    const card = document.createElement("div");
    card.className = "item-row active-card";

    const top = document.createElement("div");
    top.className = "item-top";

    const left = document.createElement("div");
    const title = document.createElement("div");
    title.className = "item-title";
    title.textContent = "Đang thực hiện: " + run.task_name;

    const timer = document.createElement("div");
    timer.className = "item-meta";
    timer.textContent = "Còn lại: " + formatMmSs(run.remaining_sec);
    activeCountdownEls.push(timer);

    left.appendChild(title);
    left.appendChild(timer);

    const badge = document.createElement("span");
    badge.className = "badge badge-safe";
    badge.textContent = "Đang đếm ngược";

    top.appendChild(left);
    top.appendChild(badge);

    const controls = document.createElement("div");
    controls.className = "approval-controls";

    const finBtn = document.createElement("button");
    finBtn.type = "button";
    finBtn.className = "btn btn-primary btn-sm";
    finBtn.textContent = "Báo xong sớm (chờ duyệt)";
    finBtn.addEventListener("click", async function () {
      try {
        await apiJson("/api/parent/tasks/" + run.id + "/finish", { method: "POST" });
        showToast("Đã chuyển nhiệm vụ sang chờ duyệt.", false);
        await loadMissionsOverview({ days: 7, includeConfig: false });
      } catch (err) {
        showToast(err.message, true);
      }
    });

    const cancelBtn = document.createElement("button");
    cancelBtn.type = "button";
    cancelBtn.className = "btn btn-secondary btn-sm";
    cancelBtn.textContent = "Hủy nhiệm vụ";
    cancelBtn.addEventListener("click", async function () {
      try {
        await apiJson(
          "/api/parent/tasks/" + run.id + "/approve",
          jsonPostOptions({ outcome: "cancel", note: "Hủy từ web" })
        );
        showToast("Đã hủy nhiệm vụ đang chạy.", false);
        await loadMissionsOverview({ days: 7, includeConfig: false });
      } catch (err) {
        showToast(err.message, true);
      }
    });

    controls.appendChild(finBtn);
    controls.appendChild(cancelBtn);

    card.appendChild(top);
    card.appendChild(controls);
    return card;
  }

  function buildPendingRunCard(run, wallet) {
    const card = document.createElement("div");
    card.className = "item-row pending-card";

    const top = document.createElement("div");
    top.className = "item-top";

    const left = document.createElement("div");
    const title = document.createElement("div");
    title.className = "item-title";
    title.textContent = "Chờ bố mẹ duyệt: " + run.task_name;

    const meta = document.createElement("div");
    meta.className = "item-meta";
    const waitLabel = run.pending_minutes >= 120
      ? "Đã chờ " + Math.floor(run.pending_minutes / 60) + " giờ (vẫn giữ chờ, không tự cộng/trừ)"
      : "Đã chờ " + run.pending_minutes + " phút";
    meta.textContent =
      "Ngày " + run.local_date + " • " + waitLabel +
      " • Thưởng +" + run.reward_carrots + " / Phạt -" + run.penalty_carrots;

    left.appendChild(title);
    left.appendChild(meta);

    const badge = document.createElement("span");
    badge.className = "badge badge-warn";
    badge.textContent = "Chờ duyệt";

    top.appendChild(left);
    top.appendChild(badge);

    const controls = document.createElement("div");
    controls.className = "approval-controls";

    const noteInput = document.createElement("input");
    noteInput.type = "text";
    noteInput.maxLength = 200;
    noteInput.placeholder = "Ghi chú của bố mẹ (tùy chọn)";

    const goodBtn = document.createElement("button");
    goodBtn.type = "button";
    goodBtn.className = "btn btn-safe btn-sm";
    goodBtn.textContent = "Tốt (+" + run.reward_carrots + ")";
    goodBtn.addEventListener("click", async function () {
      try {
        const res = await apiJson(
          "/api/parent/tasks/" + run.id + "/approve",
          jsonPostOptions({ outcome: "good", note: noteInput.value.trim() })
        );
        const bonusTxt = res.run.streak_bonus > 0 ? " (gồm thưởng chuỗi!)" : "";
        showToast("Đã duyệt Tốt! +" + res.run.carrots_delta + " cà rốt" + bonusTxt, false);
        await loadMissionsOverview({ days: 7, includeConfig: false });
      } catch (err) {
        showToast(err.message, true);
      }
    });

    const badBtn = document.createElement("button");
    badBtn.type = "button";
    badBtn.className = "btn btn-danger btn-sm";
    badBtn.textContent =
      wallet.onboarding_active || run.penalty_carrots === 0
        ? "Chưa tốt (0)"
        : "Chưa tốt (-" + run.penalty_carrots + ")";
    badBtn.addEventListener("click", async function () {
      try {
        const res = await apiJson(
          "/api/parent/tasks/" + run.id + "/approve",
          jsonPostOptions({ outcome: "bad", note: noteInput.value.trim() })
        );
        showToast(
          "Đã duyệt Chưa tốt (" + res.run.carrots_delta + " cà rốt). Bé Thỏ sẽ động viên bé!",
          false
        );
        await loadMissionsOverview({ days: 7, includeConfig: false });
      } catch (err) {
        showToast(err.message, true);
      }
    });

    const cancelBtn = document.createElement("button");
    cancelBtn.type = "button";
    cancelBtn.className = "btn btn-secondary btn-sm";
    cancelBtn.textContent = "Bỏ qua";
    cancelBtn.addEventListener("click", async function () {
      try {
        await apiJson(
          "/api/parent/tasks/" + run.id + "/approve",
          jsonPostOptions({ outcome: "cancel", note: noteInput.value.trim() })
        );
        showToast("Đã bỏ qua lượt nhiệm vụ chờ duyệt.", false);
        await loadMissionsOverview({ days: 7, includeConfig: false });
      } catch (err) {
        showToast(err.message, true);
      }
    });

    controls.appendChild(noteInput);
    controls.appendChild(goodBtn);
    controls.appendChild(badBtn);
    controls.appendChild(cancelBtn);

    card.appendChild(top);
    card.appendChild(controls);
    return card;
  }

  function renderActiveAndPendingInto(activeContainer, pendingContainer, idleEl, overview) {
    activeContainer.replaceChildren();
    pendingContainer.replaceChildren();

    const hasActive = Boolean(overview.active_run);
    const pending = overview.pending_runs || [];

    if (hasActive) {
      activeContainer.appendChild(buildActiveRunCard(overview.active_run));
    }

    pending.forEach(function (run) {
      pendingContainer.appendChild(buildPendingRunCard(run, overview.wallet));
    });

    const isEmpty = !hasActive && pending.length === 0;
    idleEl.classList.toggle("hidden", !isEmpty);
  }

  function renderActiveAndPending(overview) {
    activeCountdownEls = [];
    activeRunSnapshot = overview.active_run || null;
    activeRunFetchedAtMs = Date.now();

    const pending = overview.pending_runs || [];
    updatePendingBadges(pending.length);

    renderActiveAndPendingInto(
      overviewActiveRunBox,
      overviewPendingRunsList,
      overviewIdleBox,
      overview
    );
    renderActiveAndPendingInto(
      tasksActiveRunBox,
      tasksPendingRunsList,
      tasksIdleNote,
      overview
    );
  }

  // ---- Task Launchers & Task Definitions ----

  function renderTaskLaunchers(overview) {
    taskLaunchGrid.replaceChildren();
    const tasks = overview.tasks || [];
    const hasRunning = Boolean(overview.active_run);
    const nightStart = (cachedSettings && cachedSettings.slot_night_start) || slotNightInput.value || "20:30";

    const enabledTasks = tasks.filter(function (t) { return t.enabled; });
    if (!enabledTasks.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có nhiệm vụ nào đang bật.";
      taskLaunchGrid.appendChild(empty);
      return;
    }

    enabledTasks.forEach(function (task) {
      const card = document.createElement("div");
      card.className = "task-card";

      const head = document.createElement("div");
      head.className = "task-card-head";
      const name = document.createElement("span");
      name.className = "task-card-name";
      name.textContent = task.name;
      const streak = document.createElement("span");
      streak.className = "badge badge-safe";
      streak.textContent = "Chuỗi " + task.current_streak + " ngày";
      head.appendChild(name);
      head.appendChild(streak);

      const meta = document.createElement("div");
      meta.className = "item-meta";
      const durTxt = task.use_night_slot
        ? "Theo giờ ngủ đêm (" + nightStart + ")"
        : task.duration_min + " phút";
      meta.textContent =
        durTxt + " • +" + task.reward_carrots + " / -" + task.penalty_carrots + " cà rốt";

      const startBtn = document.createElement("button");
      startBtn.type = "button";
      startBtn.className = "btn btn-primary";
      startBtn.textContent = "Bắt đầu";
      startBtn.disabled = hasRunning;
      startBtn.addEventListener("click", async function () {
        try {
          await apiJson("/api/parent/tasks/start", jsonPostOptions({ task_id: task.id }));
          showToast("Đã bắt đầu nhiệm vụ: " + task.name + " trên máy Bé Thỏ!", false);
          await loadMissionsOverview({ days: 7, includeConfig: false });
        } catch (err) {
          showToast(err.message, true);
        }
      });

      card.appendChild(head);
      card.appendChild(meta);
      if (task.tip) {
        const tip = document.createElement("div");
        tip.className = "item-meta";
        tip.textContent = "Gợi ý: " + task.tip;
        card.appendChild(tip);
      }
      card.appendChild(startBtn);
      taskLaunchGrid.appendChild(card);
    });
  }

  function renderTaskConfig(tasks) {
    taskConfigList.replaceChildren();
    (tasks || []).forEach(function (task) {
      const row = document.createElement("div");
      row.className = "item-row";

      const form = document.createElement("form");
      form.className = "task-config-form";

      function makeInputField(labelText, type, val, attrs) {
        const lbl = document.createElement("label");
        lbl.className = "field";
        const sp = document.createElement("span");
        sp.textContent = labelText;
        const inp = document.createElement("input");
        inp.type = type;
        if (type === "checkbox") {
          inp.checked = Boolean(val);
        } else {
          inp.value = String(val);
        }
        Object.keys(attrs || {}).forEach(function (k) {
          inp.setAttribute(k, String(attrs[k]));
        });
        lbl.appendChild(sp);
        lbl.appendChild(inp);
        return { lbl: lbl, inp: inp };
      }

      const fName = makeInputField("Tên nhiệm vụ", "text", task.name, { maxlength: 60, required: "required" });
      const fDur = makeInputField("Thời gian (phút)", "number", task.duration_min, { min: 0, max: 240 });
      const fRew = makeInputField("Thưởng (+)", "number", task.reward_carrots, { min: 0, max: 10 });
      const fPen = makeInputField("Phạt (-)", "number", task.penalty_carrots, { min: 0, max: 10 });
      const fTip = makeInputField("Gợi ý cho bố mẹ", "text", task.tip || "", { maxlength: 200 });
      fTip.lbl.classList.add("full-width");

      const fNight = document.createElement("label");
      fNight.className = "field checkbox-field";
      const nightCb = document.createElement("input");
      nightCb.type = "checkbox";
      nightCb.checked = Boolean(task.use_night_slot);
      const nightSp = document.createElement("span");
      nightSp.textContent = "Theo giờ ngủ đêm";
      fNight.appendChild(nightCb);
      fNight.appendChild(nightSp);

      const fEnabled = document.createElement("label");
      fEnabled.className = "field checkbox-field";
      const enCb = document.createElement("input");
      enCb.type = "checkbox";
      enCb.checked = Boolean(task.enabled);
      const enSp = document.createElement("span");
      enSp.textContent = "Đang bật";
      fEnabled.appendChild(enCb);
      fEnabled.appendChild(enSp);

      const saveBtn = document.createElement("button");
      saveBtn.type = "submit";
      saveBtn.className = "btn btn-secondary";
      saveBtn.textContent = "Lưu";

      form.appendChild(fName.lbl);
      form.appendChild(fDur.lbl);
      form.appendChild(fRew.lbl);
      form.appendChild(fPen.lbl);
      form.appendChild(fNight);
      form.appendChild(fEnabled);
      form.appendChild(fTip.lbl);
      form.appendChild(saveBtn);

      form.addEventListener("submit", async function (ev) {
        ev.preventDefault();
        try {
          await apiJson(
            "/api/parent/tasks/" + encodeURIComponent(task.id),
            jsonPostOptions({
              name: fName.inp.value.trim(),
              duration_min: Number(fDur.inp.value),
              reward_carrots: Number(fRew.inp.value),
              penalty_carrots: Number(fPen.inp.value),
              use_night_slot: nightCb.checked,
              enabled: enCb.checked,
              tip: fTip.inp.value.trim(),
            })
          );
          showToast("Đã lưu nhiệm vụ: " + fName.inp.value.trim(), false);
          await loadMissionsOverview({ days: 7, includeConfig: true });
        } catch (err) {
          showToast(err.message, true);
        }
      });

      row.appendChild(form);
      taskConfigList.appendChild(row);
    });
  }

  async function loadMissionsOverview(opts) {
    const options = opts || {};
    const days = options.days || 7;
    const overview = await apiJson("/api/parent/missions/overview?days=" + encodeURIComponent(days));
    renderWallet(overview.wallet);
    renderActiveAndPending(overview);
    renderTaskLaunchers(overview);
    if (options.includeConfig || !taskConfigRenderedOnce) {
      renderTaskConfig(overview.tasks);
      taskConfigRenderedOnce = true;
    }
    return overview;
  }

  // ---- Stories Tab (Search, Sort, Pagination, Downloads, Series Cap) ----

  function getFilteredStories() {
    const q = (storySearchInput.value || "").trim().toLowerCase();
    const sortMode = storySortSelect.value || "recent";

    let list = allStories.slice();
    if (q) {
      list = list.filter(function (story) {
        const hay = [story.title || "", story.channel || "", story.query_hint || ""]
          .join(" ")
          .toLowerCase();
        return hay.indexOf(q) !== -1;
      });
    }

    if (sortMode === "plays_desc") {
      list.sort(function (a, b) { return (b.play_count || 0) - (a.play_count || 0); });
    } else if (sortMode === "plays_asc") {
      list.sort(function (a, b) { return (a.play_count || 0) - (b.play_count || 0); });
    } else if (sortMode === "title_asc") {
      list.sort(function (a, b) { return String(a.title || "").localeCompare(String(b.title || ""), "vi"); });
    }
    return list;
  }

  function renderStories() {
    const filtered = getFilteredStories();
    const totalBytes = allStories.reduce(function (acc, st) { return acc + Number(st.size_bytes || 0); }, 0);
    const hasQuery = (storySearchInput.value || "").trim().length > 0;

    storiesSummaryBadge.textContent = hasQuery
      ? filtered.length + " / " + allStories.length + " truyện"
      : allStories.length + " truyện • " + formatBytes(totalBytes);
    statStoriesSub.textContent = String(allStories.length) + " truyện lưu máy";

    storiesList.replaceChildren();

    if (!filtered.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = hasQuery
        ? "Không tìm thấy truyện nào khớp từ khóa."
        : "Chưa có truyện nào được lưu trong kho máy chủ.";
      storiesList.appendChild(empty);
      storiesPagination.classList.add("hidden");
      return;
    }

    const totalPages = Math.max(1, Math.ceil(filtered.length / STORIES_PAGE_SIZE));
    if (storiesPage > totalPages) storiesPage = totalPages;
    if (storiesPage < 1) storiesPage = 1;

    const startIdx = (storiesPage - 1) * STORIES_PAGE_SIZE;
    const slice = filtered.slice(startIdx, startIdx + STORIES_PAGE_SIZE);

    slice.forEach(function (story) {
      const row = document.createElement("div");
      row.className = "item-row";

      const top = document.createElement("div");
      top.className = "item-top";

      const infoWrap = document.createElement("div");
      const title = document.createElement("div");
      title.className = "item-title";
      title.textContent = story.title;

      const meta = document.createElement("div");
      meta.className = "item-meta";
      meta.textContent =
        (story.channel || "Không rõ kênh") +
        " • " +
        formatDuration(story.duration_sec) +
        " • " +
        formatBytes(story.size_bytes) +
        " • Nghe " +
        story.play_count +
        " lần";

      infoWrap.appendChild(title);
      infoWrap.appendChild(meta);

      const actionWrap = document.createElement("div");
      actionWrap.className = "item-actions";

      if (typeof story.audio_url === "string" && story.audio_url.indexOf("/api/audio/") === 0) {
        const dlLink = document.createElement("a");
        dlLink.className = "btn btn-secondary btn-sm";
        dlLink.href = story.audio_url;
        dlLink.setAttribute("download", (story.id || "story") + ".mp3");
        dlLink.textContent = "Tải MP3";
        actionWrap.appendChild(dlLink);
      }

      const delBtn = document.createElement("button");
      delBtn.type = "button";
      delBtn.className = "btn btn-danger btn-sm";
      delBtn.textContent = "Xóa cache";
      delBtn.dataset.armed = "0";
      delBtn.addEventListener("click", async function () {
        if (delBtn.dataset.armed !== "1") {
          delBtn.dataset.armed = "1";
          delBtn.textContent = "Bấm lại để xóa";
          setTimeout(function () {
            if (delBtn.isConnected) {
              delBtn.dataset.armed = "0";
              delBtn.textContent = "Xóa cache";
            }
          }, 4000);
          return;
        }
        try {
          await apiJson("/api/parent/stories/" + encodeURIComponent(story.id) + "/delete", {
            method: "POST",
          });
          showToast("Đã xóa truyện khỏi kho lưu trữ.", false);
          await loadStories();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      actionWrap.appendChild(delBtn);
      top.appendChild(infoWrap);
      top.appendChild(actionWrap);

      const audio = document.createElement("audio");
      audio.controls = true;
      audio.preload = "none";
      if (typeof story.audio_url === "string" && story.audio_url.indexOf("/api/audio/") === 0) {
        audio.src = story.audio_url;
      }

      row.appendChild(top);
      row.appendChild(audio);
      storiesList.appendChild(row);
    });

    if (totalPages > 1) {
      storiesPagination.classList.remove("hidden");
      storiesPageInfo.textContent = "Trang " + storiesPage + " / " + totalPages;
      storiesPrevBtn.disabled = storiesPage <= 1;
      storiesNextBtn.disabled = storiesPage >= totalPages;
    } else {
      storiesPagination.classList.add("hidden");
    }
  }

  async function loadStories() {
    allStories = await apiJson("/api/parent/stories");
    renderStories();
  }

  // ---- History Tab ----

  function setHistoryView(view) {
    historyView = view;
    historyViewButtons.forEach(function (btn) {
      btn.classList.toggle("active", btn.dataset.historyView === view);
    });
    historyViewDaily.classList.toggle("hidden", view !== "daily");
    historyViewLedger.classList.toggle("hidden", view !== "ledger");
    historyViewChat.classList.toggle("hidden", view !== "chat");
    historyDaysGroup.classList.toggle("hidden", view === "chat");
    historyPeriodSummary.classList.toggle("hidden", view === "chat");
  }

  function renderDailyAndLedger(overview) {
    const summaries = overview.daily_summaries || [];
    let sumGood = 0;
    let sumBad = 0;
    let sumTurns = 0;
    let sumCompleted = 0;
    let sumEarned = 0;
    let sumDeducted = 0;

    summaries.forEach(function (d) {
      sumGood += Number(d.tasks_good || 0);
      sumBad += Number(d.tasks_bad || 0);
      sumTurns += Number(d.turns_used || 0);
      sumCompleted += Number(d.stories_completed || 0);
      sumEarned += Number(d.carrots_earned || 0);
      sumDeducted += Number(d.carrots_deducted || 0);
    });

    histSumGood.textContent = String(sumGood);
    histSumBad.textContent = String(sumBad);
    histSumTurns.textContent = sumTurns + " (" + sumCompleted + " trọn)";
    histSumCarrots.textContent = "+" + sumEarned + " / -" + sumDeducted;

    dailySummaryList.replaceChildren();
    if (!summaries.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có dữ liệu thống kê.";
      dailySummaryList.appendChild(empty);
    } else {
      summaries.forEach(function (d) {
        const card = document.createElement("div");
        card.className = "daily-card";

        const title = document.createElement("div");
        title.className = "item-title";
        title.textContent = d.local_date;

        const line1 = document.createElement("div");
        line1.className = "item-meta";
        line1.textContent =
          "Nhiệm vụ: " + d.tasks_good + " tốt • " + d.tasks_bad + " chưa tốt" +
          (d.tasks_pending > 0 ? " • " + d.tasks_pending + " chờ" : "");

        const line2 = document.createElement("div");
        line2.className = "item-meta";
        line2.textContent =
          "Cà rốt: +" + d.carrots_earned + " / -" + d.carrots_deducted +
          " • Nghe: " + d.turns_used + " lượt (" + d.stories_completed + " trọn)";

        card.appendChild(title);
        card.appendChild(line1);
        card.appendChild(line2);

        if (d.stories && d.stories.length > 0) {
          const st = document.createElement("div");
          st.className = "item-meta";
          st.textContent = "Truyện: " + d.stories.slice(0, 3).join(", ");
          card.appendChild(st);
        }

        dailySummaryList.appendChild(card);
      });
    }

    ledgerList.replaceChildren();
    const ledger = overview.recent_ledger || [];
    if (!ledger.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có biến động ví cà rốt nào.";
      ledgerList.appendChild(empty);
      return;
    }

    ledger.slice(0, 30).forEach(function (entry) {
      const row = document.createElement("div");
      row.className = "item-row";

      const top = document.createElement("div");
      top.className = "item-top";

      const left = document.createElement("div");
      const title = document.createElement("div");
      title.className = "item-title";
      title.textContent = ledgerKindLabel(entry.kind) + (entry.note ? " — " + entry.note : "");

      const meta = document.createElement("div");
      meta.className = "item-meta";
      meta.textContent =
        entry.local_date + " • Ví sau: " + entry.carrots_after + " cà rốt, " + entry.stars_after + " sao";

      left.appendChild(title);
      left.appendChild(meta);

      const badge = document.createElement("span");
      const isPositive = entry.carrots_delta > 0 || entry.stars_delta > 0;
      const isNegative = entry.carrots_delta < 0;
      badge.className = "badge " + (isNegative ? "badge-reject" : (isPositive ? "badge-safe" : "badge-warn"));
      const parts = [];
      if (entry.carrots_delta !== 0) {
        parts.push((entry.carrots_delta > 0 ? "+" : "") + entry.carrots_delta + " cà rốt");
      }
      if (entry.stars_delta !== 0) {
        parts.push((entry.stars_delta > 0 ? "+" : "") + entry.stars_delta + " sao");
      }
      badge.textContent = parts.length ? parts.join(", ") : "0";

      top.appendChild(left);
      top.appendChild(badge);
      row.appendChild(top);
      ledgerList.appendChild(row);
    });
  }

  async function loadHistoryMissions(days) {
    const overview = await apiJson("/api/parent/missions/overview?days=" + encodeURIComponent(days));
    renderDailyAndLedger(overview);
    updatePendingBadges((overview.pending_runs || []).length);
  }

  async function loadChatHistory() {
    const items = await apiJson("/api/parent/history?limit=40");
    historyList.replaceChildren();

    if (!items.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có lượt trò chuyện nào của bé.";
      historyList.appendChild(empty);
      return;
    }

    items.forEach(function (entry) {
      const row = document.createElement("div");
      row.className = "item-row";

      const top = document.createElement("div");
      top.className = "item-top";

      const left = document.createElement("div");
      const title = document.createElement("div");
      title.className = "item-title";
      title.textContent = entry.transcript || "(Không rõ lời bé nói)";

      const reply = document.createElement("div");
      reply.className = "item-meta";
      reply.textContent = "Bé Thỏ: " + entry.reply_text;

      left.appendChild(title);
      left.appendChild(reply);

      if (entry.story_title) {
        const st = document.createElement("div");
        st.className = "item-meta";
        st.textContent = "Truyện phát: " + entry.story_title;
        left.appendChild(st);
      }

      const badge = document.createElement("span");
      badge.className = "badge " + (entry.safe ? "badge-safe" : "badge-reject");
      badge.textContent = entry.safe ? entry.action : "Đã chặn (" + entry.action + ")";

      top.appendChild(left);
      top.appendChild(badge);

      const foot = document.createElement("div");
      foot.className = "item-meta";
      foot.textContent = entry.created_at + " • " + entry.latency_ms + " ms";

      row.appendChild(top);
      row.appendChild(foot);
      historyList.appendChild(row);
    });
  }

  // ---- Settings & Skills ----

  function applySettingsToInputs(settings) {
    cachedSettings = settings;

    previewFreeSecInput.value = String(settings.preview_free_sec ?? 30);
    maxPreviewsTurnInput.value = String(settings.max_previews_per_turn ?? 3);
    starsPerCarrotInput.value = String(settings.stars_per_carrot ?? 5);
    dailyListeningCapInput.value = String(settings.daily_listening_cap ?? 6);
    maxDailyDeductionInput.value = String(settings.max_daily_deduction ?? 2);
    onboardingDaysInput.value = String(settings.onboarding_days ?? 7);
    onboardingStartCarrotsInput.value = String(settings.onboarding_start_carrots ?? 5);
    streakBonusDaysInput.value = String(settings.streak_bonus_days ?? 3);
    streakBonusCarrotsInput.value = String(settings.streak_bonus_carrots ?? 1);
    parentConfirmHoldMsInput.value = String(settings.parent_confirm_hold_ms ?? 1500);

    maxVolInput.value = String(settings.max_volume);
    maxVolVal.textContent = String(settings.max_volume);
    screenRotationSelect.value = String(settings.screen_rotation ?? 90);
    sleepTimerInput.value = String(settings.sleep_timer_minutes);
    batteryDimMinutesInput.value = String(settings.battery_dim_minutes ?? 1);
    batterySleepMinutesInput.value = String(settings.battery_sleep_minutes ?? 3);
    if (batteryCapacityMahInput) {
      batteryCapacityMahInput.value = String(settings.battery_capacity_mah ?? 1100);
    }
    vadSilenceInput.value = String(settings.vad_silence_ms);
    vadThresholdInput.value = String(settings.vad_threshold);

    strictAllowlistInput.checked = Boolean(settings.strict_allowlist_only);
    maxEpisodesPerSeriesInput.value = String(settings.max_episodes_per_series ?? 3);
    allowedChannelsInput.value = (settings.allowed_channels || []).join("\n");
    blockedKeywordsInput.value = (settings.blocked_keywords || []).join("\n");

    if (skillsLoaded) {
      activeSkillSelect.value = settings.active_skill;
    }

    slotMorningInput.value = settings.slot_morning_start || "05:00";
    slotNoonInput.value = settings.slot_noon_start || "11:00";
    slotAfternoonInput.value = settings.slot_afternoon_start || "14:00";
    slotEveningInput.value = settings.slot_evening_start || "18:00";
    slotNightInput.value = settings.slot_night_start || "20:30";

    updateTimeSlotDisplay();
  }

  async function loadSettingsOnly() {
    const settings = await apiJson("/api/parent/settings");
    applySettingsToInputs(settings);
    return settings;
  }

  async function ensureSettingsLoaded() {
    if (cachedSettings) {
      updateTimeSlotDisplay();
      return cachedSettings;
    }
    return loadSettingsOnly();
  }

  async function loadSkillsAndSettings() {
    const [skillsData, settings] = await Promise.all([
      apiJson("/api/parent/skills"),
      apiJson("/api/parent/settings"),
    ]);

    activeSkillSelect.replaceChildren();
    (skillsData.skills || []).forEach(function (sk) {
      const opt = document.createElement("option");
      opt.value = sk.id;
      opt.textContent = sk.name + " (" + sk.id + ")";
      activeSkillSelect.appendChild(opt);
    });
    skillsLoaded = true;
    applySettingsToInputs(settings);
  }

  async function saveSettingsPatch(patch, successMsg, postActions) {
    try {
      const updated = await apiJson("/api/parent/settings", jsonPostOptions(patch));
      applySettingsToInputs(updated);
      showToast(successMsg, false);
      if (typeof postActions === "function") {
        await postActions();
      }
    } catch (err) {
      showToast(err.message, true);
    }
  }

  // ---- Firmware / OTA ----

  async function loadOta() {
    const ota = await apiJson("/api/ota/latest");
    otaInfo.replaceChildren();
    if (!ota.available) {
      otaInfo.textContent = "Chưa có bản firmware nào trên máy chủ.";
      statOta.textContent = "Chưa có";
      return;
    }

    statOta.textContent = "v" + ota.version;
    const lines = [
      "Phiên bản mới nhất: v" + ota.version + " (" + formatBytes(ota.size) + ")",
      "SHA-256: " + ota.sha256,
      "Cập nhật lúc: " + ota.uploaded_at,
    ];
    if (ota.notes) {
      lines.push("Ghi chú: " + ota.notes);
    }
    lines.forEach(function (text) {
      const div = document.createElement("div");
      div.textContent = text;
      otaInfo.appendChild(div);
    });
  }

  // ---- Manual Wallet Adjust ----

  async function adjustWallet(delta) {
    try {
      await apiJson(
        "/api/parent/wallet/adjust",
        jsonPostOptions({
          delta: delta,
          note: adjustNoteInput.value.trim(),
        })
      );
      adjustNoteInput.value = "";
      showToast((delta > 0 ? "Đã cộng +" : "Đã trừ ") + delta + " cà rốt!", false);
      await loadMissionsOverview({ days: 7, includeConfig: false });
    } catch (err) {
      showToast(err.message, true);
    }
  }

  // ---- Event Listeners ----

  tabButtons.forEach(function (btn) {
    btn.addEventListener("click", function () {
      switchTab(btn.dataset.tab, true);
    });
  });

  window.addEventListener("hashchange", function () {
    const nextTab = getTabFromHash();
    if (nextTab !== activeTab) {
      switchTab(nextTab, false);
    }
  });

  document.getElementById("goto-tasks-btn").addEventListener("click", function () {
    switchTab("tasks", true);
  });

  document.getElementById("refresh-overview-btn").addEventListener("click", function () {
    loadTabData("overview").catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("refresh-tasks-btn").addEventListener("click", function () {
    loadMissionsOverview({ days: 7, includeConfig: true }).catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("btn-adjust-plus").addEventListener("click", function () {
    adjustWallet(1);
  });

  document.getElementById("btn-adjust-minus").addEventListener("click", function () {
    adjustWallet(-1);
  });

  document.getElementById("wallet-adjust-form").addEventListener("submit", function (ev) {
    ev.preventDefault();
    adjustWallet(1);
  });

  // Stories events
  document.getElementById("refresh-stories-btn").addEventListener("click", function () {
    loadStories().catch(function (err) { showToast(err.message, true); });
  });

  storySearchInput.addEventListener("input", function () {
    storiesPage = 1;
    renderStories();
  });

  storySortSelect.addEventListener("change", function () {
    storiesPage = 1;
    renderStories();
  });

  storiesPrevBtn.addEventListener("click", function () {
    if (storiesPage > 1) {
      storiesPage -= 1;
      renderStories();
    }
  });

  storiesNextBtn.addEventListener("click", function () {
    storiesPage += 1;
    renderStories();
  });

  document.getElementById("stories-settings-form").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        max_episodes_per_series: Number(maxEpisodesPerSeriesInput.value),
        strict_allowlist_only: strictAllowlistInput.checked,
        allowed_channels: parseLines(allowedChannelsInput.value),
        blocked_keywords: parseLines(blockedKeywordsInput.value),
      },
      "Đã lưu cài đặt nguồn truyện & giới hạn bộ truyện!",
      function () { return Promise.all([loadStories(), loadHealth()]); }
    );
  });

  document.getElementById("enforce-series-cap-btn").addEventListener("click", async function () {
    try {
      const res = await apiJson("/api/parent/stories/enforce-series-cap", { method: "POST" });
      if (res.removed_count > 0) {
        showToast(
          "Đã dọn " + res.removed_count + " tập vượt giới hạn (" + formatBytes(res.bytes_freed) + ").",
          false
        );
      } else {
        showToast("Không có bộ truyện nào vượt giới hạn hiện tại.", false);
      }
      await Promise.all([loadStories(), loadHealth()]);
    } catch (err) {
      showToast(err.message, true);
    }
  });

  // History events
  historyViewButtons.forEach(function (btn) {
    btn.addEventListener("click", function () {
      setHistoryView(btn.dataset.historyView);
    });
  });

  historyDaysButtons.forEach(function (btn) {
    btn.addEventListener("click", function () {
      const days = Number(btn.dataset.days) || 7;
      historyDays = days;
      historyDaysButtons.forEach(function (b) {
        b.classList.toggle("active", Number(b.dataset.days) === days);
      });
      loadHistoryMissions(days).catch(function (err) { showToast(err.message, true); });
    });
  });

  document.getElementById("refresh-history-all-btn").addEventListener("click", function () {
    loadTabData("history").catch(function (err) { showToast(err.message, true); });
  });

  // Settings per-card forms
  maxVolInput.addEventListener("input", function () {
    maxVolVal.textContent = maxVolInput.value;
  });

  document.getElementById("form-settings-listening").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        daily_listening_cap: Number(dailyListeningCapInput.value),
        preview_free_sec: Number(previewFreeSecInput.value),
        max_previews_per_turn: Number(maxPreviewsTurnInput.value),
        stars_per_carrot: Number(starsPerCarrotInput.value),
        max_daily_deduction: Number(maxDailyDeductionInput.value),
      },
      "Đã lưu quy tắc nghe truyện & cà rốt!"
    );
  });

  document.getElementById("form-settings-onboarding").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        onboarding_days: Number(onboardingDaysInput.value),
        onboarding_start_carrots: Number(onboardingStartCarrotsInput.value),
        streak_bonus_days: Number(streakBonusDaysInput.value),
        streak_bonus_carrots: Number(streakBonusCarrotsInput.value),
      },
      "Đã lưu cài đặt tuần làm quen & thưởng chuỗi!"
    );
  });

  document.getElementById("reset-onboarding-btn").addEventListener("click", async function () {
    try {
      await apiJson("/api/parent/onboarding/reset?refill=true", { method: "POST" });
      showToast("Đã đặt lại tuần làm quen!", false);
    } catch (err) {
      showToast(err.message, true);
    }
  });

  document.getElementById("form-settings-slots").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        slot_morning_start: slotMorningInput.value,
        slot_noon_start: slotNoonInput.value,
        slot_afternoon_start: slotAfternoonInput.value,
        slot_evening_start: slotEveningInput.value,
        slot_night_start: slotNightInput.value,
      },
      "Đã lưu khung giờ Bé Thỏ!"
    );
  });

  document.getElementById("form-settings-device").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        screen_rotation: Number(screenRotationSelect.value),
        max_volume: Number(maxVolInput.value),
        sleep_timer_minutes: Number(sleepTimerInput.value),
        battery_dim_minutes: Number(batteryDimMinutesInput.value),
        battery_sleep_minutes: Number(batterySleepMinutesInput.value),
        battery_capacity_mah: batteryCapacityMahInput ? Number(batteryCapacityMahInput.value) : 1100,
        parent_confirm_hold_ms: Number(parentConfirmHoldMsInput.value),
        active_skill: activeSkillSelect.value,
      },
      "Đã lưu cài đặt thiết bị & màn hình!",
      function () { return loadHealth(); }
    );
  });

  document.getElementById("form-settings-vad").addEventListener("submit", function (ev) {
    ev.preventDefault();
    saveSettingsPatch(
      {
        vad_silence_ms: Number(vadSilenceInput.value),
        vad_threshold: Number(vadThresholdInput.value),
      },
      "Đã lưu cài đặt nhận diện giọng nói (Auto-VAD)!"
    );
  });

  // Firmware / OTA events
  document.getElementById("refresh-ota-btn").addEventListener("click", function () {
    loadOta().catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("ota-form").addEventListener("submit", async function (ev) {
    ev.preventDefault();
    const fileInput = document.getElementById("ota-file");
    const versionInput = document.getElementById("ota-version");
    const notesInput = document.getElementById("ota-notes");

    if (!fileInput.files || !fileInput.files.length) {
      showToast("Vui lòng chọn file .bin trước khi tải lên.", true);
      return;
    }
    const formData = new FormData();
    formData.append("file", fileInput.files[0]);
    formData.append("version", versionInput.value.trim());
    formData.append("notes", notesInput.value.trim());

    try {
      await apiJson("/api/parent/ota/upload", {
        method: "POST",
        body: formData,
      });
      showToast("Đã cập nhật firmware OTA thành công!", false);
      fileInput.value = "";
      await Promise.all([loadOta(), loadHealth()]);
    } catch (err) {
      showToast(err.message, true);
    }
  });

  // ---- Timers ----

  // 1-second local countdown update for any running task
  setInterval(function () {
    if (activeRunSnapshot && activeCountdownEls.length > 0) {
      const elapsedSec = Math.floor((Date.now() - activeRunFetchedAtMs) / 1000);
      const rem = Math.max(0, activeRunSnapshot.remaining_sec - elapsedSec);
      const txt = "Còn lại: " + formatMmSs(rem);
      activeCountdownEls.forEach(function (el) {
        if (el.isConnected) {
          el.textContent = txt;
        }
      });
    }
  }, 1000);

  // 8-second passive polling ONLY when on Overview or Tasks tab
  setInterval(function () {
    if (!document.hidden && (activeTab === "overview" || activeTab === "tasks")) {
      loadMissionsOverview({ days: 7, includeConfig: false }).catch(function () {});
      if (activeTab === "overview") {
        loadBatteryStatus().catch(function () {});
      }
    }
  }, 8000);

  // Update time-of-day slot display every 30s
  setInterval(function () {
    if (!document.hidden && activeTab === "overview") {
      updateTimeSlotDisplay();
    }
  }, 30000);

  // ---- Initial Boot ----

  setHistoryView("daily");
  const initialTab = getTabFromHash();
  if (initialTab !== "overview") {
    loadHealth().catch(function () {});
  }
  switchTab(initialTab, false);
})();
