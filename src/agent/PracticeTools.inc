// F78 shared data-only lessons and honest event feedback.
mRegistry.push_back({"list_lessons", "List installed original lessons, instructions, assessment limits and rights.", false, makeSchema({}),
    [](const juce::var&, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
        stack.setLastResultMessage(juce::JSON::toString(lessonCatalogue()).toStdString()); return true;
    }});
mRegistry.push_back({"open_lesson", "Add a lesson as an editable track without replacing the song. Undo removes this track; tempo remains unchanged.", true,
    makeSchema({{"lesson_id",makeProp("string","Installed lesson ID")}}, {"lesson_id"}),
    [](const juce::var& a, ProjectState& p, AudioEngine&, UndoStack& stack, std::string& created) {
        Lesson lesson; std::string error;
        if (!loadLesson(a["lesson_id"].toString(),lesson,error)) { stack.setLastResultMessage(error); return false; }
        return stack.executeCommand(std::make_unique<OpenLessonCommand>(lesson),p,&created);
    }});
mRegistry.push_back({"assess_lesson", "Assess explicit MIDI/monophonic detected events. Onsets are seconds from practice start, not absolute song time. No automatic capture or storage. Polyphonic scoring is not assessed.", false,
    makeSchema({{"lesson_id",makeProp("string","Installed lesson ID")},{"tempo_bpm",makeProp("number","Performed tempo, 30–240")},
        {"events",makeArrayProp("object", "Performed events: [{note:60,seconds:0,confidence:1,cents:0}]. Maximum4096.")},
        {"device_available",makeProp("boolean","Explicit capture availability")},{"permission_granted",makeProp("boolean","Capture consent available")},
        {"signal_present",makeProp("boolean","False for quiet input; do not score silence")},{"polyphonic",makeProp("boolean","True for unsupported audio chords")},
        {"input_compensation_seconds",makeProp("number","Measured input delay, subtracted from observed onsets")},
        {"timing_tolerance_seconds",makeProp("number","Tolerance, default0.08; maximum0.5")}}, {"lesson_id","tempo_bpm","events","device_available","permission_granted","signal_present"}),
    [](const juce::var& a, ProjectState&, AudioEngine&, UndoStack& stack, std::string&) {
        Lesson lesson; std::string error; if (!loadLesson(a["lesson_id"].toString(),lesson,error)) { stack.setLastResultMessage(error); return false; }
        PracticeCapture capture; capture.deviceAvailable=(bool)a["device_available"]; capture.permissionGranted=(bool)a["permission_granted"];
        for (auto key : {"device_available","permission_granted","signal_present","polyphonic"}) if (a.hasProperty(key) && !a[key].isBool()) { stack.setLastResultMessage("Capture flags must be boolean"); return false; }
        capture.signalPresent=(bool)a["signal_present"]; capture.polyphonic=(bool)a["polyphonic"];
        if (!a["events"].isArray() || a["events"].size()>4096) { stack.setLastResultMessage("Invalid event array"); return false; }
        for (const auto& event : *a["events"].getArray()) {
            const auto numeric=[](const juce::var& v) { return v.isInt() || v.isInt64() || v.isDouble(); };
            if (!numeric(event["note"]) || !numeric(event["seconds"]) || (double)event["note"] != std::floor((double)event["note"])) { stack.setLastResultMessage("Event note must be integer and seconds numeric"); return false; }
            for (auto key : {"confidence","cents"}) if (event.hasProperty(key) && !numeric(event[key])) { stack.setLastResultMessage("Event confidence/cents must be numeric"); return false; }
            capture.events.push_back({(int)event["note"],(double)event["seconds"],event.hasProperty("confidence")?(double)event["confidence"]:1,event.hasProperty("cents")?(double)event["cents"]:0});
        }
        PracticeSettings settings; settings.inputCompensationSeconds=(double)a["input_compensation_seconds"];
        if(a.hasProperty("timing_tolerance_seconds")) settings.timingToleranceSeconds=(double)a["timing_tolerance_seconds"];
        stack.setLastResultMessage(juce::JSON::toString(assessLesson(lesson,capture,(double)a["tempo_bpm"],settings)).toStdString()); return true;
    }});
mRegistry.push_back({"get_practice_history", "Read optional local summaries; differing versions/tempos/tolerances are not improvement scores.", false, makeSchema({}),
    [](const juce::var&,ProjectState&,AudioEngine&,UndoStack& stack,std::string&) { stack.setLastResultMessage(juce::JSON::toString(lessonHistory()).toStdString()); return true; }});
mRegistry.push_back({"assess_lesson_audio", "Queue offline mono guitar assessment; max120 seconds/48MiB. File starts at practice start. Job result reference contains JSON; no capture or retention.", false,
    makeSchema({{"lesson_id",makeProp("string","Lesson ID")},{"path",makePathProp("Mono audio file",PathPolicy::kAnywhere)},{"monophonic_confirmed",makeProp("boolean","Isolated single notes with rests, no chords")},{"tempo_bpm",makeProp("number","Performed tempo")},{"input_compensation_seconds",makeProp("number","Calibrated delay")}}, {"lesson_id","path","tempo_bpm","monophonic_confirmed"}),
    [](const juce::var& a,ProjectState&,AudioEngine&,UndoStack& stack,std::string& created) {
        Lesson lesson; std::string error; if(!loadLesson(a["lesson_id"].toString(),lesson,error)){stack.setLastResultMessage(error);return false;}
        if(!a["monophonic_confirmed"].isBool()){stack.setLastResultMessage("monophonic_confirmed must be boolean");return false;} const bool mono=(bool)a["monophonic_confirmed"];
        const auto path=juce::File(a["path"].toString()); const double bpm=(double)a["tempo_bpm"]; PracticeSettings settings; settings.inputCompensationSeconds=(double)a["input_compensation_seconds"];
        created=JobQueue::getSharedJobQueue().enqueue("practice_audio","Assess guitar practice",120,
            [lesson,path,bpm,settings,mono](auto cancelled,auto,std::string& error,std::string& reference) {
                if(cancelled()){error="Practice assessment cancelled";return false;}
                const auto result=assessLessonAudio(lesson,path,bpm,settings,mono,cancelled); reference=juce::JSON::toString(result).toStdString();
                if(result["status"].toString()=="error"){error=result["reason"].toString().toStdString();return false;} return !cancelled();
            });
        stack.setLastResultMessage(created); return !created.empty();
    }});
mRegistry.push_back({"save_practice_attempt", "Save optional local summary without recording retention or song Undo.", false,
    makeSchema({{"summary",makeProp("object","Summary returned by assess_lesson or assess_lesson_audio")}}, {"summary"}),
    [](const juce::var& a,ProjectState& p,AudioEngine&,UndoStack& stack,std::string&) {
        PracticeHistoryCommand command(a["summary"],false); const bool ok=command.execute(p); stack.setLastResultMessage(command.getResultMessage()); return ok;
    }});
mRegistry.push_back({"delete_practice_history", "Delete all optional local summaries. Irreversible; song and recordings unaffected.", false, makeSchema({}),
    [](const juce::var&,ProjectState& p,AudioEngine&,UndoStack& stack,std::string&) {
        PracticeHistoryCommand command({},true); const bool ok=command.execute(p); stack.setLastResultMessage(command.getResultMessage()); return ok;
    }});
