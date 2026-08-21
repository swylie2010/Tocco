/**
 * ShadowState defines the JSON serialization and deserialization pathways
 * for project states, utilizing JUCE's built-in JSON system.
 */
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <state/StalenessEvaluator.h>

namespace MusiqueBox {

// --- SERIALIZATION HELPERS ---

inline juce::var serializeMidiNote(const MidiNote& note) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(note.id));
    obj->setProperty("pitch", note.pitch);
    obj->setProperty("start_beat", note.startBeat);
    obj->setProperty("length_beats", note.lengthBeats);
    obj->setProperty("velocity", note.velocity);
    obj->setProperty("pitch_offset_cents", note.pitchOffsetCents);
    obj->setProperty("lyric", juce::String(note.lyric));
    obj->setProperty("is_melisma", note.isMelisma);
    return juce::var(obj);
}

inline juce::var serializeMidiControllerEvent(const MidiControllerEvent& evt) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(evt.id));
    obj->setProperty("beat", evt.beat);
    obj->setProperty("type", evt.type);
    obj->setProperty("num", evt.num);
    obj->setProperty("value", evt.value);
    return juce::var(obj);
}

inline juce::var serializeAutomationPoint(const AutomationPoint& pt) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(pt.id));
    obj->setProperty("beat", pt.beat);
    obj->setProperty("value", pt.value);
    return juce::var(obj);
}

inline juce::var serializeAutomationLane(const AutomationLane& lane) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("parameter_id", juce::String(lane.parameterId));
    juce::Array<juce::var> points;
    for (const auto& pt : lane.points) {
        points.add(serializeAutomationPoint(pt));
    }
    obj->setProperty("points", points);
    return juce::var(obj);
}

inline juce::var serializeRegion(const Region& region, const std::map<std::string, std::vector<float>>& geometries = {}, const ProjectState& project = ProjectState{}) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(region.id));
    obj->setProperty("type", region.type == RegionType::Audio ? "audio" : "midi");
    obj->setProperty("name", juce::String(region.name));
    obj->setProperty("start_beat", region.startBeat);
    obj->setProperty("length_beats", region.lengthBeats);
    obj->setProperty("clip_start_beat", region.clipStartBeat);
    obj->setProperty("loop_original_bpm", region.loopOriginalBpm);
    obj->setProperty("gain", region.gain);
    obj->setProperty("fade_in_beats", region.fadeInBeats);
    obj->setProperty("fade_out_beats", region.fadeOutBeats);
    obj->setProperty("loop_enabled", region.loopEnabled);
    obj->setProperty("loop_length_beats", region.loopLengthBeats);
    obj->setProperty("loop_bpm_policy", juce::String(region.loopBpmPolicy));
    
    std::string derivedLyrics;
    if (region.type == RegionType::Midi) {
        std::vector<MidiNote> sortedNotes = region.midiNotes;
        std::sort(sortedNotes.begin(), sortedNotes.end(), [](const MidiNote& a, const MidiNote& b) {
            return a.startBeat < b.startBeat;
        });
        for (const auto& note : sortedNotes) {
            if (!note.lyric.empty()) {
                if (!derivedLyrics.empty()) {
                    bool join = (derivedLyrics.back() == '-' || note.lyric.front() == '-');
                    if (!join) {
                        derivedLyrics += " ";
                    }
                }
                derivedLyrics += note.lyric;
            }
        }
    } else {
        derivedLyrics = region.lyrics;
    }
    obj->setProperty("lyrics", juce::String(derivedLyrics));
    
    if (geometries.count(region.id)) {
        auto* geom = new juce::DynamicObject();
        juce::Array<juce::var> bbox;
        for (float val : geometries.at(region.id)) bbox.add(val);
        geom->setProperty("screen_bbox", bbox);
        obj->setProperty("geometry", juce::var(geom));
    }
    
    if (region.type == RegionType::Audio) {
        obj->setProperty("file_reference", juce::String(region.fileReference));
        obj->setProperty("is_generated", region.isGenerated);
        obj->setProperty("voice_id", juce::String(region.voiceId));
        obj->setProperty("model_version", juce::String(region.modelVersion));
        obj->setProperty("singing_request_payload", juce::String(region.singingRequestPayload));
        obj->setProperty("source_midi_track_id", juce::String(region.sourceMidiTrackId));
        obj->setProperty("source_midi_region_id", juce::String(region.sourceMidiRegionId));

        state::StalenessResult stRes = state::evaluateStaleness(project, region);
        obj->setProperty("is_stale", stRes.isStale);
        obj->setProperty("stale_reason", juce::String(stRes.reason));
    } else {
        juce::Array<juce::var> notes;
        for (const auto& note : region.midiNotes) {
            notes.add(serializeMidiNote(note));
        }
        obj->setProperty("midi_notes", notes);
        
        juce::Array<juce::var> ctrlEvts;
        for (const auto& evt : region.controllerEvents) {
            ctrlEvts.add(serializeMidiControllerEvent(evt));
        }
        obj->setProperty("controller_events", ctrlEvts);
    }

    // F14: Serialize takes array & active_take_id
    juce::Array<juce::var> takesArr;
    for (const auto& tk : region.takes) {
        auto* tkObj = new juce::DynamicObject();
        tkObj->setProperty("take_id", juce::String(tk.takeId));
        tkObj->setProperty("label", juce::String(tk.label));
        std::string srcStr = tk.source == TakeSource::Recorded ? "recorded" :
                             (tk.source == TakeSource::Generated ? "generated" : "edited");
        tkObj->setProperty("source", juce::String(srcStr));
        tkObj->setProperty("created_at_ms", tk.createdAtMs);
        if (region.type == RegionType::Audio) {
            tkObj->setProperty("file_reference", juce::String(tk.fileReference));
        } else {
            juce::Array<juce::var> tkNotes;
            for (const auto& n : tk.midiNotes) tkNotes.add(serializeMidiNote(n));
            tkObj->setProperty("midi_notes", tkNotes);
            juce::Array<juce::var> tkEvts;
            for (const auto& e : tk.controllerEvents) tkEvts.add(serializeMidiControllerEvent(e));
            tkObj->setProperty("controller_events", tkEvts);
        }
        tkObj->setProperty("pitch_profile_json", juce::String(tk.pitchProfileJson));
        takesArr.add(juce::var(tkObj));
    }
    obj->setProperty("takes", takesArr);
    obj->setProperty("active_take_id", juce::String(region.activeTakeId));

    return juce::var(obj);
}

inline juce::var serializeInsertEffect(const InsertEffect& fx) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(fx.id));
    std::string typeStr = fx.type == EffectType::EQ ? "eq" :
                          (fx.type == EffectType::Compressor ? "compressor" :
                           (fx.type == EffectType::Reverb ? "reverb" : "vst_plugin"));
    obj->setProperty("type", juce::String(typeStr));
    obj->setProperty("is_bypassed", fx.isBypassed);
    
    if (fx.type == EffectType::VstPlugin) {
        obj->setProperty("plugin_path", juce::String(fx.pluginPath));
        obj->setProperty("plugin_name", juce::String(fx.pluginName));
        obj->setProperty("is_instrument", fx.isInstrument);
        obj->setProperty("state_base64", juce::String(fx.stateBase64));
    }
    
    auto* paramsObj = new juce::DynamicObject();
    for (const auto& [name, value] : fx.parameters) {
        paramsObj->setProperty(juce::String(name), value);
    }
    obj->setProperty("parameters", juce::var(paramsObj));
    return juce::var(obj);
}

inline juce::var serializeAuxSend(const AuxSend& send) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("target_track_id", juce::String(send.targetTrackId));
    obj->setProperty("send_level_db", send.sendLevelDb);
    obj->setProperty("is_pre_fader", send.isPreFader);
    obj->setProperty("is_bypassed", send.isBypassed);
    return juce::var(obj);
}

inline juce::var serializeTrack(const Track& track, const std::map<std::string, std::vector<float>>& geometries, const ProjectState& project) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", juce::String(track.id));
    obj->setProperty("name", juce::String(track.name));
    obj->setProperty("type", track.type == TrackType::Audio ? "audio" : 
                             (track.type == TrackType::Midi ? "midi" : 
                              (track.type == TrackType::Bus ? "bus" : "drummer")));
    obj->setProperty("volume_db", track.volumeDb);
    obj->setProperty("pan", track.pan);
    obj->setProperty("is_muted", track.isMuted);
    obj->setProperty("is_soloed", track.isSoloed);
    obj->setProperty("is_armed", track.isArmed);
    
    if (geometries.count(track.id)) {
        auto* geom = new juce::DynamicObject();
        juce::Array<juce::var> bbox;
        for (float val : geometries.at(track.id)) bbox.add(val);
        geom->setProperty("screen_bbox", bbox);
        obj->setProperty("geometry", juce::var(geom));
    }
    
    juce::Array<juce::var> regions;
    for (const auto& r : track.regions) {
        regions.add(serializeRegion(r, geometries, project));
    }
    obj->setProperty("regions", regions);

    juce::Array<juce::var> inserts;
    for (const auto& fx : track.inserts) {
        inserts.add(serializeInsertEffect(fx));
    }
    obj->setProperty("inserts", inserts);

    // Serialize track synth parameters
    obj->setProperty("synth_attack", track.synthAttack);
    obj->setProperty("synth_decay", track.synthDecay);
    obj->setProperty("synth_sustain", track.synthSustain);
    obj->setProperty("synth_release", track.synthRelease);
    obj->setProperty("synth_wave_shape", track.synthWaveShape);

    // Serialize drummer parameters
    obj->setProperty("drummer_style", juce::String(track.drummerStyle));
    obj->setProperty("drummer_intensity", track.drummerIntensity);
    obj->setProperty("drummer_complexity", track.drummerComplexity);
    obj->setProperty("input_channel", track.inputChannel);
    obj->setProperty("input_device_id", juce::String(track.inputDeviceId));
    obj->setProperty("row_height", track.rowHeight);
    obj->setProperty("color_hex", juce::String(track.colorHex));
    obj->setProperty("sfz_path", juce::String(track.sfzPath));
    obj->setProperty("is_timebase_musical", track.isTimebaseMusical);
    obj->setProperty("voice_id", juce::String(track.voiceId));

    // Serialize F5 routing state (A22-26)
    obj->setProperty("output_track_id", juce::String(track.outputTrackId));
    obj->setProperty("vca_group", track.vcaGroup);
    juce::Array<juce::var> sendsArr;
    for (const auto& s : track.sends) {
        sendsArr.add(serializeAuxSend(s));
    }
    obj->setProperty("sends", sendsArr);

    juce::Array<juce::var> autoLanes;
    for (const auto& lane : track.automationLanes) {
        autoLanes.add(serializeAutomationLane(lane));
    }
    obj->setProperty("automation_lanes", autoLanes);
    obj->setProperty("automation_mode", juce::String(trackAutomationModeToString(track.automationMode)));

    return juce::var(obj);
}

inline juce::var serializeVcaGroup(const VcaGroup& vca) {
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", vca.id);
    obj->setProperty("name", juce::String(vca.name));
    obj->setProperty("volume_db", vca.volumeDb);
    obj->setProperty("is_muted", vca.isMuted);
    obj->setProperty("is_soloed", vca.isSoloed);
    return juce::var(obj);
}

inline std::string serializeProject(const ProjectState& project, double playheadBeats, bool isPlaying, bool isRecording = false, double manualLatencyMs = 0.0, int inputLatency = 0, int outputLatency = 0, const std::string& activeTrackId = "", const std::string& activeRegionId = "", const std::map<std::string, std::vector<float>>& geometries = {}, const std::string& scanStatus = "idle", const juce::Array<juce::var>& scannedPlugins = {}, uint64_t mirrorDesyncCount = 0) {
    auto* root = new juce::DynamicObject();
    auto* meta = new juce::DynamicObject();
    
    meta->setProperty("bpm", project.bpm);
    meta->setProperty("time_sig_num", project.timeSignatureNumerator);
    meta->setProperty("time_sig_den", project.timeSignatureDenominator);
    meta->setProperty("master_volume_db", project.masterVolumeDb);
    meta->setProperty("master_muted", project.masterMuted);
    meta->setProperty("master_dimmed", project.masterDimmed);
    meta->setProperty("master_output_pair", project.masterOutputPair);
    meta->setProperty("key_root", juce::String(project.keyRoot));
    meta->setProperty("key_scale", juce::String(project.keyScale));
    meta->setProperty("project_tuning", juce::String(project.projectTuning));
    meta->setProperty("default_voice_id", juce::String(project.defaultVoiceId));
    meta->setProperty("next_track_id", project.nextTrackId);
    meta->setProperty("next_region_id", project.nextRegionId);
    meta->setProperty("next_take_id", project.nextTakeId);
    meta->setProperty("next_note_id", project.nextNoteId);
    meta->setProperty("next_controller_id", project.nextControllerId);
    meta->setProperty("next_automation_point_id", project.nextAutomationPointId);
    meta->setProperty("next_insert_id", project.nextInsertId);
    meta->setProperty("metronome_enabled", project.metronomeEnabled);
    meta->setProperty("count_in_enabled", project.countInEnabled);
    meta->setProperty("loop_start", project.loopStart);
    meta->setProperty("loop_end", project.loopEnd);
    meta->setProperty("loop_active", project.loopActive);
    meta->setProperty("punch_in_beat", project.punchInBeat);
    meta->setProperty("punch_out_beat", project.punchOutBeat);
    meta->setProperty("punch_enabled", project.punchEnabled);
    meta->setProperty("playhead_beats", playheadBeats);
    meta->setProperty("is_playing", isPlaying);
    meta->setProperty("is_recording", isRecording);
    meta->setProperty("manual_latency_offset_ms", manualLatencyMs);
    meta->setProperty("reported_input_latency_samples", inputLatency);
    meta->setProperty("reported_output_latency_samples", outputLatency);
    meta->setProperty("active_track_id", juce::String(activeTrackId));
    meta->setProperty("active_region_id", juce::String(activeRegionId));
    meta->setProperty("state_hash", juce::String("00000000"));
    meta->setProperty("schema_version", 4);
    meta->setProperty("plugin_scan_status", juce::String(scanStatus));
    meta->setProperty("scanned_plugins", scannedPlugins);
    meta->setProperty("mirror_desync_count", static_cast<juce::int64>(mirrorDesyncCount));
    
    if (!geometries.empty()) {
        auto* controlsObj = new juce::DynamicObject();
        for (const auto& [ctrlId, bboxVec] : geometries) {
            if (ctrlId.rfind("trk_", 0) != 0 && ctrlId.rfind("reg_", 0) != 0) {
                juce::Array<juce::var> bbox;
                for (float val : bboxVec) bbox.add(val);
                controlsObj->setProperty(juce::String(ctrlId), bbox);
            }
        }
        meta->setProperty("controls_geometry", juce::var(controlsObj));
    }
    
    root->setProperty("project_metadata", juce::var(meta));
    
    juce::Array<juce::var> tracks;
    for (const auto& t : project.tracks) {
        tracks.add(serializeTrack(t, geometries, project));
    }
    root->setProperty("tracks", tracks);

    juce::Array<juce::var> vcaArray;
    for (const auto& vca : project.vcaGroups) {
        vcaArray.add(serializeVcaGroup(vca));
    }
    root->setProperty("vca_groups", vcaArray);
    
    return juce::JSON::toString(juce::var(root)).toStdString();
}

// --- DESERIALIZATION HELPERS ---

inline MidiNote deserializeMidiNote(const juce::var& var) {
    MidiNote note;
    if (auto* obj = var.getDynamicObject()) {
        note.id = obj->getProperty("id").toString().toStdString();
        note.pitch = static_cast<int>(obj->getProperty("pitch"));
        note.startBeat = static_cast<double>(obj->getProperty("start_beat"));
        note.lengthBeats = static_cast<double>(obj->getProperty("length_beats"));
        note.velocity = static_cast<float>(obj->getProperty("velocity"));
        if (obj->hasProperty("pitch_offset_cents")) {
            note.pitchOffsetCents = static_cast<double>(obj->getProperty("pitch_offset_cents"));
        }
        if (obj->hasProperty("lyric")) {
            note.lyric = obj->getProperty("lyric").toString().toStdString();
        }
        if (obj->hasProperty("is_melisma")) {
            note.isMelisma = static_cast<bool>(obj->getProperty("is_melisma"));
        }
    }
    return note;
}

inline MidiControllerEvent deserializeMidiControllerEvent(const juce::var& var) {
    MidiControllerEvent evt;
    if (auto* obj = var.getDynamicObject()) {
        evt.id = obj->getProperty("id").toString().toStdString();
        evt.beat = static_cast<double>(obj->getProperty("beat"));
        evt.type = static_cast<int>(obj->getProperty("type"));
        evt.num = static_cast<int>(obj->getProperty("num"));
        evt.value = static_cast<float>(obj->getProperty("value"));
    }
    return evt;
}

inline AutomationPoint deserializeAutomationPoint(const juce::var& var) {
    AutomationPoint pt;
    if (auto* obj = var.getDynamicObject()) {
        pt.id = obj->getProperty("id").toString().toStdString();
        pt.beat = static_cast<double>(obj->getProperty("beat"));
        pt.value = static_cast<float>(obj->getProperty("value"));
    }
    return pt;
}

inline AutomationLane deserializeAutomationLane(const juce::var& var) {
    AutomationLane lane;
    if (auto* obj = var.getDynamicObject()) {
        lane.parameterId = obj->getProperty("parameter_id").toString().toStdString();
        if (auto* pointsArray = obj->getProperty("points").getArray()) {
            for (int i = 0; i < pointsArray->size(); ++i) {
                lane.points.push_back(deserializeAutomationPoint(pointsArray->getReference(i)));
            }
        }
    }
    return lane;
}

inline Region deserializeRegion(const juce::var& var) {
    Region r;
    if (auto* obj = var.getDynamicObject()) {
        r.id = obj->getProperty("id").toString().toStdString();
        std::string typeStr = obj->getProperty("type").toString().toStdString();
        r.type = (typeStr == "audio") ? RegionType::Audio : RegionType::Midi;
        r.name = obj->getProperty("name").toString().toStdString();
        r.startBeat = static_cast<double>(obj->getProperty("start_beat"));
        r.lengthBeats = static_cast<double>(obj->getProperty("length_beats"));
        r.clipStartBeat = obj->hasProperty("clip_start_beat") ? static_cast<double>(obj->getProperty("clip_start_beat")) : 0.0;
        r.loopOriginalBpm = obj->hasProperty("loop_original_bpm") ? static_cast<double>(obj->getProperty("loop_original_bpm")) : 0.0;
        r.gain = obj->hasProperty("gain") ? static_cast<float>(obj->getProperty("gain")) : 1.0f;
        r.fadeInBeats = obj->hasProperty("fade_in_beats") ? static_cast<double>(obj->getProperty("fade_in_beats")) : 0.0;
        r.fadeOutBeats = obj->hasProperty("fade_out_beats") ? static_cast<double>(obj->getProperty("fade_out_beats")) : 0.0;
        r.loopEnabled = obj->hasProperty("loop_enabled") ? static_cast<bool>(obj->getProperty("loop_enabled")) : false;
        r.loopLengthBeats = obj->hasProperty("loop_length_beats") ? static_cast<double>(obj->getProperty("loop_length_beats")) : 0.0;
        r.loopBpmPolicy = obj->hasProperty("loop_bpm_policy") ? obj->getProperty("loop_bpm_policy").toString().toStdString() : "";
        r.lyrics = obj->hasProperty("lyrics") ? obj->getProperty("lyrics").toString().toStdString() : "";
        
        if (r.type == RegionType::Audio) {
            r.fileReference = obj->getProperty("file_reference").toString().toStdString();
            r.isGenerated = obj->hasProperty("is_generated") ? static_cast<bool>(obj->getProperty("is_generated")) : false;
            r.voiceId = obj->hasProperty("voice_id") ? obj->getProperty("voice_id").toString().toStdString() : "";
            r.modelVersion = obj->hasProperty("model_version") ? obj->getProperty("model_version").toString().toStdString() : "";
            r.singingRequestPayload = obj->hasProperty("singing_request_payload") ? obj->getProperty("singing_request_payload").toString().toStdString() : "";
            r.sourceMidiTrackId = obj->hasProperty("source_midi_track_id") ? obj->getProperty("source_midi_track_id").toString().toStdString() : "";
            r.sourceMidiRegionId = obj->hasProperty("source_midi_region_id") ? obj->getProperty("source_midi_region_id").toString().toStdString() : "";
        } else {
            if (auto* notesArray = obj->getProperty("midi_notes").getArray()) {
                for (int i = 0; i < notesArray->size(); ++i) {
                    r.midiNotes.push_back(deserializeMidiNote(notesArray->getReference(i)));
                }
            }
            if (auto* ctrlArray = obj->getProperty("controller_events").getArray()) {
                for (int i = 0; i < ctrlArray->size(); ++i) {
                    r.controllerEvents.push_back(deserializeMidiControllerEvent(ctrlArray->getReference(i)));
                }
            }
        }

        // F14: Deserialize takes array & active_take_id
        if (auto* takesArray = obj->getProperty("takes").getArray()) {
            for (int i = 0; i < takesArray->size(); ++i) {
                if (auto* tkObj = takesArray->getReference(i).getDynamicObject()) {
                    Take tk;
                    tk.takeId = tkObj->getProperty("take_id").toString().toStdString();
                    tk.label = tkObj->getProperty("label").toString().toStdString();
                    std::string srcStr = tkObj->getProperty("source").toString().toStdString();
                    tk.source = (srcStr == "generated") ? TakeSource::Generated :
                                ((srcStr == "edited") ? TakeSource::Edited : TakeSource::Recorded);
                    tk.createdAtMs = static_cast<int64_t>(tkObj->getProperty("created_at_ms"));
                    if (r.type == RegionType::Audio) {
                        tk.fileReference = tkObj->getProperty("file_reference").toString().toStdString();
                    } else {
                        if (auto* notesArr = tkObj->getProperty("midi_notes").getArray()) {
                            for (int n = 0; n < notesArr->size(); ++n) {
                                tk.midiNotes.push_back(deserializeMidiNote(notesArr->getReference(n)));
                            }
                        }
                        if (auto* ctrlArr = tkObj->getProperty("controller_events").getArray()) {
                            for (int c = 0; c < ctrlArr->size(); ++c) {
                                tk.controllerEvents.push_back(deserializeMidiControllerEvent(ctrlArr->getReference(c)));
                            }
                        }
                    }
                    tk.pitchProfileJson = tkObj->hasProperty("pitch_profile_json") ? tkObj->getProperty("pitch_profile_json").toString().toStdString() : "";
                    r.takes.push_back(tk);
                }
            }
        }
        r.activeTakeId = obj->hasProperty("active_take_id") ? obj->getProperty("active_take_id").toString().toStdString() : "";

        // Migration: If takes vector is empty, convert existing active payload into Take 1 of 1
        if (r.takes.empty()) {
            Take initialTake;
            initialTake.takeId = r.id + "_take_1";
            initialTake.label = "Take 1";
            initialTake.source = r.isGenerated ? TakeSource::Generated : TakeSource::Recorded;
            initialTake.createdAtMs = 0;
            if (r.type == RegionType::Audio) {
                initialTake.fileReference = r.fileReference;
            } else {
                initialTake.midiNotes = r.midiNotes;
                initialTake.controllerEvents = r.controllerEvents;
            }
            r.takes.push_back(initialTake);
            r.activeTakeId = initialTake.takeId;
        }
    }
    return r;
}

inline InsertEffect deserializeInsertEffect(const juce::var& var) {
    InsertEffect fx;
    if (auto* obj = var.getDynamicObject()) {
        fx.id = obj->getProperty("id").toString().toStdString();
        std::string typeStr = obj->getProperty("type").toString().toStdString();
        for (auto& c : typeStr) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        
        if (typeStr == "eq") fx.type = EffectType::EQ;
        else if (typeStr == "compressor") fx.type = EffectType::Compressor;
        else if (typeStr == "reverb") fx.type = EffectType::Reverb;
        else fx.type = EffectType::VstPlugin;
        fx.isBypassed = static_cast<bool>(obj->getProperty("is_bypassed"));
        
        if (fx.type == EffectType::VstPlugin) {
            fx.pluginPath = obj->getProperty("plugin_path").toString().toStdString();
            fx.pluginName = obj->getProperty("plugin_name").toString().toStdString();
            fx.isInstrument = static_cast<bool>(obj->getProperty("is_instrument"));
            fx.stateBase64 = obj->getProperty("state_base64").toString().toStdString();
        }
        
        if (auto* paramsObj = obj->getProperty("parameters").getDynamicObject()) {
            for (auto& entry : paramsObj->getProperties()) {
                std::string name = entry.name.toString().toStdString();
                fx.parameters[name] = static_cast<float>(entry.value);
            }
        }
    }
    return fx;
}

inline VcaGroup deserializeVcaGroup(const juce::var& var) {
    VcaGroup vca;
    if (auto* obj = var.getDynamicObject()) {
        vca.id = static_cast<int>(obj->getProperty("id"));
        vca.name = obj->getProperty("name").toString().toStdString();
        vca.volumeDb = static_cast<float>(obj->getProperty("volume_db"));
        vca.isMuted = static_cast<bool>(obj->getProperty("is_muted"));
        vca.isSoloed = static_cast<bool>(obj->getProperty("is_soloed"));
    }
    return vca;
}

inline AuxSend deserializeAuxSend(const juce::var& var) {
    AuxSend send;
    if (auto* obj = var.getDynamicObject()) {
        send.targetTrackId = obj->getProperty("target_track_id").toString().toStdString();
        send.sendLevelDb = static_cast<float>(obj->getProperty("send_level_db"));
        send.isPreFader = static_cast<bool>(obj->getProperty("is_pre_fader"));
        send.isBypassed = static_cast<bool>(obj->getProperty("is_bypassed"));
    }
    return send;
}

inline Track deserializeTrack(const juce::var& var) {
    Track t;
    if (auto* obj = var.getDynamicObject()) {
        t.id = obj->getProperty("id").toString().toStdString();
        t.name = obj->getProperty("name").toString().toStdString();
        std::string typeStr = obj->getProperty("type").toString().toStdString();
        t.type = (typeStr == "audio") ? TrackType::Audio : 
                 ((typeStr == "midi") ? TrackType::Midi : 
                  ((typeStr == "bus") ? TrackType::Bus : TrackType::Drummer));
        t.volumeDb = static_cast<float>(obj->getProperty("volume_db"));
        t.pan = static_cast<float>(obj->getProperty("pan"));
        t.isMuted = static_cast<bool>(obj->getProperty("is_muted"));
        t.isSoloed = static_cast<bool>(obj->getProperty("is_soloed"));
        t.isArmed = static_cast<bool>(obj->getProperty("is_armed"));
        
        if (auto* regionsArray = obj->getProperty("regions").getArray()) {
            for (int i = 0; i < regionsArray->size(); ++i) {
                t.regions.push_back(deserializeRegion(regionsArray->getReference(i)));
            }
        }
        if (auto* insertsArray = obj->getProperty("inserts").getArray()) {
            for (int i = 0; i < insertsArray->size(); ++i) {
                t.inserts.push_back(deserializeInsertEffect(insertsArray->getReference(i)));
            }
        }

        // Deserialize track synth parameters
        t.synthAttack = obj->hasProperty("synth_attack") ? static_cast<float>(obj->getProperty("synth_attack")) : 0.004f;
        t.synthDecay = obj->hasProperty("synth_decay") ? static_cast<float>(obj->getProperty("synth_decay")) : 0.1f;
        t.synthSustain = obj->hasProperty("synth_sustain") ? static_cast<float>(obj->getProperty("synth_sustain")) : 0.65f;
        t.synthRelease = obj->hasProperty("synth_release") ? static_cast<float>(obj->getProperty("synth_release")) : 0.15f;
        t.synthWaveShape = obj->hasProperty("synth_wave_shape") ? static_cast<int>(obj->getProperty("synth_wave_shape")) : 0;

        // Deserialize drummer parameters
        t.drummerStyle = obj->hasProperty("drummer_style") ? obj->getProperty("drummer_style").toString().toStdString() : "Rock";
        t.drummerIntensity = obj->hasProperty("drummer_intensity") ? static_cast<float>(obj->getProperty("drummer_intensity")) : 0.5f;
        t.drummerComplexity = obj->hasProperty("drummer_complexity") ? static_cast<float>(obj->getProperty("drummer_complexity")) : 0.5f;
        t.inputChannel = obj->hasProperty("input_channel") ? static_cast<int>(obj->getProperty("input_channel")) : -1;
        t.inputDeviceId = obj->hasProperty("input_device_id") ? obj->getProperty("input_device_id").toString().toStdString() : "";
        t.rowHeight = obj->hasProperty("row_height") ? static_cast<float>(obj->getProperty("row_height")) : Layout::kDefaultTrackH;
        if (t.rowHeight == 45.0f) {
            t.rowHeight = Layout::kDefaultTrackH;
        }
        t.colorHex = obj->hasProperty("color_hex") ? obj->getProperty("color_hex").toString().toStdString() : "";
        t.sfzPath = obj->hasProperty("sfz_path") ? obj->getProperty("sfz_path").toString().toStdString() : "";
        t.isTimebaseMusical = obj->hasProperty("is_timebase_musical") ? static_cast<bool>(obj->getProperty("is_timebase_musical")) : true;
        t.voiceId = obj->hasProperty("voice_id") ? obj->getProperty("voice_id").toString().toStdString() : "";
        if (t.type != TrackType::Audio && !t.isTimebaseMusical) {
            t.isTimebaseMusical = true;
            juce::Logger::writeToLog("Load Note: Track '" + t.name + "' is non-audio but has linear timebase; clamped to musical.");
        }

        // Deserialize F5 routing state (A22-26)
        t.outputTrackId = obj->hasProperty("output_track_id") ? obj->getProperty("output_track_id").toString().toStdString() : "";
        t.vcaGroup = obj->hasProperty("vca_group") ? static_cast<int>(obj->getProperty("vca_group")) : -1;
        if (auto* sendsArray = obj->getProperty("sends").getArray()) {
            for (int i = 0; i < sendsArray->size(); ++i) {
                t.sends.push_back(deserializeAuxSend(sendsArray->getReference(i)));
            }
        }

        if (auto* autoLanesArray = obj->getProperty("automation_lanes").getArray()) {
            for (int i = 0; i < autoLanesArray->size(); ++i) {
                t.automationLanes.push_back(deserializeAutomationLane(autoLanesArray->getReference(i)));
            }
        }
        t.automationMode = obj->hasProperty("automation_mode") ? stringToTrackAutomationMode(obj->getProperty("automation_mode").toString().toStdString()) : TrackAutomationMode::Read;
    }
    return t;
}

inline bool deserializeProject(const std::string& jsonString, ProjectState& project) {
    auto parsed = juce::JSON::parse(juce::String(jsonString));
    if (parsed.isVoid() || !parsed.isObject()) return false;
    
    auto* root = parsed.getDynamicObject();
    if (!root) return false;

    if (!root->hasProperty("project_metadata") || !root->hasProperty("tracks")) return false;

    auto* meta = root->getProperty("project_metadata").getDynamicObject();
    if (!meta) return false;

    int schemaVer = meta->hasProperty("schema_version") ? static_cast<int>(meta->getProperty("schema_version")) : 1;
    if (schemaVer > 10) return false;

    if (!meta->hasProperty("bpm") || !meta->hasProperty("time_sig_num") || !meta->hasProperty("time_sig_den")) return false;

    project.bpm = static_cast<double>(meta->getProperty("bpm"));
    project.timeSignatureNumerator = static_cast<int>(meta->getProperty("time_sig_num"));
    project.timeSignatureDenominator = static_cast<int>(meta->getProperty("time_sig_den"));
    project.masterVolumeDb = meta->hasProperty("master_volume_db") ? static_cast<float>(meta->getProperty("master_volume_db")) : 0.0f;
    project.masterMuted = meta->hasProperty("master_muted") ? static_cast<bool>(meta->getProperty("master_muted")) : false;
    project.masterDimmed = meta->hasProperty("master_dimmed") ? static_cast<bool>(meta->getProperty("master_dimmed")) : false;
    project.masterOutputPair = meta->hasProperty("master_output_pair") ? static_cast<int>(meta->getProperty("master_output_pair")) : 0;
    project.nextTrackId = meta->hasProperty("next_track_id") ? static_cast<int>(meta->getProperty("next_track_id")) : 1;
    project.nextRegionId = meta->hasProperty("next_region_id") ? static_cast<int>(meta->getProperty("next_region_id")) : 1;
    project.nextTakeId = meta->hasProperty("next_take_id") ? static_cast<int>(meta->getProperty("next_take_id")) : 1;
    project.nextNoteId = meta->hasProperty("next_note_id") ? static_cast<int>(meta->getProperty("next_note_id")) : 1;
    project.nextControllerId = meta->hasProperty("next_controller_id") ? static_cast<int>(meta->getProperty("next_controller_id")) : 1;
    project.nextAutomationPointId = meta->hasProperty("next_automation_point_id") ? static_cast<int>(meta->getProperty("next_automation_point_id")) : 1;
    project.nextInsertId = meta->hasProperty("next_insert_id") ? static_cast<int>(meta->getProperty("next_insert_id")) : 1;
    project.metronomeEnabled = meta->hasProperty("metronome_enabled") ? static_cast<bool>(meta->getProperty("metronome_enabled")) : false;
    project.countInEnabled = meta->hasProperty("count_in_enabled") ? static_cast<bool>(meta->getProperty("count_in_enabled")) : false;
    project.loopStart = meta->hasProperty("loop_start") ? static_cast<double>(meta->getProperty("loop_start")) : 0.0;
    project.loopEnd = meta->hasProperty("loop_end") ? static_cast<double>(meta->getProperty("loop_end")) : 4.0;
    project.loopActive = meta->hasProperty("loop_active") ? static_cast<bool>(meta->getProperty("loop_active")) : false;
    project.punchInBeat = meta->hasProperty("punch_in_beat") ? static_cast<double>(meta->getProperty("punch_in_beat")) : 0.0;
    project.punchOutBeat = meta->hasProperty("punch_out_beat") ? static_cast<double>(meta->getProperty("punch_out_beat")) : 4.0;
    project.punchEnabled = meta->hasProperty("punch_enabled") ? static_cast<bool>(meta->getProperty("punch_enabled")) : false;
    project.keyRoot = meta->hasProperty("key_root") ? meta->getProperty("key_root").toString().toStdString() : "C";
    project.keyScale = meta->hasProperty("key_scale") ? meta->getProperty("key_scale").toString().toStdString() : "major";
    project.projectTuning = meta->hasProperty("project_tuning") ? meta->getProperty("project_tuning").toString().toStdString() : "equal_temperament";
    project.defaultVoiceId = meta->hasProperty("default_voice_id") ? meta->getProperty("default_voice_id").toString().toStdString() : "fable-soprano-v1";

    auto* tracksArray = root->getProperty("tracks").getArray();
    if (!tracksArray) return false;

    project.tracks.clear();
    for (int i = 0; i < tracksArray->size(); ++i) {
        project.tracks.push_back(deserializeTrack(tracksArray->getReference(i)));
    }

    project.vcaGroups.clear();
    if (auto* vcaArray = root->getProperty("vca_groups").getArray()) {
        for (int i = 0; i < vcaArray->size(); ++i) {
            project.vcaGroups.push_back(deserializeVcaGroup(vcaArray->getReference(i)));
        }
    }
    return true;
}

} // namespace MusiqueBox
