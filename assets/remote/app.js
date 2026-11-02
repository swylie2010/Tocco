/*
==============================================================================
    Tocco Companion Web Client (assets/remote/app.js)
    Implements Stage 1 pairing, Stage 2 ordered transport/mix/sound-controls
    and live touch keyboard with automatic note-off/disconnect cleanup, and
    Stage 3 microphone permission + local preview + SHA-256 scratch capture
    handoff.
==============================================================================
*/
(function () {
  "use strict";

  const state = {
    sessionId: "",
    sessionToken: "",
    sequence: 0,
    projectId: "",
    songSession: 1,
    expectedRevision: 0,
    activeTrackId: "",
    tracks: [],
    heldPitches: new Set(),
    activeGestureId: "",
    arpEnabled: false,
    micStream: null,
    audioCtx: null,
    recorderNode: null,
    recordedSamples: [],
    recordedSampleRate: 44100,
    preparedWavBytes: null,
    preparedWavSha256: ""
  };

  const el = (id) => document.getElementById(id);

  function setStatus(message, isError = false) {
    const banner = el("statusBanner");
    if (!banner) return;
    banner.textContent = message;
    banner.classList.toggle("error", Boolean(isError));
  }

  function updateConnectionBadge(connected, labelText) {
    const badge = el("connBadge");
    if (!badge) return;
    badge.textContent = labelText || (connected ? "Connected" : "Unpaired");
    badge.classList.toggle("connected", Boolean(connected));
    badge.classList.toggle("disconnected", !connected);
  }

  async function postJson(path, payload) {
    const controller = new AbortController();
    const timer = setTimeout(() => controller.abort(), 4500);
    try {
      const resp = await fetch(path, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
        signal: controller.signal
      });
      return await resp.json();
    } finally {
      clearTimeout(timer);
    }
  }

  function syncCredentialsFromInputs() {
    const sid = el("sessionIdInput").value.trim();
    const tok = el("sessionTokenInput").value.trim();
    if (sid) state.sessionId = sid;
    if (tok) state.sessionToken = tok;
  }

  function applySongSnapshot(song) {
    if (!song || typeof song !== "object") return;
    state.projectId = song.project_id || "";
    state.songSession = typeof song.song_session === "number" ? song.song_session : 1;
    state.expectedRevision = typeof song.revision === "number" ? song.revision : 0;

    const revReadout = el("revReadout");
    if (revReadout) {
      const beat = typeof song.playhead_beats === "number" ? song.playhead_beats.toFixed(2) : "0.00";
      revReadout.textContent = `rev: ${state.expectedRevision} | beat: ${beat}`;
    }

    const armedReadout = el("armedReadout");
    if (armedReadout) {
      armedReadout.textContent = `Armed tracks: ${song.armed_track_count || 0}`;
    }

    el("playBtn").classList.toggle("active", Boolean(song.is_playing));
    el("recordBtn").classList.toggle("active", Boolean(song.is_recording));
    el("loopBtn").classList.toggle("active", Boolean(song.loop_active));
    el("metroBtn").classList.toggle("active", Boolean(song.metronome_enabled));
    el("countInBtn").classList.toggle("active", Boolean(song.count_in_enabled));

    if (Array.isArray(song.tracks)) {
      state.tracks = song.tracks;
      if (!state.activeTrackId && state.tracks.length > 0) {
        state.activeTrackId = state.tracks[0].id;
      }
      renderTracks();
    }
  }

  async function sendRemoteAction(action, extraFields = {}, bumpSeq = true) {
    syncCredentialsFromInputs();
    if (!state.sessionId || !state.sessionToken) {
      setStatus("Refusal: Pair and confirm a session before sending remote controls.", true);
      return null;
    }
    if (bumpSeq) {
      state.sequence += 1;
    }
    const payload = Object.assign({
      session_id: state.sessionId,
      session_token: state.sessionToken,
      sequence: state.sequence,
      project_id: state.projectId,
      song_session: state.songSession,
      expected_revision: state.expectedRevision,
      action: action
    }, extraFields);

    try {
      const res = await postJson("/api/v1/command", payload);
      if (res && res.song) {
        applySongSnapshot(res.song);
      } else if (res && res.current_song) {
        applySongSnapshot(res.current_song);
      }
      if (res && res.status === "ok") {
        updateConnectionBadge(true, "Paired (" + state.sessionId + ")");
        setStatus(res.reason || `Executed ${action} (seq ${state.sequence}).`, false);
      } else {
        const reason = (res && res.reason) ? res.reason : `Action ${action} refused.`;
        setStatus(reason, true);
      }
      return res;
    } catch (err) {
      setStatus("Network error communicating with Tocco desktop: " + err.message, true);
      return null;
    }
  }

  function renderTracks() {
    const select = el("activeTrackSelect");
    const container = el("trackStripsContainer");
    if (!select || !container) return;

    select.innerHTML = "";
    container.innerHTML = "";

    state.tracks.forEach((t) => {
      const opt = document.createElement("option");
      opt.value = t.id;
      opt.textContent = `${t.name} (${t.type})`;
      if (t.id === state.activeTrackId) opt.selected = true;
      select.appendChild(opt);

      const strip = document.createElement("div");
      strip.className = "track-strip";

      const titleDiv = document.createElement("div");
      titleDiv.innerHTML = `<strong>${t.name}</strong><div class="readout">${t.id}</div>`;

      const slidersDiv = document.createElement("div");
      slidersDiv.className = "slider-group";

      const gainLabel = document.createElement("label");
      gainLabel.textContent = `Gain (${Number(t.volume_db || 0).toFixed(1)} dB)`;
      const gainSlider = document.createElement("input");
      gainSlider.type = "range";
      gainSlider.min = "-60";
      gainSlider.max = "12";
      gainSlider.step = "0.5";
      gainSlider.value = Number(t.volume_db || 0);

      gainSlider.addEventListener("pointerdown", () => {
        state.activeGestureId = "gest_gain_" + t.id;
        sendRemoteAction("mix.gesture_begin", {
          gesture_id: state.activeGestureId,
          track_id: t.id,
          parameter: "gain_db"
        });
      });
      gainSlider.addEventListener("input", () => {
        gainLabel.firstChild.nodeValue = `Gain (${Number(gainSlider.value).toFixed(1)} dB)`;
        if (state.activeGestureId) {
          sendRemoteAction("mix.gesture_move", {
            gesture_id: state.activeGestureId,
            track_id: t.id,
            parameter: "gain_db",
            value: Number(gainSlider.value)
          });
        }
      });
      gainSlider.addEventListener("change", () => {
        if (state.activeGestureId) {
          const gid = state.activeGestureId;
          state.activeGestureId = "";
          sendRemoteAction("mix.gesture_end", {
            gesture_id: gid,
            track_id: t.id,
            parameter: "gain_db",
            value: Number(gainSlider.value)
          });
        } else {
          sendRemoteAction("mix.set_gain", { track_id: t.id, value_db: Number(gainSlider.value) });
        }
      });
      gainLabel.appendChild(gainSlider);

      const panLabel = document.createElement("label");
      panLabel.textContent = `Pan (${Number(t.pan || 0).toFixed(2)})`;
      const panSlider = document.createElement("input");
      panSlider.type = "range";
      panSlider.min = "-1";
      panSlider.max = "1";
      panSlider.step = "0.05";
      panSlider.value = Number(t.pan || 0);
      panSlider.addEventListener("change", () => {
        sendRemoteAction("mix.set_pan", { track_id: t.id, value: Number(panSlider.value) });
      });
      panLabel.appendChild(panSlider);

      slidersDiv.appendChild(gainLabel);
      slidersDiv.appendChild(panLabel);

      const btnsDiv = document.createElement("div");
      btnsDiv.className = "btn-row";

      const muteBtn = document.createElement("button");
      muteBtn.type = "button";
      muteBtn.className = "touch-btn" + (t.muted ? " active" : "");
      muteBtn.textContent = "M";
      muteBtn.addEventListener("click", () => {
        sendRemoteAction("mix.set_mute", { track_id: t.id, enabled: !t.muted });
      });

      const soloBtn = document.createElement("button");
      soloBtn.type = "button";
      soloBtn.className = "touch-btn" + (t.soloed ? " active" : "");
      soloBtn.textContent = "S";
      soloBtn.addEventListener("click", () => {
        sendRemoteAction("mix.set_solo", { track_id: t.id, enabled: !t.soloed });
      });

      const armBtn = document.createElement("button");
      armBtn.type = "button";
      armBtn.className = "touch-btn record" + (t.armed ? " active" : "");
      armBtn.textContent = "ARM";
      armBtn.addEventListener("click", () => {
        sendRemoteAction("mix.set_arm", { track_id: t.id, enabled: !t.armed });
      });

      btnsDiv.appendChild(muteBtn);
      btnsDiv.appendChild(soloBtn);
      btnsDiv.appendChild(armBtn);

      strip.appendChild(titleDiv);
      strip.appendChild(slidersDiv);
      strip.appendChild(btnsDiv);
      container.appendChild(strip);
    });
  }

  function buildKeyboard() {
    const strip = el("keyboardStrip");
    if (!strip) return;
    const notes = [
      { pitch: 60, name: "C4", sharp: false },
      { pitch: 61, name: "C#4", sharp: true },
      { pitch: 62, name: "D4", sharp: false },
      { pitch: 63, name: "D#4", sharp: true },
      { pitch: 64, name: "E4", sharp: false },
      { pitch: 65, name: "F4", sharp: false },
      { pitch: 67, name: "G4", sharp: false },
      { pitch: 69, name: "A4", sharp: false }
    ];
    strip.innerHTML = "";
    notes.forEach((n) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.className = "key-pad" + (n.sharp ? " sharp" : "");
      btn.dataset.pitch = String(n.pitch);
      btn.innerHTML = `<span>${n.name}</span><span class="readout">${n.pitch}</span>`;

      const releaseNote = () => {
        if (!state.heldPitches.has(n.pitch)) return;
        state.heldPitches.delete(n.pitch);
        btn.classList.remove("held");
        sendRemoteAction("performance.note_off", {
          track_id: state.activeTrackId,
          pitch: n.pitch
        });
      };

      btn.addEventListener("pointerdown", (ev) => {
        ev.preventDefault();
        if (btn.setPointerCapture) {
          try { btn.setPointerCapture(ev.pointerId); } catch (_) {}
        }
        state.heldPitches.add(n.pitch);
        btn.classList.add("held");
        sendRemoteAction("performance.note_on", {
          track_id: state.activeTrackId,
          pitch: n.pitch,
          velocity: 0.85
        });
      });
      btn.addEventListener("pointerup", releaseNote);
      btn.addEventListener("pointercancel", releaseNote);
      btn.addEventListener("lostpointercapture", releaseNote);
      strip.appendChild(btn);
    });
  }

  function setupXyPad() {
    const pad = el("xyPad");
    const puck = el("xyPuck");
    if (!pad || !puck) return;
    let dragging = false;

    const updateFromEvent = (ev, commit) => {
      const rect = pad.getBoundingClientRect();
      const x = Math.max(0, Math.min(1, (ev.clientX - rect.left) / Math.max(1, rect.width)));
      const y = Math.max(0, Math.min(1, 1.0 - (ev.clientY - rect.top) / Math.max(1, rect.height)));
      puck.style.left = `${(x * 100).toFixed(1)}%`;
      puck.style.top = `${((1.0 - y) * 100).toFixed(1)}%`;
      el("scBrightness").value = x.toFixed(2);
      el("scResonance").value = y.toFixed(2);
      if (commit && state.activeTrackId) {
        sendRemoteAction("sound.set_xy", {
          track_id: state.activeTrackId,
          x: Number(x.toFixed(3)),
          y: Number(y.toFixed(3))
        });
      }
    };

    pad.addEventListener("pointerdown", (ev) => {
      dragging = true;
      updateFromEvent(ev, false);
    });
    pad.addEventListener("pointermove", (ev) => {
      if (!dragging) return;
      updateFromEvent(ev, false);
    });
    const endDrag = (ev) => {
      if (!dragging) return;
      dragging = false;
      updateFromEvent(ev, true);
    };
    pad.addEventListener("pointerup", endDrag);
    pad.addEventListener("pointercancel", () => { dragging = false; });
  }

  function releaseAllHeldStateOnDisconnect(reason) {
    state.heldPitches.clear();
    document.querySelectorAll(".key-pad.held").forEach((k) => k.classList.remove("held"));
    syncCredentialsFromInputs();
    if (!state.sessionId) return;
    const payload = JSON.stringify({
      session_id: state.sessionId,
      session_token: state.sessionToken,
      reason: reason || "client_disconnect"
    });
    if (navigator.sendBeacon) {
      navigator.sendBeacon("/api/v1/disconnect", payload);
    } else {
      postJson("/api/v1/disconnect", JSON.parse(payload)).catch(() => {});
    }
  }

  // --- Stage 3: PCM WAV Encoder & SHA-256 Helper ---
  function encodeMonoPcm16Wav(samples, sampleRate) {
    const numSamples = samples.length;
    const buffer = new ArrayBuffer(44 + numSamples * 2);
    const view = new DataView(buffer);
    const writeAscii = (offset, str) => {
      for (let i = 0; i < str.length; ++i) view.setUint8(offset + i, str.charCodeAt(i));
    };
    writeAscii(0, "RIFF");
    view.setUint32(4, 36 + numSamples * 2, true);
    writeAscii(8, "WAVE");
    writeAscii(12, "fmt ");
    view.setUint32(16, 16, true);
    view.setUint16(20, 1, true); // PCM
    view.setUint16(22, 1, true); // Mono
    view.setUint32(24, sampleRate, true);
    view.setUint32(28, sampleRate * 2, true);
    view.setUint16(32, 2, true);
    view.setUint16(34, 16, true);
    writeAscii(36, "data");
    view.setUint32(40, numSamples * 2, true);
    let offset = 44;
    for (let i = 0; i < numSamples; ++i) {
      const s = Math.max(-1, Math.min(1, samples[i]));
      view.setInt16(offset, s < 0 ? s * 0x8000 : s * 0x7fff, true);
      offset += 2;
    }
    return new Uint8Array(buffer);
  }

  async function computeSha256Hex(uint8Bytes) {
    if (window.crypto && window.crypto.subtle) {
      const digest = await window.crypto.subtle.digest("SHA-256", uint8Bytes);
      return Array.from(new Uint8Array(digest))
        .map((b) => b.toString(16).padStart(2, "0"))
        .join("");
    }
    return "";
  }

  function bytesToBase64(bytes) {
    let binary = "";
    const chunk = 0x8000;
    for (let i = 0; i < bytes.length; i += chunk) {
      binary += String.fromCharCode.apply(null, bytes.subarray(i, i + chunk));
    }
    return btoa(binary);
  }

  async function setPreparedWav(wavBytes, label) {
    state.preparedWavBytes = wavBytes;
    state.preparedWavSha256 = await computeSha256Hex(wavBytes);
    const blob = new Blob([wavBytes], { type: "audio/wav" });
    const audioEl = el("scratchAudioPreview");
    if (audioEl) {
      audioEl.src = URL.createObjectURL(blob);
      audioEl.style.display = "block";
    }
    el("scratchPreviewInfo").textContent =
      `Prepared: ${label} (${wavBytes.length} bytes${state.preparedWavSha256 ? ", sha256=" + state.preparedWavSha256.slice(0, 12) + "..." : ""})`;
    el("sendScratchBtn").disabled = false;
  }

  // After a pairing request, ask once a second (for up to 5 minutes) whether the
  // desktop confirmed; the desktop then hands this device its token, so nobody
  // has to copy the token across by hand.
  // The desktop releases a silent companion's held notes after 5 s (in case it
  // dropped off Wi-Fi mid-note), so a paired page says "still here" every 2 s.
  // No sequence number: it is not an action, so it cannot reorder real ones.
  function startQuietHeartbeat(sessionId) {
    const timer = setInterval(() => {
      if (state.sessionId !== sessionId || !state.sessionToken) {
        clearInterval(timer);
        return;
      }
      postJson("/api/v1/command", {
        session_id: state.sessionId,
        session_token: state.sessionToken,
        action: "session.heartbeat"
      }).catch(() => {});
    }, 2000);
  }

  async function waitForDesktopConfirmation(sessionId, pollSecret) {
    const giveUpAt = Date.now() + 5 * 60 * 1000;
    while (Date.now() < giveUpAt && state.sessionId === sessionId) {
      await new Promise((resolve) => setTimeout(resolve, 1000));
      let res = null;
      try {
        res = await postJson("/api/v1/pair/poll", { session_id: sessionId, poll_secret: pollSecret });
      } catch (err) {
        continue; // a dropped request on Wi-Fi: ask again
      }
      if (res && res.status === "ok" && res.session_token) {
        state.sessionToken = res.session_token;
        el("sessionTokenInput").value = res.session_token;
        updateConnectionBadge(true, "Paired (" + sessionId + ")");
        setStatus(res.reason || "Paired.", false);
        sendRemoteAction("session.heartbeat", {});
        startQuietHeartbeat(sessionId);
        return;
      }
      if (res && res.status !== "pending_confirmation") {
        updateConnectionBadge(false, "Unpaired");
        setStatus((res && res.reason) || "Pairing was not confirmed.", true);
        return;
      }
    }
  }

  function wireEvents() {
    el("requestPairBtn").addEventListener("click", async () => {
      const invId = el("invIdInput").value.trim();
      const code = el("pairCodeInput").value.trim();
      const secret = el("invSecretInput").value.trim();
      const label = el("clientLabelInput").value.trim() || "Companion";
      try {
        const res = await postJson("/api/v1/pair/request", {
          invitation_id: invId,
          pairing_code: code,
          invitation_secret: secret,
          client_label: label,
          platform: navigator.userAgent || "companion_web"
        });
        if (res && res.session_id) {
          state.sessionId = res.session_id;
          el("sessionIdInput").value = res.session_id;
          updateConnectionBadge(false, "Pending Desktop Confirmation");
          setStatus(res.reason || "Pairing requested; confirm on the Tocco desktop window.", false);
          if (res.poll_secret) waitForDesktopConfirmation(res.session_id, res.poll_secret);
        } else {
          setStatus((res && res.reason) || "Pairing request refused.", true);
        }
      } catch (err) {
        setStatus("Pairing request failed: " + err.message, true);
      }
    });

    el("syncStateBtn").addEventListener("click", () => {
      sendRemoteAction("session.heartbeat", {});
    });

    el("disconnectBtn").addEventListener("click", async () => {
      syncCredentialsFromInputs();
      if (!state.sessionId) return;
      const res = await postJson("/api/v1/disconnect", {
        session_id: state.sessionId,
        session_token: state.sessionToken,
        reason: "user_disconnect"
      });
      state.heldPitches.clear();
      updateConnectionBadge(false, "Disconnected");
      setStatus((res && res.reason) || "Disconnected.", false);
    });

    // Prominent STOP / PANIC button
    el("prominentStopBtn").addEventListener("click", async () => {
      state.heldPitches.clear();
      document.querySelectorAll(".key-pad.held").forEach((k) => k.classList.remove("held"));
      await sendRemoteAction("performance.all_notes_off", {});
      await sendRemoteAction("transport.stop", {});
    });

    el("playBtn").addEventListener("click", () => sendRemoteAction("transport.play"));
    el("stopBtn").addEventListener("click", () => sendRemoteAction("transport.stop"));
    el("recordBtn").addEventListener("click", () => sendRemoteAction("transport.record"));
    el("loopBtn").addEventListener("click", () => {
      const currentlyActive = el("loopBtn").classList.contains("active");
      sendRemoteAction("transport.set_loop", { enabled: !currentlyActive });
    });
    el("metroBtn").addEventListener("click", () => {
      const currentlyActive = el("metroBtn").classList.contains("active");
      sendRemoteAction("transport.set_metronome", { enabled: !currentlyActive });
    });
    el("countInBtn").addEventListener("click", () => {
      const currentlyActive = el("countInBtn").classList.contains("active");
      sendRemoteAction("transport.set_count_in", { enabled: !currentlyActive });
    });
    el("seekBtn").addEventListener("click", () => {
      const beatVal = Number(el("seekBeatInput").value);
      sendRemoteAction("transport.seek", { beat: beatVal });
    });
    el("rewindBtn").addEventListener("click", () => {
      el("seekBeatInput").value = "0";
      sendRemoteAction("transport.seek", { beat: 0 });
    });

    el("activeTrackSelect").addEventListener("change", (ev) => {
      state.activeTrackId = ev.target.value;
    });

    ["Brightness", "Resonance", "Attack", "Release"].forEach((name) => {
      const slider = el("sc" + name);
      if (!slider) return;
      slider.addEventListener("change", () => {
        if (!state.activeTrackId) return;
        sendRemoteAction("sound.set_controls", {
          track_id: state.activeTrackId,
          brightness: Number(el("scBrightness").value),
          resonance: Number(el("scResonance").value),
          attack: Number(el("scAttack").value),
          release: Number(el("scRelease").value)
        });
      });
    });

    el("arpToggleBtn").addEventListener("click", () => {
      if (!state.activeTrackId) return;
      state.arpEnabled = !state.arpEnabled;
      el("arpToggleBtn").textContent = "Arpeggiator: " + (state.arpEnabled ? "ON" : "OFF");
      el("arpToggleBtn").classList.toggle("active", state.arpEnabled);
      sendRemoteAction("sound.set_arpeggiator", {
        track_id: state.activeTrackId,
        enabled: state.arpEnabled
      });
    });

    el("allNotesOffBtn").addEventListener("click", () => {
      state.heldPitches.clear();
      document.querySelectorAll(".key-pad.held").forEach((k) => k.classList.remove("held"));
      sendRemoteAction("performance.all_notes_off", { track_id: state.activeTrackId });
    });

    // Stage 3: Explicit microphone permission & capture
    el("reqMicBtn").addEventListener("click", async () => {
      const badge = el("micPermBadge");
      if (!navigator.mediaDevices || !navigator.mediaDevices.getUserMedia) {
        badge.textContent = "Mic: Secure HTTPS or Native Input Needed";
        setStatus(
          "Browser getUserMedia requires HTTPS or localhost. Use 'Native Mic / File' or 'Prepare Test Tone WAV' on plain LAN HTTP.",
          true
        );
        return;
      }
      try {
        state.micStream = await navigator.mediaDevices.getUserMedia({ audio: true });
        badge.textContent = "Mic: Permission Granted";
        badge.classList.add("connected");
        setStatus("Microphone permission granted. Ready to record scratch idea.", false);
      } catch (err) {
        badge.textContent = "Mic: Denied / Unavailable";
        badge.classList.add("disconnected");
        setStatus("Refusal: Microphone permission was denied or no input device is available (" + err.message + ").", true);
      }
    });

    el("startRecScratchBtn").addEventListener("click", () => {
      if (!state.micStream) {
        setStatus("Refusal: Request and grant microphone permission before recording.", true);
        return;
      }
      const AudioContextCtor = window.AudioContext || window.webkitAudioContext;
      state.audioCtx = new AudioContextCtor();
      state.recordedSampleRate = state.audioCtx.sampleRate || 44100;
      state.recordedSamples = [];
      const source = state.audioCtx.createMediaStreamSource(state.micStream);
      const proc = state.audioCtx.createScriptProcessor(4096, 1, 1);
      proc.onaudioprocess = (e) => {
        const input = e.inputBuffer.getChannelData(0);
        for (let i = 0; i < input.length; ++i) {
          state.recordedSamples.push(input[i]);
        }
      };
      source.connect(proc);
      proc.connect(state.audioCtx.destination);
      state.recorderNode = { source, proc };
      setStatus("Recording scratch audio... Press 'Stop Capture' when finished.", false);
    });

    el("stopRecScratchBtn").addEventListener("click", async () => {
      if (!state.recorderNode) {
        setStatus("No active microphone recording to stop.", true);
        return;
      }
      state.recorderNode.proc.disconnect();
      state.recorderNode.source.disconnect();
      state.recorderNode = null;
      if (state.audioCtx) {
        state.audioCtx.close().catch(() => {});
        state.audioCtx = null;
      }
      const wavBytes = encodeMonoPcm16Wav(state.recordedSamples, state.recordedSampleRate);
      await setPreparedWav(wavBytes, `${(state.recordedSamples.length / state.recordedSampleRate).toFixed(2)}s mic capture`);
      setStatus("Scratch capture ready for local preview. Press 'Send Scratch Idea' to transfer.", false);
    });

    el("synthTestToneBtn").addEventListener("click", async () => {
      const sr = 22050;
      const seconds = 0.5;
      const samples = new Float32Array(Math.floor(sr * seconds));
      for (let i = 0; i < samples.length; ++i) {
        samples[i] = 0.35 * Math.sin((2.0 * Math.PI * 440.0 * i) / sr);
      }
      const wavBytes = encodeMonoPcm16Wav(samples, sr);
      await setPreparedWav(wavBytes, "0.50s 440 Hz reference idea");
      setStatus("Prepared 0.50s 440 Hz reference WAV for local preview and handoff.", false);
    });

    el("nativeAudioInput").addEventListener("change", async (ev) => {
      const file = ev.target.files && ev.target.files[0];
      if (!file) return;
      const buf = await file.arrayBuffer();
      await setPreparedWav(new Uint8Array(buf), file.name);
      setStatus("Loaded audio file '" + file.name + "' for preview and handoff.", false);
    });

    el("sendScratchBtn").addEventListener("click", async () => {
      if (!state.preparedWavBytes) {
        setStatus("Refusal: Record or prepare a scratch WAV before sending.", true);
        return;
      }
      const b64 = bytesToBase64(state.preparedWavBytes);
      await sendRemoteAction("scratch.upload", {
        title: el("scratchTitleInput").value.trim() || "Scratch Idea",
        user_notes: el("scratchNotesInput").value.trim(),
        musical_intention: el("scratchIntentionInput").value.trim(),
        wav_base64: b64,
        sha256: state.preparedWavSha256
      });
    });

    window.addEventListener("pagehide", () => releaseAllHeldStateOnDisconnect("pagehide"));
    document.addEventListener("visibilitychange", () => {
      if (document.visibilityState === "hidden") {
        releaseAllHeldStateOnDisconnect("visibility_hidden");
      }
    });
  }

  document.addEventListener("DOMContentLoaded", () => {
    buildKeyboard();
    setupXyPad();
    wireEvents();
  });
})();
