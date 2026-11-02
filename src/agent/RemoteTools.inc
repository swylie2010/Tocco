// F79 shared paired remote control, scratch capture, and portable archive handoff tools.
mRegistry.push_back({"remote_status",
    "Read-only snapshot of Remote & Companion state: whether remote control is enabled (disabled by default), "
    "active/pending/revoked sessions, active pairing invitations, staged scratch captures, and staged archive handoffs.",
    false, makeSchema({}),
    [](const juce::var&, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string&) {
        RemoteService::instance().bindContext(&p, &e, &stack);
        const auto snap = RemoteService::instance().getStatusSnapshot(p, e, stack);
        stack.setLastResultMessage(juce::JSON::toString(snap, true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_set_enabled",
    "Enable or disable paired companion remote control. Starts disabled by default; disabling immediately revokes and "
    "releases any held remote MIDI notes or incomplete mix/patch gestures without stopping desktop playback.",
    false,
    makeSchema({
        {"enabled", makeProp("boolean", "True to enable remote control, false to disable.")},
        {"start_endpoint", makeProp("boolean", "Optional: start or stop the local/LAN HTTP companion endpoint.")},
        {"port", makeProp("integer", "Optional TCP port (1024-65535, or 0 for ephemeral). Default 0.")},
        {"bind_address", makeProp("string", "Optional bind address ('127.0.0.1' or '0.0.0.0'). Default '127.0.0.1'.")}
    }, {"enabled"}),
    [](const juce::var& a, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string&) {
        if (!a["enabled"].isBool()) {
            stack.setLastErrorMsg("Refusal: 'enabled' must be a boolean.");
            return false;
        }
        auto& svc = RemoteService::instance();
        svc.bindContext(&p, &e, &stack);
        const bool en = static_cast<bool>(a["enabled"]);
        svc.setEnabled(en, &p, &e);
        if (a.hasProperty("start_endpoint") && a["start_endpoint"].isBool() && static_cast<bool>(a["start_endpoint"]) && en) {
            int port = 0;
            if (a.hasProperty("port")) {
                if (!a["port"].isInt() && !a["port"].isInt64()) {
                    stack.setLastErrorMsg("Refusal: 'port' must be an integer.");
                    return false;
                }
                port = static_cast<int>(a["port"]);
                if (port != 0 && (port < 1024 || port > 65535)) {
                    stack.setLastErrorMsg("Refusal: 'port' must be 0 or between 1024 and 65535.");
                    return false;
                }
            }
            const std::string bindAddr = a.hasProperty("bind_address")
                ? a["bind_address"].toString().toStdString()
                : std::string("127.0.0.1");
            std::string err;
            if (!svc.startEndpoint(port, bindAddr, &err)) {
                stack.setLastErrorMsg(err);
                return false;
            }
        }
        stack.setLastResultMessage(juce::JSON::toString(svc.getStatusSnapshot(p, e, stack), true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_create_invitation",
    "Create a short-lived, single-use pairing invitation for a phone or tablet companion. Requires remote control to be enabled.",
    false,
    makeSchema({
        {"device_hint", makeProp("string", "Optional label for the expected companion device.")},
        {"ttl_ms", makeProp("integer", "Optional invitation lifetime in milliseconds (1000-900000).")}
    }),
    [](const juce::var& a, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string&) {
        auto& svc = RemoteService::instance();
        svc.bindContext(&p, &e, &stack);
        int64_t ttl = RemoteLimits::kDefaultInvitationTtlMs;
        if (a.hasProperty("ttl_ms")) {
            if (!a["ttl_ms"].isInt() && !a["ttl_ms"].isInt64()) {
                stack.setLastErrorMsg("Refusal: 'ttl_ms' must be an integer.");
                return false;
            }
            ttl = static_cast<int64_t>(a["ttl_ms"]);
        }
        const std::string hint = a.hasProperty("device_hint") ? a["device_hint"].toString().toStdString() : "";
        const juce::var res = svc.createInvitation(hint, ttl);
        if (res["status"].toString() != "ok") {
            stack.setLastErrorMsg(res["reason"].toString().toStdString());
            return false;
        }
        stack.setLastResultMessage(juce::JSON::toString(res, true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_confirm_pairing",
    "Explicitly accept or reject a pending companion pairing request on the desktop.",
    false,
    makeSchema({
        {"session_id", makeProp("string", "Pending session ID to confirm or reject.")},
        {"accept", makeProp("boolean", "True to accept and issue active session credentials, false to revoke.")}
    }, {"session_id", "accept"}),
    [](const juce::var& a, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string&) {
        if (!a["accept"].isBool()) {
            stack.setLastErrorMsg("Refusal: 'accept' must be a boolean.");
            return false;
        }
        auto& svc = RemoteService::instance();
        svc.bindContext(&p, &e, &stack);
        const juce::var res = svc.confirmPairing(
            a["session_id"].toString().toStdString(), static_cast<bool>(a["accept"]));
        if (res["status"].toString() != "ok") {
            stack.setLastErrorMsg(res["reason"].toString().toStdString());
            return false;
        }
        stack.setLastResultMessage(juce::JSON::toString(res, true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_revoke_session",
    "Revoke one paired companion session (or all sessions), immediately releasing held notes and incomplete gestures.",
    false,
    makeSchema({
        {"session_id", makeProp("string", "Session ID or token to revoke (optional when revoke_all is true).")},
        {"revoke_all", makeProp("boolean", "True to revoke all active and pending sessions.")}
    }),
    [](const juce::var& a, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string&) {
        auto& svc = RemoteService::instance();
        svc.bindContext(&p, &e, &stack);
        const bool all = a.hasProperty("revoke_all") && a["revoke_all"].isBool() && static_cast<bool>(a["revoke_all"]);
        const juce::var res = all
            ? svc.revokeAllSessions(&p, &e)
            : svc.revokeSession(a["session_id"].toString().toStdString(), &p, &e);
        if (res["status"].toString() != "ok") {
            stack.setLastErrorMsg(res["reason"].toString().toStdString());
            return false;
        }
        stack.setLastResultMessage(juce::JSON::toString(res, true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_preview_scratch_capture",
    "Preview destination track, bar/beat placement, and song-note impact for a staged scratch capture without mutating the song. Read-only.",
    false,
    makeSchema({
        {"capture_id", makeProp("string", "Staged scratch capture ID.")},
        {"target_track_id", makeProp("string", "Destination Audio track ID, or 'new' to create a new Audio track.")},
        {"start_beat", makeProp("number", "Placement start beat (>= 0).")},
        {"append_to_song_notes", makeProp("boolean", "Whether user notes on the capture would be appended to Song Notes.")}
    }, {"capture_id"}),
    [](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string&) {
        const std::string capId = a["capture_id"].toString().toStdString();
        const std::string trackId = a.hasProperty("target_track_id") ? a["target_track_id"].toString().toStdString() : "new";
        double beat = 0.0;
        if (a.hasProperty("start_beat")) {
            if (!a["start_beat"].isDouble() && !a["start_beat"].isInt() && !a["start_beat"].isInt64()) {
                stack.setLastErrorMsg("Refusal: 'start_beat' must be a finite number.");
                return false;
            }
            beat = static_cast<double>(a["start_beat"]);
        }
        const bool appendNotes = !a.hasProperty("append_to_song_notes") || static_cast<bool>(a["append_to_song_notes"]);
        const auto prev = RemoteService::instance().previewScratchDestination(p, capId, trackId, beat, appendNotes);
        if (!prev.valid) {
            stack.setLastErrorMsg(prev.refusalReason);
            return false;
        }
        juce::DynamicObject::Ptr out = new juce::DynamicObject();
        out->setProperty("valid", true);
        out->setProperty("capture_id", juce::String(prev.captureId));
        out->setProperty("target_track_id", juce::String(prev.destinationTrackId));
        out->setProperty("target_track_name", juce::String(prev.destinationTrackName));
        out->setProperty("creates_new_track", prev.createsNewTrack);
        out->setProperty("start_beat", prev.destinationStartBeat);
        out->setProperty("length_beats", prev.destinationEndBeat - prev.destinationStartBeat);
        out->setProperty("bar", prev.destinationBar);
        out->setProperty("beat_in_bar", static_cast<int>(std::llround(prev.destinationBeatInBar)));
        out->setProperty("summary_text", juce::String(prev.summarySentence));
        stack.setLastResultMessage(juce::JSON::toString(juce::var(out.get()), true).toStdString());
        return true;
    }});

mRegistry.push_back({"remote_audition_scratch_capture",
    "Audition a staged scratch capture through the shared PreviewOwner without importing it or changing the song.",
    false,
    makeSchema({
        {"capture_id", makeProp("string", "Staged scratch capture ID (ignored when stop is true).")},
        {"stop", makeProp("boolean", "True to stop any active preview audition immediately.")}
    }),
    [](const juce::var& a, ProjectState&, AudioEngine& e, UndoStack& stack, std::string&) {
        if (a.hasProperty("stop") && a["stop"].isBool() && static_cast<bool>(a["stop"])) {
            e.previews().stopAll();
            stack.setLastResultMessage("Stopped scratch capture audition.");
            return true;
        }
        std::string err;
        if (!RemoteService::instance().auditionScratchCapture(
                a["capture_id"].toString().toStdString(), e.previews(), err)) {
            stack.setLastErrorMsg(err);
            return false;
        }
        stack.setLastResultMessage("Auditioning scratch capture '" + a["capture_id"].toString().toStdString() + "'.");
        return true;
    }});

mRegistry.push_back({"remote_import_scratch_capture",
    "Import a staged scratch capture into the current song (creating or using an Audio track and optionally appending "
    "user notes to Song Notes) as a single Undo step.",
    true,
    makeSchema({
        {"capture_id", makeProp("string", "Staged scratch capture ID.")},
        {"target_track_id", makeProp("string", "Destination Audio track ID, or 'new' to create a new Audio track.")},
        {"start_beat", makeProp("number", "Placement start beat (0 to 100000).")},
        {"append_to_song_notes", makeProp("boolean", "True to append preserved user notes to Song Notes.")}
    }, {"capture_id"}),
    [](const juce::var& a, ProjectState& p, AudioEngine& e, UndoStack& stack, std::string& outCreatedId) {
        const std::string capId = a["capture_id"].toString().toStdString();
        const std::string trackId = a.hasProperty("target_track_id") ? a["target_track_id"].toString().toStdString() : "new";
        double beat = 0.0;
        if (a.hasProperty("start_beat")) {
            if (!a["start_beat"].isDouble() && !a["start_beat"].isInt() && !a["start_beat"].isInt64()) {
                stack.setLastErrorMsg("Refusal: 'start_beat' must be a finite number.");
                return false;
            }
            beat = static_cast<double>(a["start_beat"]);
            if (!std::isfinite(beat) || beat < 0.0 || beat > 100000.0) {
                stack.setLastErrorMsg("Refusal: 'start_beat' must be between 0 and 100000.");
                return false;
            }
        }
        const bool appendNotes = !a.hasProperty("append_to_song_notes") || static_cast<bool>(a["append_to_song_notes"]);
        std::string err;
        if (!RemoteService::instance().importScratchCapture(
                capId, trackId, beat, appendNotes, p, e, stack, err, &outCreatedId)) {
            stack.setLastErrorMsg(err);
            return false;
        }
        return true;
    }});

mRegistry.push_back({"remote_reconcile_archive_handoff",
    "Reconcile a staged portable project archive handoff into a destination parent folder. Refuses silent overwrite "
    "when a duplicate, older, open-song, or existing-folder conflict exists unless policy is 'keep_both'.",
    true,
    makeSchema({
        {"handoff_id", makeProp("string", "Staged archive handoff ID.")},
        {"destination_folder", makePathProp("Destination parent directory.", PathPolicy::kDestination)},
        {"policy", makeEnumProp("string", "Reconciliation policy ('keep_both' or 'overwrite').", {"keep_both", "versioned_import", "overwrite"})}
    }, {"handoff_id", "destination_folder", "policy"}),
    [](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string& outCreatedId) {
        ArchiveHandoffItem reconciled;
        std::string err;
        const juce::File destFolder(a["destination_folder"].toString());
        if (!RemoteService::instance().reconcileArchiveHandoff(
                a["handoff_id"].toString().toStdString(),
                destFolder,
                a["policy"].toString().toStdString(),
                p, stack.getVersion(), stack, reconciled, err)) {
            stack.setLastErrorMsg(err);
            return false;
        }
        outCreatedId = reconciled.reconciledProjectFilePath;
        return true;
    }});
