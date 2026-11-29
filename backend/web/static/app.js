"use strict";

(function () {
  const toastEl = document.getElementById("toast");
  const healthPill = document.getElementById("health-pill");
  const statSkill = document.getElementById("stat-skill");
  const statStories = document.getElementById("stat-stories");
  const statModel = document.getElementById("stat-model");
  const statOta = document.getElementById("stat-ota");

  // Mission / Wallet DOM refs
  const onboardingBanner = document.getElementById("onboarding-banner");
  const walletCarrots = document.getElementById("wallet-carrots");
  const walletStars = document.getElementById("wallet-stars");
  const walletTurns = document.getElementById("wallet-turns");
  const walletDeducted = document.getElementById("wallet-deducted");
  const adjustNoteInput = document.getElementById("wallet-adjust-note");
  const pendingCountBadge = document.getElementById("pending-count-badge");
  const activeRunBox = document.getElementById("active-run-box");
  const pendingRunsList = document.getElementById("pending-runs-list");
  const taskLaunchGrid = document.getElementById("task-launch-grid");
  const dailySummaryList = document.getElementById("daily-summary-list");
  const ledgerList = document.getElementById("ledger-list");
  const taskConfigList = document.getElementById("task-config-list");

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
  const vadSilenceInput = document.getElementById("vad-silence");
  const vadThresholdInput = document.getElementById("vad-threshold");
  const activeSkillSelect = document.getElementById("active-skill");
  const maxEpisodesPerSeriesInput = document.getElementById("max-episodes-per-series");
  const strictAllowlistInput = document.getElementById("strict-allowlist");
  const allowedChannelsInput = document.getElementById("allowed-channels");
  const blockedKeywordsInput = document.getElementById("blocked-keywords");
  const slotMorningInput = document.getElementById("slot-morning");
  const slotNoonInput = document.getElementById("slot-noon");
  const slotAfternoonInput = document.getElementById("slot-afternoon");
  const slotEveningInput = document.getElementById("slot-evening");
  const slotNightInput = document.getElementById("slot-night");

  const storiesList = document.getElementById("stories-list");
  const historyList = document.getElementById("history-list");
  const otaInfo = document.getElementById("ota-info");

  let toastTimer = null;
  let activeRunSnapshot = null;
  let activeRunFetchedAtMs = 0;
  let activeCountdownEl = null;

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

  async function apiJson(url, options) {
    const resp = await fetch(url, options);
    const data = await resp.json().catch(function () { return {}; });
    if (!resp.ok) {
      throw new Error(data.detail || "Yêu cầu thất bại (HTTP " + resp.status + ")");
    }
    return data;
  }

  function renderWallet(wallet) {
    walletCarrots.textContent = String(wallet.carrots) + " củ";
    walletStars.textContent = String(wallet.stars) + " / " + String(wallet.stars_per_carrot);
    walletTurns.textContent = String(wallet.turns_used_today) + " / " + String(wallet.daily_listening_cap);
    walletDeducted.textContent = String(wallet.carrots_deducted_today) + " / " + String(wallet.max_daily_deduction);

    if (wallet.onboarding_active) {
      onboardingBanner.textContent =
        "Tuần làm quen đang bật (còn " +
        wallet.onboarding_days_left +
        " ngày • chỉ cộng, không trừ cà rốt)";
    } else if (!wallet.can_listen && wallet.listening_blocked_reason === "daily_cap") {
      onboardingBanner.textContent = "Bé đã nghe đủ giới hạn lượt hôm nay — ngày mai nghe tiếp nhé!";
    } else if (!wallet.can_listen && wallet.listening_blocked_reason === "no_carrots") {
      onboardingBanner.textContent = "Bé đang hết cà rốt — làm nhiệm vụ để có thêm lượt nghe truyện!";
    } else {
      onboardingBanner.textContent = "Chế độ thường • Ví không xuống dưới 0 • Trừ tối đa " + wallet.max_daily_deduction + " cà rốt/ngày";
    }
  }

  function renderActiveAndPending(overview) {
    activeRunBox.replaceChildren();
    pendingRunsList.replaceChildren();
    activeCountdownEl = null;
    activeRunSnapshot = overview.active_run || null;
    activeRunFetchedAtMs = Date.now();

    if (overview.active_run) {
      const run = overview.active_run;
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
      activeCountdownEl = timer;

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
      finBtn.className = "btn btn-primary";
      finBtn.textContent = "Báo xong sớm (chờ duyệt)";
      finBtn.addEventListener("click", async function () {
        try {
          await apiJson("/api/parent/tasks/" + run.id + "/finish", { method: "POST" });
          showToast("Đã chuyển nhiệm vụ sang chờ duyệt.", false);
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      const cancelBtn = document.createElement("button");
      cancelBtn.type = "button";
      cancelBtn.className = "btn btn-secondary";
      cancelBtn.textContent = "Hủy nhiệm vụ";
      cancelBtn.addEventListener("click", async function () {
        try {
          await apiJson("/api/parent/tasks/" + run.id + "/approve", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ outcome: "cancel", note: "Hủy từ web" }),
          });
          showToast("Đã hủy nhiệm vụ đang chạy.", false);
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      controls.appendChild(finBtn);
      controls.appendChild(cancelBtn);

      card.appendChild(top);
      card.appendChild(controls);
      activeRunBox.appendChild(card);
    }

    const pending = overview.pending_runs || [];
    if (pending.length > 0) {
      pendingCountBadge.textContent = String(pending.length) + " chờ duyệt";
      pendingCountBadge.classList.remove("hidden");
    } else {
      pendingCountBadge.classList.add("hidden");
    }

    pending.forEach(function (run) {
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
      goodBtn.className = "btn btn-safe";
      goodBtn.textContent = "Tốt (+" + run.reward_carrots + ")";
      goodBtn.addEventListener("click", async function () {
        try {
          const res = await apiJson("/api/parent/tasks/" + run.id + "/approve", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ outcome: "good", note: noteInput.value.trim() }),
          });
          const bonusTxt = res.run.streak_bonus > 0 ? " (gồm thưởng chuỗi!)" : "";
          showToast("Đã duyệt Tốt! +" + res.run.carrots_delta + " cà rốt" + bonusTxt, false);
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      const badBtn = document.createElement("button");
      badBtn.type = "button";
      badBtn.className = "btn btn-danger";
      badBtn.textContent =
        overview.wallet.onboarding_active || run.penalty_carrots === 0
          ? "Chưa tốt (0)"
          : "Chưa tốt (-" + run.penalty_carrots + ")";
      badBtn.addEventListener("click", async function () {
        try {
          const res = await apiJson("/api/parent/tasks/" + run.id + "/approve", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ outcome: "bad", note: noteInput.value.trim() }),
          });
          showToast(
            "Đã duyệt Chưa tốt (" + res.run.carrots_delta + " cà rốt). Bé Thỏ sẽ động viên bé!",
            false
          );
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      const cancelBtn = document.createElement("button");
      cancelBtn.type = "button";
      cancelBtn.className = "btn btn-secondary";
      cancelBtn.textContent = "Bỏ qua";
      cancelBtn.addEventListener("click", async function () {
        try {
          await apiJson("/api/parent/tasks/" + run.id + "/approve", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ outcome: "cancel", note: noteInput.value.trim() }),
          });
          showToast("Đã bỏ qua lượt nhiệm vụ chờ duyệt.", false);
          await loadMissionsOverview();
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
      pendingRunsList.appendChild(card);
    });
  }

  function renderTaskLaunchers(overview) {
    taskLaunchGrid.replaceChildren();
    const tasks = overview.tasks || [];
    const hasRunning = Boolean(overview.active_run);

    tasks.forEach(function (task) {
      if (!task.enabled) return;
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
        ? "Theo giờ ngủ đêm (" + (slotNightInput.value || "20:30") + ")"
        : task.duration_min + " phút";
      meta.textContent =
        durTxt + " • +" + task.reward_carrots + " / -" + task.penalty_carrots + " cà rốt";

      const tip = document.createElement("div");
      tip.className = "item-meta";
      tip.textContent = task.tip ? "Gợi ý: " + task.tip : "";

      const startBtn = document.createElement("button");
      startBtn.type = "button";
      startBtn.className = "btn btn-primary";
      startBtn.textContent = "Bắt đầu";
      startBtn.disabled = hasRunning;
      startBtn.addEventListener("click", async function () {
        try {
          await apiJson("/api/parent/tasks/start", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ task_id: task.id }),
          });
          showToast("Đã bắt đầu nhiệm vụ: " + task.name + " trên máy Bé Thỏ!", false);
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      card.appendChild(head);
      card.appendChild(meta);
      if (task.tip) card.appendChild(tip);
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
          await apiJson("/api/parent/tasks/" + encodeURIComponent(task.id), {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({
              name: fName.inp.value.trim(),
              duration_min: Number(fDur.inp.value),
              reward_carrots: Number(fRew.inp.value),
              penalty_carrots: Number(fPen.inp.value),
              use_night_slot: nightCb.checked,
              enabled: enCb.checked,
              tip: fTip.inp.value.trim(),
            }),
          });
          showToast("Đã lưu nhiệm vụ: " + fName.inp.value.trim(), false);
          await loadMissionsOverview();
        } catch (err) {
          showToast(err.message, true);
        }
      });

      row.appendChild(form);
      taskConfigList.appendChild(row);
    });
  }

  function renderDailyAndLedger(overview) {
    dailySummaryList.replaceChildren();
    (overview.daily_summaries || []).forEach(function (d) {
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

    ledgerList.replaceChildren();
    const ledger = overview.recent_ledger || [];
    if (!ledger.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có biến động ví cà rốt nào.";
      ledgerList.appendChild(empty);
      return;
    }

    ledger.slice(0, 20).forEach(function (entry) {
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

  let taskConfigRenderedOnce = false;

  async function loadMissionsOverview(forceConfigRefresh) {
    const overview = await apiJson("/api/parent/missions/overview?days=7");
    renderWallet(overview.wallet);
    renderActiveAndPending(overview);
    renderTaskLaunchers(overview);
    renderDailyAndLedger(overview);
    if (!taskConfigRenderedOnce || forceConfigRefresh) {
      renderTaskConfig(overview.tasks);
      taskConfigRenderedOnce = true;
    }
  }

  async function loadHealth() {
    try {
      const data = await apiJson("/api/health");
      healthPill.textContent = "Đang chạy • v" + data.version;
      statSkill.textContent = data.active_skill;
      statStories.textContent = String(data.cached_stories);
      statModel.textContent = data.model;
      statOta.textContent = data.ota_version || "Chưa có";
    } catch (_err) {
      healthPill.textContent = "Mất kết nối";
    }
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
    vadSilenceInput.value = String(settings.vad_silence_ms);
    vadThresholdInput.value = String(settings.vad_threshold);
    strictAllowlistInput.checked = Boolean(settings.strict_allowlist_only);
    maxEpisodesPerSeriesInput.value = String(settings.max_episodes_per_series ?? 3);
    activeSkillSelect.value = settings.active_skill;
    allowedChannelsInput.value = (settings.allowed_channels || []).join("\n");
    blockedKeywordsInput.value = (settings.blocked_keywords || []).join("\n");
    slotMorningInput.value = settings.slot_morning_start || "05:00";
    slotNoonInput.value = settings.slot_noon_start || "11:00";
    slotAfternoonInput.value = settings.slot_afternoon_start || "14:00";
    slotEveningInput.value = settings.slot_evening_start || "18:00";
    slotNightInput.value = settings.slot_night_start || "20:30";
  }

  async function loadStories() {
    const stories = await apiJson("/api/parent/stories");
    storiesList.replaceChildren();
    statStories.textContent = String(stories.length);

    if (!stories.length) {
      const empty = document.createElement("p");
      empty.className = "empty-note";
      empty.textContent = "Chưa có truyện nào được lưu trong kho máy chủ.";
      storiesList.appendChild(empty);
      return;
    }

    stories.forEach(function (story) {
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

      const delBtn = document.createElement("button");
      delBtn.type = "button";
      delBtn.className = "btn btn-danger";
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

      top.appendChild(infoWrap);
      top.appendChild(delBtn);

      const audio = document.createElement("audio");
      audio.controls = true;
      audio.preload = "none";
      audio.src = story.audio_url;

      row.appendChild(top);
      row.appendChild(audio);
      storiesList.appendChild(row);
    });
  }

  async function loadHistory() {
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

  async function loadOta() {
    const ota = await apiJson("/api/ota/latest");
    otaInfo.replaceChildren();
    if (!ota.available) {
      otaInfo.textContent = "Chưa có bản firmware nào trên máy chủ.";
      statOta.textContent = "Chưa có";
      return;
    }

    statOta.textContent = ota.version;
    const lines = [
      "Phiên bản mới nhất: " + ota.version + " (" + formatBytes(ota.size) + ")",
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

  async function adjustWallet(delta) {
    try {
      await apiJson("/api/parent/wallet/adjust", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({
          delta: delta,
          note: adjustNoteInput.value.trim(),
        }),
      });
      adjustNoteInput.value = "";
      showToast((delta > 0 ? "Đã cộng +" : "Đã trừ ") + delta + " cà rốt!", false);
      await loadMissionsOverview();
    } catch (err) {
      showToast(err.message, true);
    }
  }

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

  document.getElementById("refresh-missions-btn").addEventListener("click", function () {
    loadMissionsOverview(true).catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("refresh-missions-history-btn").addEventListener("click", function () {
    loadMissionsOverview(false).catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("reset-onboarding-btn").addEventListener("click", async function () {
    try {
      await apiJson("/api/parent/onboarding/reset?refill=true", { method: "POST" });
      showToast("Đã đặt lại tuần làm quen 7 ngày!", false);
      await loadMissionsOverview(false);
    } catch (err) {
      showToast(err.message, true);
    }
  });

  maxVolInput.addEventListener("input", function () {
    maxVolVal.textContent = maxVolInput.value;
  });

  document.getElementById("settings-form").addEventListener("submit", async function (ev) {
    ev.preventDefault();
    const payload = {
      preview_free_sec: Number(previewFreeSecInput.value),
      max_previews_per_turn: Number(maxPreviewsTurnInput.value),
      stars_per_carrot: Number(starsPerCarrotInput.value),
      daily_listening_cap: Number(dailyListeningCapInput.value),
      max_daily_deduction: Number(maxDailyDeductionInput.value),
      onboarding_days: Number(onboardingDaysInput.value),
      onboarding_start_carrots: Number(onboardingStartCarrotsInput.value),
      streak_bonus_days: Number(streakBonusDaysInput.value),
      streak_bonus_carrots: Number(streakBonusCarrotsInput.value),
      parent_confirm_hold_ms: Number(parentConfirmHoldMsInput.value),
      screen_rotation: Number(screenRotationSelect.value),
      max_volume: Number(maxVolInput.value),
      sleep_timer_minutes: Number(sleepTimerInput.value),
      vad_silence_ms: Number(vadSilenceInput.value),
      vad_threshold: Number(vadThresholdInput.value),
      strict_allowlist_only: strictAllowlistInput.checked,
      max_episodes_per_series: Number(maxEpisodesPerSeriesInput.value),
      active_skill: activeSkillSelect.value,
      allowed_channels: parseLines(allowedChannelsInput.value),
      blocked_keywords: parseLines(blockedKeywordsInput.value),
      slot_morning_start: slotMorningInput.value,
      slot_noon_start: slotNoonInput.value,
      slot_afternoon_start: slotAfternoonInput.value,
      slot_evening_start: slotEveningInput.value,
      slot_night_start: slotNightInput.value,
    };
    try {
      await apiJson("/api/parent/settings", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
      });
      showToast("Đã lưu cài đặt phụ huynh thành công!", false);
      await Promise.all([loadHealth(), loadMissionsOverview(false), loadStories()]);
    } catch (err) {
      showToast(err.message, true);
    }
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

  document.getElementById("refresh-stories-btn").addEventListener("click", function () {
    loadStories().catch(function (err) { showToast(err.message, true); });
  });

  document.getElementById("refresh-history-btn").addEventListener("click", function () {
    loadHistory().catch(function (err) { showToast(err.message, true); });
  });

  // Live 1-second local countdown update & 8-second passive polling for device events
  setInterval(function () {
    if (activeRunSnapshot && activeCountdownEl) {
      const elapsedSec = Math.floor((Date.now() - activeRunFetchedAtMs) / 1000);
      const rem = Math.max(0, activeRunSnapshot.remaining_sec - elapsedSec);
      activeCountdownEl.textContent = "Còn lại: " + formatMmSs(rem);
    }
  }, 1000);

  setInterval(function () {
    if (!document.hidden) {
      loadMissionsOverview(false).catch(function () {});
    }
  }, 8000);

  Promise.all([
    loadHealth(),
    loadSkillsAndSettings(),
    loadMissionsOverview(true),
    loadStories(),
    loadHistory(),
    loadOta(),
  ]).catch(function (err) {
    showToast(err.message, true);
  });
})();
