"use strict";

(function () {
  const toastEl = document.getElementById("toast");
  const healthPill = document.getElementById("health-pill");
  const statSkill = document.getElementById("stat-skill");
  const statStories = document.getElementById("stat-stories");
  const statModel = document.getElementById("stat-model");
  const statOta = document.getElementById("stat-ota");

  const maxVolInput = document.getElementById("max-volume");
  const maxVolVal = document.getElementById("max-volume-val");
  const sleepTimerInput = document.getElementById("sleep-timer");
  const vadSilenceInput = document.getElementById("vad-silence");
  const vadThresholdInput = document.getElementById("vad-threshold");
  const activeSkillSelect = document.getElementById("active-skill");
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
    const total = Number(sec || 0);
    const m = Math.floor(total / 60);
    const s = total % 60;
    return m + "p " + String(s).padStart(2, "0") + "s";
  }

  function parseLines(raw) {
    return raw
      .split(/\r?\n/)
      .map(function (line) { return line.trim(); })
      .filter(function (line) { return line.length > 0; });
  }

  async function apiJson(url, options) {
    const resp = await fetch(url, options);
    const data = await resp.json().catch(function () { return {}; });
    if (!resp.ok) {
      throw new Error(data.detail || "Yêu cầu thất bại (HTTP " + resp.status + ")");
    }
    return data;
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

    maxVolInput.value = String(settings.max_volume);
    maxVolVal.textContent = String(settings.max_volume);
    sleepTimerInput.value = String(settings.sleep_timer_minutes);
    vadSilenceInput.value = String(settings.vad_silence_ms);
    vadThresholdInput.value = String(settings.vad_threshold);
    strictAllowlistInput.checked = Boolean(settings.strict_allowlist_only);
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

  maxVolInput.addEventListener("input", function () {
    maxVolVal.textContent = maxVolInput.value;
  });

  document.getElementById("settings-form").addEventListener("submit", async function (ev) {
    ev.preventDefault();
    const payload = {
      max_volume: Number(maxVolInput.value),
      sleep_timer_minutes: Number(sleepTimerInput.value),
      vad_silence_ms: Number(vadSilenceInput.value),
      vad_threshold: Number(vadThresholdInput.value),
      strict_allowlist_only: strictAllowlistInput.checked,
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
      await loadHealth();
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

  Promise.all([
    loadHealth(),
    loadSkillsAndSettings(),
    loadStories(),
    loadHistory(),
    loadOta(),
  ]).catch(function (err) {
    showToast(err.message, true);
  });
})();
