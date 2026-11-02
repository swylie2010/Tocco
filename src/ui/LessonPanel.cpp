/** F78 lesson UI delegates all song mutations to existing commands. */
#include "LessonPanel.h"
#include <state/CommandVocabulary.h>
#include <engine/JobQueue.h>
namespace MusiqueBox {
namespace {
/** Explain one measured note without exposing internal event field names. */
juce::String eventSentence(const juce::var& event) {
    juce::String line=event["kind"].toString().replaceCharacter('_',' ')+": ";
    if(event.hasProperty("expected_note")) line+="expected "+juce::MidiMessage::getMidiNoteName((int)event["expected_note"],true,true,4)+" at "+juce::String((double)event["expected_seconds"],2)+" s";
    if(event.hasProperty("played_note")) line+=(event.hasProperty("expected_note")?"; ":"")+juce::String("played ")+juce::MidiMessage::getMidiNoteName((int)event["played_note"],true,true,4)+" at "+juce::String((double)event["played_seconds"],2)+" s";
    return line+"\n";
}
/** Keep settings beside results so a slower attempt does not imply improvement. */
juce::String readableFeedback(const juce::var& result) {
    juce::String text="Practice: "+result["id"].toString()+" (lesson version "+result["version"].toString()+")\n";
    if(result["status"].toString()!="assessed") return text+"Not assessed: "+result["reason"].toString();
    text+="Tempo: "+result["tempo_bpm"].toString()+juce::String::fromUTF8(" BPM. Timing allowance: ±")+juce::String(1000*(double)result["timing_tolerance_seconds"],0)+" ms. Input compensation: "+juce::String(1000*(double)result["input_compensation_seconds"],0)+" ms.\n";
    text+=juce::String::fromUTF8("Pitch allowance: ±")+result["pitch_tolerance_cents"].toString()+" cents. Minimum pitch confidence: "+result["minimum_confidence"].toString()+".\n\n";
    for(auto key:{"matched","early","late","missed","extra","uncertain"}) text+=juce::String(key)+": "+result[key].toString()+"   ";
    text+="\n\n"; if(auto* events=result["events"].getArray()) for(const auto& event:*events) text+=eventSentence(event);
    return text+"\nThis compares notes and starts only. It does not judge expression or musical taste. Compare attempts only at the same lesson version, tempo and settings.";
}
/** Optional local summaries stay distinct and retain their original settings. */
juce::String readableHistory() {
    const auto history=lessonHistory(); if(!history.isArray()) return "History unavailable: "+history["reason"].toString();
    if(history.size()==0) return "No saved attempts. Saving an attempt is optional; recordings are never stored here.";
    juce::String text; for(const auto& entry:*history.getArray()) text+=entry["saved_at"].toString()+"\n"+readableFeedback(entry)+"\n\n";
    return text;
}
/** The catalogue's own failure list stays visible when other lessons still load. */
juce::String catalogueWarnings(const juce::var& catalogue) {
    juce::String text;
    if (auto* errors = catalogue["errors"].getArray()) for (const auto& error : *errors)
        text += "\nUnavailable lesson: " + error.toString();
    return text;
}
}
LessonPanel::LessonPanel(ProjectState& p, AudioEngine& e, Execute x, juce::File folder) : project(p), engine(e), execute(std::move(x)), directory(std::move(folder)) {
    songId=project.projectId; catalogue = lessonCatalogue(directory); int id = 1;
    if (auto* rows = catalogue["lessons"].getArray()) for (const auto& row : *rows) lessons.addItem(row["title"].toString(), id++);
    for (auto* c : std::vector<juce::Component*>{&lessons,&regions,&text,&bpm,&compensation,&active,&status,&open,&play,&repeat,&slow,&mute,&assess,&save,&reset,&history,&audio,&monophonic}) addAndMakeVisible(c);
    text.setMultiLine(true); text.setReadOnly(true); bpm.setText("80"); compensation.setText("0");
    bpm.setTitle("Practice tempo BPM"); compensation.setTitle("Calibrated input compensation seconds");
    lessons.onChange = [this] { chooseLesson(); };
    open.onClick = [this] { addDemo(); };
    play.onClick = [this] { togglePlay(); };
    repeat.onClick = [this] { execute(std::make_unique<SetCycleRegionCommand>((double)lesson.data["practice_start_beat"], (double)lesson.data["practice_end_beat"], &engine), nullptr); execute(std::make_unique<SetCycleEnabledCommand>(true, &engine), nullptr); execute(std::make_unique<TransportSeekCommand>(engine, (double)lesson.data["practice_start_beat"]), nullptr); };
    slow.onClick = [this] { const double value = bpm.getText().getDoubleValue(); if (value >= 30 && value <= 240) execute(std::make_unique<SetTempoCommand>(engine,value),nullptr); };
    mute.onClick = [this] { if (!demoId.empty()) execute(std::make_unique<ToggleMuteCommand>(demoId), nullptr); };
    assess.onClick = [this] { assessRegion(); };
    save.onClick = [this] { saveHistory(false); };
    reset.onClick = [this] { saveHistory(true); };
    audio.onClick = [this] { chooseAudio(); };
    history.onClick = [this] { text.setText(readableHistory()); };
    lessons.setSelectedItemIndex(0,juce::sendNotificationSync); refreshRegions(); startTimerHz(10); setSize(820,760);
}
/** Expire the worker token before any controls are destroyed. Destruction is on the message thread. */
LessonPanel::~LessonPanel() { aliveToken.reset(); stopTimer(); }
void LessonPanel::chooseLesson() {
    muteDemo(); invalidateAttempt(); lesson = Lesson{}; demoId.clear(); updateActions();
    const int index = lessons.getSelectedItemIndex();
    if (index < 0) { text.setText("Lessons unavailable: " + juce::JSON::toString(catalogue)); return; }
    std::string error;
    if (!loadLesson(catalogue["lessons"][index]["id"].toString(),lesson,error,directory)) { text.setText(error); return; }
    const auto found=demos.find(lesson.data["id"].toString().toStdString());
    if(found!=demos.end()) demoId=found->second;
    bpm.setText(lesson.data["tempo_bpm"].toString()); updateActions();
    status.setText(juce::String::fromUTF8("Timing ±80 ms; pitch ±50 cents; confidence ≥0.8. Compensation field is seconds."),juce::dontSendNotification);
    text.setText(lesson.data["explanation"].toString()+"\n\n"+lesson.data["practice_hint"].toString()+"\n\n"+lesson.data["assessment_note"].toString()+"\n\nReference: "+juce::JSON::toString(lesson.data["chord_reference"])+"\n\nAdds a track to this song; Undo removes it. Tempo/repeat affect the song. Record separately using Tocco's normal recording controls. Choose your recorded MIDI region below, aligned from the practice start. No audio recording is retained by practice history."+catalogueWarnings(catalogue));
}
void LessonPanel::refreshRegions() {
    const auto selected = regions.getText(); regions.clear(); int id=1;
    for (const auto& track : project.tracks) for (const auto& region : track.regions) if (!region.midiNotes.empty()) regions.addItem(juce::String(track.name)+" / "+region.name+" ["+region.id+"]",id++);
    regions.setText(selected,juce::dontSendNotification);
}
void LessonPanel::assessRegion() {
    invalidateAttempt(); if(lesson.notes.empty()) return;
    if (!project.tempoMap.events.empty()) { text.setText("Variable-tempo practice is not assessed. Use a fixed-tempo practice song."); return; }
    int id=0; PracticeCapture capture; bool found=false;
    for (const auto& track : project.tracks) for (const auto& region : track.regions) if (!region.midiNotes.empty() && ++id == regions.getSelectedId()) {
        found=true; for (const auto& note : region.midiNotes) capture.events.push_back({note.pitch,project.tempoMap.beatsToSecondsSpan((double)lesson.data["practice_start_beat"], region.startBeat + note.startBeat, project.bpm)});
    }
    capture.deviceAvailable=found; PracticeSettings settings; settings.inputCompensationSeconds=compensation.getText().getDoubleValue();
    result=assessLesson(lesson,capture,project.bpm,settings); text.setText(readableFeedback(result)); updateActions();
}
void LessonPanel::timerCallback() {
    if(songId!=project.projectId){ songId=project.projectId; demos.clear(); demoId.clear(); invalidateAttempt(); }
    updateActions();
    if(++refreshTick%20==0 && !regions.isPopupActive()) refreshRegions();
    juce::String notes; const double beat=engine.getPlayheadBeats();
    if (engine.isPlaying()) for (const auto& n : lesson.notes) if (beat>=n.startBeat && beat<n.startBeat+n.lengthBeats) notes += juce::MidiMessage::getMidiNoteName(n.pitch,true,true,4)+" ";
    active.setText("Now: "+(notes.isEmpty()?juce::String::fromUTF8("—"):notes)+"   Beat "+juce::String(beat,2),juce::dontSendNotification); repaint();
}
void LessonPanel::resized() {
    auto r=getLocalBounds().reduced(12); lessons.setBounds(r.removeFromTop(30)); r.removeFromTop(6); text.setBounds(r.removeFromTop(320)); active.setBounds(r.removeFromTop(30));
    r.removeFromTop(40); auto row=r.removeFromTop(32); open.setBounds(row.removeFromLeft(220)); play.setBounds(row.removeFromLeft(120)); repeat.setBounds(row.removeFromLeft(150)); mute.setBounds(row);
    row=r.removeFromTop(32); bpm.setBounds(row.removeFromLeft(70)); slow.setBounds(row.removeFromLeft(160)); compensation.setBounds(row.removeFromLeft(90)); audio.setBounds(row);
    monophonic.setBounds(r.removeFromTop(30)); regions.setBounds(r.removeFromTop(30)); assess.setBounds(r.removeFromTop(30)); row=r.removeFromTop(32); save.setBounds(row.removeFromLeft(230)); history.setBounds(row.removeFromLeft(150)); reset.setBounds(row); status.setBounds(r);
}
/** User-selected offline audio only; the worker never owns or retains a recording. */
void LessonPanel::chooseAudio() {
    invalidateAttempt(); if(lesson.notes.empty()) return;
    if(!monophonic.getToggleState()){ status.setText("Audio not assessed: confirm isolated single notes with rests, no chords.",juce::dontSendNotification); return; }
    chooser=std::make_unique<juce::FileChooser>("Choose aligned mono practice recording",juce::File{},"*.wav;*.flac;*.aiff");
    juce::Component::SafePointer<LessonPanel> safe(this);
    const auto request=generation; const auto song=project.projectId; const auto identity=lesson.data["id"].toString(); const int version=lesson.data["version"];
    chooser->launchAsync(juce::FileBrowserComponent::openMode|juce::FileBrowserComponent::canSelectFiles,[safe,request,song,identity,version](const juce::FileChooser& pick) {
        if(!safe || !safe->currentRequest(request,song,identity,version) || !pick.getResult().existsAsFile()) return;
        safe->queueAudio(pick.getResult(),request);
    });
}
/** Snapshot the request before the worker starts; later requests cannot publish this answer. */
void LessonPanel::queueAudio(const juce::File& file,uint64_t request) {
    const auto selected=lesson; const double tempo=project.bpm; const auto song=project.projectId;
    const auto identity=lesson.data["id"].toString(); const int version=lesson.data["version"];
    PracticeSettings settings; settings.inputCompensationSeconds=compensation.getText().getDoubleValue();
    auto answer=std::make_shared<juce::var>(); std::weak_ptr<int> alive=aliveToken; auto* panel=this;
    JobQueue::getSharedJobQueue().enqueue("practice_audio","Assess guitar practice",120,
        [selected,file,tempo,settings,answer](auto cancel,auto,std::string& error,std::string&) {
            if(cancel()){error="Practice assessment cancelled";return false;}
            *answer=assessLessonAudio(selected,file,tempo,settings,true,cancel);
            if((*answer)["status"].toString()=="error") { error=(*answer)["reason"].toString().toStdString(); return false; }
            return !cancel();
        },[alive,panel,request,identity,version,answer,song](const Job& job) {
            if((job.status!=JobStatus::Done && job.status!=JobStatus::Failed) || juce::MessageManager::getInstanceWithoutCreating()==nullptr) return;
            juce::MessageManager::callAsync([alive,panel,request,identity,version,answer,song] {
                // Only the message thread may inspect the panel after the lifetime check.
                if(alive.expired() || !panel->currentRequest(request,song,identity,version)) return;
                panel->result=*answer; panel->text.setText(readableFeedback(*answer)); panel->updateActions();
            });
        });
    status.setText(juce::String::fromUTF8("Audio assessment queued. Jobs shows progress/cancellation. Timing ±80 ms; pitch ±50 cents; confidence ≥0.8."),juce::dontSendNotification);
}
/** Main-thread invalidation also protects chooser callbacks before jobs exist. */
void LessonPanel::invalidateAttempt() { ++generation; result=juce::var(); save.setEnabled(false); }
/** Check generation as well as identity: A-to-B-to-A must not revive an old result. */
bool LessonPanel::currentRequest(uint64_t request,const std::string& song,const juce::String& id,int version) const {
    return request==generation && song==project.projectId && !lesson.notes.empty()
        && id==lesson.data["id"].toString() && version==(int)lesson.data["version"];
}
/** Resolve ownership against the current song so Undo/deletion cannot leave a live button. */
const Track* LessonPanel::currentDemo() const {
    if(songId!=project.projectId || demoId.empty()) return nullptr;
    for(const auto& track:project.tracks) if(track.id==demoId) return &track;
    return nullptr;
}
/** Only tracks created by this panel are muted; unrelated music is never changed here. */
void LessonPanel::muteDemo() {
    const auto* track=currentDemo();
    if(track && !track->isMuted) execute(std::make_unique<ToggleMuteCommand>(demoId),nullptr);
}
/** Keep one active association per lesson; a repeated import silences its previous demo. */
void LessonPanel::addDemo() {
    if(lesson.notes.empty()) return;
    muteDemo(); std::string created;
    if(execute(std::make_unique<OpenLessonCommand>(lesson),&created)) {
        demoId=created; demos[lesson.data["id"].toString().toStdString()]=created;
    }
    refreshRegions(); updateActions();
}
/** Resume only with a real selected demonstration, restoring its audible state through commands. */
void LessonPanel::togglePlay() {
    const auto* track=currentDemo(); if(!track || lesson.notes.empty()) return;
    if(engine.isPlaying()) { execute(std::make_unique<TransportStopCommand>(engine),nullptr); return; }
    if(track->isMuted) execute(std::make_unique<ToggleMuteCommand>(demoId),nullptr);
    execute(std::make_unique<TransportPlayCommand>(engine),nullptr);
}
/** Invalid lessons disable every dependent action, while history remains independently available. */
void LessonPanel::updateActions() {
    const bool valid=!lesson.notes.empty(); const bool demo=valid && currentDemo()!=nullptr;
    for(auto* button:{&open,&repeat,&slow,&assess,&audio}) button->setEnabled(valid);
    play.setEnabled(demo); mute.setEnabled(demo); regions.setEnabled(valid);
    bpm.setEnabled(valid); compensation.setEnabled(valid); monophonic.setEnabled(valid);
    save.setEnabled(valid && result.isObject() && result["status"].toString()!="error");
}
void LessonPanel::saveHistory(bool erase) {
    if(!erase && (!result.isObject() || result["status"].toString()=="error")) return;
    PracticeHistoryCommand command(result,erase); const bool ok=command.execute(project);
    status.setText(ok?(erase?"Local history deleted (cannot Undo).":"Attempt saved locally; no recording retained."):juce::String(command.getResultMessage()),juce::dontSendNotification);
}
void LessonPanel::paint(juce::Graphics& g) {
    auto area=juce::Rectangle<int>(12,398,getWidth()-24,40); const double beat=engine.getPlayheadBeats();
    for(int note=40;note<=84;++note) {
        const int width=area.getWidth()/45; auto key=juce::Rectangle<int>(area.getX()+(note-40)*width,area.getY(),width-1,area.getHeight());
        bool playing=false; if(engine.isPlaying()) for(const auto& n:lesson.notes) if(n.pitch==note && beat>=n.startBeat && beat<n.startBeat+n.lengthBeats) playing=true;
        const bool black=juce::MidiMessage::isMidiNoteBlack(note); if(black) key.setHeight(28);
        g.setColour(playing?juce::Colours::orange:(black?juce::Colours::black:juce::Colours::lightgrey)); g.fillRect(key);
        if(note%12==0 || playing){g.setColour(playing || !black?juce::Colours::black:juce::Colours::white);g.drawText(juce::MidiMessage::getMidiNoteName(note,true,true,4),key,juce::Justification::centred);}
    }
}

}


