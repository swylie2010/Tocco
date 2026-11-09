// ControlWorkflowCases.inc -- included ONCE, by ControlWorkflows.cpp, after its
// helpers. Every case below states, in its `expected` text, what a person would
// hear; the check compares against that statement. A case's negative
// counterpart (s.planted) cuts exactly the route the case claims to prove.
//
// Positions used below (fixture song, 120 BPM):
//   Melody A4 beats 0-4, C5 beats 4-8 | Second E5 beats 8-12
//   Takes region beats 12-16 (A4 take active, C5 take below) | Keys empty
//   Section "Verse" beats 0-8

namespace MusiqueBox {
namespace {

using Access = ControlWorkflowAccess;
constexpr float kA4 = 440.0f;
constexpr float kE5 = 659.26f;
constexpr ControlPressStatus kPassed = ControlPressStatus::passed;

// --- Transport and panels (checked another way) ---------------------------

void judgeToggle(CaseState& s, const std::string& key, const std::function<std::string()>& read)
{
    s.row.before = read();
    if (s.planted) Access::severPublishedControl(s.ui(), key);
    const auto before = s.row.before;
    const auto result = s.ui().pressControlByName(key, [&] { return read() != before; }, true);
    s.row.after = read();
    s.row.passed = result.status == kPassed;
    s.row.failure = pressText(result);
}

void playAndStop(CaseState& s)
{
    s.row.interaction = "Clicked Play, then Stop";
    s.row.expected = "The song plays after Play and stops after Stop";
    auto& engine = *s.run.engine;
    s.row.before = engine.isPlaying() ? "Playing" : "Stopped";
    if (s.planted) Access::severPublishedControl(s.ui(), "play_btn");
    const auto play = s.ui().pressControlByName("play_btn", [&] { return engine.isPlaying(); }, true);
    const auto stop = s.ui().pressControlByName("stop_btn", [&] { return !engine.isPlaying(); }, true);
    s.row.after = engine.isPlaying() ? "Playing" : "Stopped";
    s.row.passed = play.status == kPassed && stop.status == kPassed;
    s.row.failure = s.row.passed ? "" : pressText(play) + " " + pressText(stop);
}

void metronome(CaseState& s)
{
    s.row.interaction = "Clicked the metronome button";
    s.row.expected = "The click switches on";
    judgeToggle(s, "metronome_btn", [&] { return std::string(s.song().metronomeEnabled ? "Click on" : "Click off"); });
}

void countIn(CaseState& s)
{
    s.row.interaction = "Clicked the Count-In button once";
    s.row.expected = "Count-in switches on and keeps its bar length";
    const int bars = s.song().countInBars;
    judgeToggle(s, "count_in_btn", [&] {
        return std::string(s.song().countInEnabled ? "Count-in on, " : "Count-in off, ")
             + std::to_string(s.song().countInBars) + " bar(s)";
    });
    if (s.row.passed && s.song().countInBars != bars) {
        s.row.passed = false;
        s.row.failure = "the bar length changed on an ordinary click";
    }
}

void mixerPanel(CaseState& s)
{
    s.row.interaction = "Clicked the Mixer button";
    s.row.expected = "The mixer column opens";
    judgeToggle(s, "mixer_toggle_btn", [&] { return std::string(s.ui().mixerPanelVisibleForTest() ? "Mixer shown" : "Mixer hidden"); });
}

void punchMenu(CaseState& s)
{
    s.row.interaction = "Chose Playback > Toggle Punch In/Out";
    s.row.expected = "Punch switches on";
    const bool before = s.song().punchEnabled;
    s.row.before = before ? "Punch on" : "Punch off";
    if (s.planted) if (auto* cb = Access::menuCallbacks(s.ui())) cb->togglePunch = nullptr;
    const auto result = s.ui().selectMenuItemByCommand(AppMenuBarModel::kPlaybackTogglePunch,
        "Toggle Punch In/Out", [&] { return s.song().punchEnabled != before; }, true);
    s.row.after = s.song().punchEnabled ? "Punch on" : "Punch off";
    s.row.passed = result.status == kPassed;
    s.row.failure = pressText(result);
}

// --- Mixer (heard) ---------------------------------------------------------

std::string openMixer(CaseState& s)
{
    if (s.ui().mixerPanelVisibleForTest()) return {};
    return pressText(s.ui().pressControlByName("mixer_toggle_btn",
        [&] { return s.ui().mixerPanelVisibleForTest(); }, true));
}

void masterFader(CaseState& s)
{
    s.row.interaction = "Dragged the master fader down 6 dB";
    s.row.expected = "The whole song is 6 dB quieter (+/- 0.25)";
    if (auto why = openMixer(s); !why.empty()) { s.finish({}, false, why); return; }
    if (s.planted) Access::severPublishedControl(s.ui(), "master_gain");
    const float target = s.song().masterVolumeDb - 6.0f;
    judgePeakChange(s, 0.0, 4.0, {}, -6.0f, [&] {
        return pressText(s.ui().dragSliderToValueByName("master_gain", target,
            [&] { return std::abs(s.song().masterVolumeDb - target) < 0.11f; }, true));
    });
}

std::string dragTrackFader(CaseState& s, const std::string& trackId, float deltaDb)
{
    auto* track = s.track(trackId);
    if (!track) return "the track " + trackId + " is missing";
    const float target = track->volumeDb + deltaDb;
    return pressText(s.ui().dragSliderToValueByName("track." + trackId + ".gain", target, [&] {
        auto* now = s.track(trackId);
        return now && std::abs(now->volumeDb - target) < 0.11f;
    }, true));
}

void cutHeader(CaseState& s, const std::string& trackId, const std::function<void(TrackHeaderComponent&)>& cut)
{
    if (auto* tile = Access::header(s.ui(), trackId)) cut(*tile);
}

void trackFader(CaseState& s)
{
    s.row.interaction = "Dragged the Melody track fader down 6 dB";
    s.row.expected = "The melody is 6 dB quieter (+/- 0.25)";
    if (s.planted) cutHeader(s, kMelody, [](auto& t) {
        t.onVolumeChanged = nullptr; t.onVolumeDragEnded = nullptr; t.onVolumeDragStarted = nullptr; });
    judgePeakChange(s, 0.0, 4.0, {}, -6.0f, [&] { return dragTrackFader(s, kMelody, -6.0f); });
}

void trackMute(CaseState& s)
{
    s.row.interaction = "Clicked the Melody track's mute chip";
    s.row.expected = "The melody goes silent";
    if (s.planted) cutHeader(s, kMelody, [](auto& t) { t.onMuteToggled = nullptr; });
    judgeSilenced(s, 0.0, 4.0, {}, [&] {
        return pressText(s.ui().pressControlByName(std::string("track.") + kMelody + ".mute",
            [&] { auto* t = s.track(kMelody); return t && t->isMuted; }, true));
    });
}

void trackSolo(CaseState& s)
{
    s.row.interaction = "Clicked the Second track's solo chip";
    s.row.expected = "Only the Second track plays, so the melody's bar goes silent";
    if (s.planted) cutHeader(s, kSecond, [](auto& t) { t.onSoloToggled = nullptr; });
    judgeSilenced(s, 0.0, 4.0, {}, [&] {
        return pressText(s.ui().pressControlByName(std::string("track.") + kSecond + ".solo",
            [&] { auto* t = s.track(kSecond); return t && t->isSoloed; }, true));
    });
}

void masterMute(CaseState& s)
{
    s.row.interaction = "Clicked the master mute button";
    s.row.expected = "The whole song goes silent";
    if (auto why = openMixer(s); !why.empty()) { s.finish({}, false, why); return; }
    if (s.planted) Access::severPublishedControl(s.ui(), "master_mute");
    judgeSilenced(s, 0.0, 4.0, {}, [&] {
        return pressText(s.ui().pressControlByName("master_mute", [&] { return true; }, true));
    });
}

void tempo(CaseState& s)
{
    s.row.interaction = "Dragged the tempo from 120 to 90 BPM";
    s.row.expected = "The first two bars take 4/3 as long and still sound";
    if (s.planted) Access::severPublishedControl(s.ui(), "tempo_slider");
    const auto before = s.run.hear(0.0, 8.0);
    s.row.before = describe(before) + ", " + std::to_string(before.level.durationSeconds) + " s";
    const auto press = pressText(s.ui().dragSliderToValueByName("tempo_slider", 90.0,
        [&] { return std::abs(s.song().bpm - 90.0) < 0.11; }, true));
    const auto after = s.run.hear(0.0, 8.0);
    const double ratio = before.level.durationSeconds > 0.0 ? after.level.durationSeconds / before.level.durationSeconds : 0.0;
    s.finish(after, press.empty() && !after.level.silent && std::abs(ratio - 4.0 / 3.0) <= 0.02,
             press.empty() ? "length ratio " + std::to_string(ratio) : press);
    s.row.after += ", " + std::to_string(after.level.durationSeconds) + " s";
}

// --- Edit menu (heard) -----------------------------------------------------

std::string menuUndo(CaseState& s, float expectedVolumeDb)
{
    return pressText(s.ui().selectMenuItemByCommand(AppMenuBarModel::kEditUndo, "Undo", [&] {
        auto* t = s.track(kMelody); return t && std::abs(t->volumeDb - expectedVolumeDb) < 0.11f; }, true));
}

void undoMenu(CaseState& s)
{
    s.row.interaction = "Lowered the Melody fader 6 dB, then chose Edit > Undo";
    s.row.expected = "The melody comes back up 6 dB (+/- 0.25)";
    if (auto why = dragTrackFader(s, kMelody, -6.0f); !why.empty()) { s.finish({}, false, "setup: " + why); return; }
    if (s.planted) if (auto* cb = Access::menuCallbacks(s.ui())) cb->undo = nullptr;
    judgePeakChange(s, 0.0, 4.0, {}, 6.0f, [&] { return menuUndo(s, 0.0f); });
}

void redoMenu(CaseState& s)
{
    s.row.interaction = "Lowered the Melody fader, undid it, then chose Edit > Redo";
    s.row.expected = "The melody drops 6 dB again (+/- 0.25)";
    auto why = dragTrackFader(s, kMelody, -6.0f);
    if (why.empty()) why = menuUndo(s, 0.0f);
    if (!why.empty()) { s.finish({}, false, "setup: " + why); return; }
    if (s.planted) if (auto* cb = Access::menuCallbacks(s.ui())) cb->redo = nullptr;
    judgePeakChange(s, 0.0, 4.0, {}, -6.0f, [&] {
        return pressText(s.ui().selectMenuItemByCommand(AppMenuBarModel::kEditRedo, "Redo", [&] {
            auto* t = s.track(kMelody); return t && std::abs(t->volumeDb + 6.0f) < 0.11f; }, true));
    });
}

// --- Regions on the arrangement (heard) ------------------------------------

bool regionExists(CaseState& s, const std::string& id) { return findRegion(s.song(), id).second != nullptr; }

void deleteRegion(CaseState& s)
{
    s.row.interaction = "Clicked the A4 region, pressed Delete";
    s.row.expected = "Bar 1 of the melody goes silent; bar 2 (C5) still plays";
    judgeSilenced(s, 0.0, 4.0, {}, [&] {
        // Negative counterpart: the click lands on empty lane, so no region is selected.
        // (Until 2026-09-16 Delete then removed the whole selected TRACK; it now does
        // nothing. The bar-2 check below still tells "one region" from "everything".)
        clickOnArrangement(s.ui(), pointInRow(s, kMelody, s.planted ? 30.0 : 2.0, 0.72f));
        s.ui().keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
        return regionExists(s, "rgn_a4") ? std::string("the region is still there") : std::string();
    });
    const auto bar2 = s.run.hear(4.0, 8.0);
    if (s.row.passed && !pitchIs(bar2, kA4, 3.0)) {
        s.row.passed = false;
        s.row.failure = "more than the region went: bar 2 is " + describe(bar2);
    }
}

void splitWithScissors(CaseState& s)
{
    s.row.interaction = "Scissors on, clicked the A4 region at beat 2, scissors off, deleted the right half";
    s.row.expected = "Beats 2-4 go silent while beats 0-2 still play A4";
    const auto keepBefore = s.run.hear(0.0, 2.0);
    if (s.planted) Access::severPublishedControl(s.ui(), "scissors_btn");
    judgeSilenced(s, 2.0, 4.0, {}, [&] {
        const auto on = pressText(s.ui().pressControlByName("scissors_btn", [] { return true; }, true));
        clickOnArrangement(s.ui(), pointInRow(s, kMelody, 2.0, 0.72f));
        s.ui().pressControlByName("scissors_btn", [] { return true; }, true);
        clickOnArrangement(s.ui(), pointInRow(s, kMelody, 3.0, 0.72f));
        s.ui().keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
        return on;
    });
    const auto kept = s.run.hear(0.0, 2.0);
    if (s.row.passed && !pitchIs(kept, keepBefore.level.pitchHz, 0.0)) {
        s.row.passed = false;
        s.row.failure = "beats 0-2 no longer play A4: " + describe(kept);
    }
}

void moveRegion(CaseState& s)
{
    s.row.interaction = "Dragged the E5 region from beat 8 to beat 16";
    s.row.expected = "E5 now sounds at beats 16-20 and beats 8-12 are silent";
    s.row.before = describe(s.run.hear(8.0, 12.0)) + " at 8-12; " + describe(s.run.hear(16.0, 20.0)) + " at 16-20";
    const double to = s.planted ? 10.0 : 18.0;  // negative counterpart: zero distance
    dragOnArrangement(s.ui(), pointInRow(s, kSecond, 10.0, 0.72f), pointInRow(s, kSecond, to, 0.72f));
    const auto moved = s.run.hear(16.0, 20.0), left = s.run.hear(8.0, 12.0);
    const bool ok = pitchIs(moved, kE5, 0.0) && left.rendered && left.level.silent;
    s.finish(moved, ok, "heard " + describe(moved) + " at 16-20 and " + describe(left) + " at 8-12");
    s.row.after += " at 16-20; " + describe(left) + " at 8-12";
}

void trimRegionEnd(CaseState& s)
{
    s.row.interaction = "Dragged the right edge of the E5 region from beat 12 to beat 10";
    s.row.expected = "Beats 10-12 go silent; E5 still starts at beat 8 (beats 6-8 stay silent)";
    s.row.before = describe(s.run.hear(8.0, 10.0, kSecond)) + " at 8-10; " + describe(s.run.hear(10.0, 12.0, kSecond)) + " at 10-12";
    // The trim zone is the region's last 8 px; the negative counterpart grabs 16 px in (a move).
    const float grabX = Access::xForBeat(s.ui(), 12.0) - (s.planted ? 16.0f : 3.0f);
    auto from = pointInRow(s, kSecond, 12.0, 0.72f);
    from.x = grabX;
    const auto to = juce::Point<float>(grabX - Access::widthForBeats(s.ui(), 2.0), from.y);
    dragOnArrangement(s.ui(), from, to);
    // Only the Second track: the melody's own C5 plays at beats 4-8.
    const auto early = s.run.hear(6.0, 8.0, kSecond), kept = s.run.hear(8.0, 10.0, kSecond), cut = s.run.hear(10.0, 12.0, kSecond);
    const bool ok = early.level.silent && pitchIs(kept, kE5, 0.0) && cut.rendered && cut.level.silent;
    s.finish(cut, ok, "6-8 " + describe(early) + ", 8-10 " + describe(kept) + ", 10-12 " + describe(cut));
}

void regionGain(CaseState& s)
{
    s.row.interaction = "Dragged the E5 region's gain line up to 81% of the region height";
    // The line is drawn at gain/2 of the height, so 81.25% up means gain 1.625.
    const float expectedDb = static_cast<float>(20.0 * std::log10(1.625));
    s.row.expected = "E5 is " + std::to_string(expectedDb) + " dB louder (+/- 0.25)";
    judgePeakChange(s, 8.0, 12.0, {}, expectedDb, [&] {
        const auto from = pointInRow(s, kSecond, 10.0, 0.5f);
        dragOnArrangement(s.ui(), from, s.planted ? from : pointInRow(s, kSecond, 10.0, 0.1875f));
        return std::string();
    });
}

void takeSelection(CaseState& s)
{
    s.row.interaction = "Clicked the lower take lane (C5) of the expanded takes region";
    s.row.expected = "Beats 12-16 now play C5, three semitones above the A4 take";
    const auto before = s.run.hear(12.0, 16.0);
    s.row.before = describe(before);
    clickOnArrangement(s.ui(), pointInRow(s, kTakes, 14.0, s.planted ? 0.25f : 0.75f));
    const auto after = s.run.hear(12.0, 16.0);
    s.finish(after, pitchIs(before, kA4, 0.0) && pitchIs(after, kA4, 3.0),
             "heard " + describe(before) + " then " + describe(after));
}

// --- Arrangement lanes (heard) ---------------------------------------------

void moveSection(CaseState& s)
{
    s.row.interaction = "Dragged the Verse section (beats 0-8) to start at beat 16";
    s.row.expected = "The melody A4 then C5 now plays at beats 16-24, and beats 0-8 are silent";
    auto geometry = s.ui().collectGeometries();
    if (!geometry.contains("sec_verse")) { s.finish({}, false, "the Verse section is not on screen"); return; }
    const auto& r = geometry["sec_verse"];
    const float y = r[1] + r[3] * 0.5f;
    // Negative counterpart: the same drag on empty section lane (creates a section, moves nothing).
    const double from = s.planted ? 30.0 : 4.0;
    s.row.before = describe(s.run.hear(0.0, 4.0)) + "; " + describe(s.run.hear(4.0, 8.0));
    dragOnArrangement(s.ui(), {Access::xForBeat(s.ui(), from), y}, {Access::xForBeat(s.ui(), from + 16.0), y});
    const auto a = s.run.hear(16.0, 20.0), c = s.run.hear(20.0, 24.0), old = s.run.hear(0.0, 8.0);
    const bool ok = pitchIs(a, kA4, 0.0) && pitchIs(c, kA4, 3.0) && old.rendered && old.level.silent;
    s.finish(a, ok, "16-20 " + describe(a) + ", 20-24 " + describe(c) + ", 0-8 " + describe(old));
    s.row.after += "; " + describe(c) + "; old place " + describe(old);
}

void automationPoint(CaseState& s)
{
    s.row.interaction = "Turned on automation, double-clicked the Melody lane near its bottom at beat 0";
    s.row.expected = "The melody's volume drops by at least 20 dB";
    const auto before = s.run.hear(0.0, 4.0);
    s.row.before = describe(before);
    const auto on = pressText(s.ui().pressControlByName("automation_btn", [&] { return s.ui().isAutomationModeActive(); }, true));
    const auto& lane = s.planted ? kSecond : kMelody;  // negative counterpart: the wrong lane
    auto at = pointInRow(s, lane, 0.0, 0.0f);
    at.y = Access::rowTopY(s.ui(), trackIndex(s.song(), lane)) + s.song().tracks[static_cast<size_t>(trackIndex(s.song(), lane))].rowHeight - 12.0f;
    at.x += 2.0f;
    s.ui().mouseDoubleClick(mouseAt(s.ui(), at, juce::ModifierKeys::leftButtonModifier, 2));
    const auto after = s.run.hear(0.0, 4.0);
    const bool ok = on.empty() && before.rendered && after.rendered
        && (after.level.silent || after.level.peakDbFS <= before.level.peakDbFS - 20.0f);
    s.finish(after, ok, on.empty() ? "the melody fell only to " + describe(after) : on);
}

void dropLoop(CaseState& s)
{
    s.row.interaction = "Dropped a loop file from the library onto the Second track at beat 16";
    s.row.expected = "Beats 16-20 play the loop's E5, where there was silence";
    const auto folder = juce::File(s.song().projectFilePath).getParentDirectory().getChildFile("media");
    auto loop = folder.getChildFile("loop_e5_tone.wav");
    if (s.planted) {  // negative counterpart: a malformed asset with a sound file's name
        loop = folder.getChildFile("broken_loop.wav");
        loop.replaceWithText("this is not audio");
    }
    const auto before = s.run.hear(16.0, 20.0, kSecond);
    s.row.before = describe(before);
    const auto at = pointInRow(s, kSecond, 16.0, 0.5f);
    juce::DragAndDropTarget::SourceDetails details("loop_file:" + loop.getFullPathName(),
        s.ui().getLoopBrowserPanel(), at.toInt());
    s.ui().itemDragMove(details);
    s.ui().itemDropped(details);
    const auto after = s.run.hear(16.0, 20.0, kSecond);
    s.finish(after, before.level.silent && pitchIs(after, kE5, 0.0), "heard " + describe(after));
}

// --- Freeze (heard) ----------------------------------------------------------

std::string clickFreezeChip(CaseState& s, const std::string& trackId, bool expectFrozen)
{
    auto* tile = Access::header(s.ui(), trackId);
    if (!tile) return "no header tile for " + trackId;
    if (s.planted) tile->onFreezeToggled = nullptr;
    Access::click(tile->freezeChipForTest());
    auto* track = s.track(trackId);
    return track && track->isFrozen == expectFrozen ? std::string()
        : std::string("the track is ") + (track && track->isFrozen ? "frozen" : "not frozen");
}

void judgeUnchangedSound(CaseState& s, const Heard& before, const std::string& press)
{
    const auto after = s.run.hear(0.0, 4.0);
    const bool same = pitchIs(after, before.level.pitchHz, 0.0)
        && std::abs(after.level.peakDbFS - before.level.peakDbFS) <= 0.25f;
    s.finish(after, press.empty() && same, press.empty() ? "the sound changed: " + describe(after) : press);
}

void freezeTrack(CaseState& s)
{
    s.row.interaction = "Clicked the Melody track's freeze chip";
    s.row.expected = "The track is frozen and sounds the same (+/- 0.25 dB, same pitch)";
    const auto before = s.run.hear(0.0, 4.0);
    s.row.before = describe(before);
    judgeUnchangedSound(s, before, clickFreezeChip(s, kMelody, true));
}

void unfreezeTrack(CaseState& s)
{
    s.row.interaction = "Froze the Melody track, then clicked its freeze chip again";
    s.row.expected = "The track is live again, forgets its frozen file, and sounds the same";
    const auto before = s.run.hear(0.0, 4.0);
    s.row.before = describe(before);
    const bool planted = std::exchange(s.planted, false);
    auto press = clickFreezeChip(s, kMelody, true);
    s.planted = planted;
    if (!press.empty()) { s.finish({}, false, "setup: " + press); return; }
    press = clickFreezeChip(s, kMelody, false);
    if (auto* t = s.track(kMelody); press.empty() && t && !t->frozenFileReference.empty())
        press = "the frozen file is still referenced";
    judgeUnchangedSound(s, before, press);
}

// --- Recording (recorded content) --------------------------------------------

void feedInput(AudioEngine& engine, double hz, double seconds)
{
    constexpr int block = 512;
    juce::AudioBuffer<float> input(2, block), output(2, block);
    juce::MidiBuffer midi;
    double phase = 0.0;
    const int blocks = static_cast<int>(std::ceil(seconds * kRate / block));
    for (int b = 0; b < blocks; ++b) {
        for (int i = 0; i < block; ++i, phase += juce::MathConstants<double>::twoPi * hz / kRate) {
            const float v = hz > 0.0 ? 0.5f * static_cast<float>(std::sin(phase)) : 0.0f;
            input.setSample(0, i, v);
            input.setSample(1, i, v);
        }
        output.clear();
        midi.clear();
        engine.processBlock(input, output, midi);
        juce::Thread::sleep(1);  // lets the recording writer drain its FIFO, as a sound card's pace would
    }
}

const Region* regionStartingAt(CaseState& s, const std::string& trackId, double beat)
{
    if (auto* t = s.track(trackId))
        for (const auto& r : t->regions)
            if (std::abs(r.startBeat - beat) < 0.05) return &r;
    return nullptr;
}

std::string startRecordingOn(CaseState& s, const std::string& trackId)
{
    auto* tile = Access::header(s.ui(), trackId);
    if (!tile) return "no header tile for " + trackId;
    Access::click(tile->mArmChipForTest());
    // A real window hands edits (like "armed") to the engine on its 60 Hz
    // refresh; this hidden window runs no timer, so it takes that one tick here.
    s.ui().timerCallback();
    s.run.engine->setPlayheadBeats(24.0);
    return pressText(s.ui().pressControlByName("record_btn", [&] { return s.run.engine->isRecording(); }, true));
}

Heard decodeSpan(const juce::File& file, double fromSec, double toSec);  // defined with the export cases

Heard decode(const juce::File& file) { return decodeSpan(file, 0.0, -1.0); }

void recordAudio(CaseState& s)
{
    s.row.interaction = "Armed the Second track, pressed Record at beat 24, fed 1 s of 330 Hz input, pressed Record";
    s.row.expected = "A new take at beat 24 whose file holds 1.0 s (+/- 0.05) of 330 Hz";
    s.row.before = "No region at beat 24";
    auto press = startRecordingOn(s, kSecond);
    // Negative counterpart: an input that delivers nothing.
    if (press.empty()) feedInput(*s.run.engine, 330.0, s.planted ? 0.0 : 1.0);
    const auto stop = pressText(s.ui().pressControlByName("record_btn", [&] { return !s.run.engine->isRecording(); }, true));
    if (press.empty()) press = stop;
    const auto* take = regionStartingAt(s, kSecond, 24.0);
    if (!take) { s.finish({}, false, press.empty() ? "no region was recorded at beat 24" : press); return; }
    const auto heard = decode(resolveAssetPath(take->fileReference, s.song()));
    const bool ok = press.empty() && pitchIs(heard, 330.0f, 0.0) && std::abs(heard.level.durationSeconds - 1.0) <= 0.05;
    s.finish(heard, ok, "recorded file: " + describe(heard) + ", " + std::to_string(heard.level.durationSeconds) + " s");
    s.row.after += ", " + std::to_string(heard.level.durationSeconds) + " s";
}

void recordMidi(CaseState& s)
{
    s.row.interaction = "Armed the Keys track, pressed Record at beat 24, played A4 (note 69) for 1 s, pressed Record";
    s.row.expected = "A new MIDI region holding note 69 that plays A4";
    s.row.before = "No region at beat 24";
    auto press = startRecordingOn(s, kKeys);
    if (press.empty()) {
        feedInput(*s.run.engine, 0.0, 0.25);
        if (!s.planted) s.ui().handleIncomingMidiMessage(nullptr, juce::MidiMessage::noteOn(1, 69, 0.8f));
        feedInput(*s.run.engine, 0.0, 1.0);
        if (!s.planted) s.ui().handleIncomingMidiMessage(nullptr, juce::MidiMessage::noteOff(1, 69));
        feedInput(*s.run.engine, 0.0, 0.25);
    }
    const auto stop = pressText(s.ui().pressControlByName("record_btn", [&] { return !s.run.engine->isRecording(); }, true));
    if (press.empty()) press = stop;
    const Region* found = nullptr;
    auto* keys = s.track(kKeys);
    if (keys) for (const auto& r : keys->regions) if (!r.midiNotes.empty()) found = &r;
    if (!found) {
        const auto state = std::string(" (Keys armed: ") + (keys && keys->isArmed ? "yes" : "no")
            + ", regions on Keys: " + std::to_string(keys ? keys->regions.size() : 0) + ")";
        s.finish({}, false, (press.empty() ? "no MIDI region was recorded" : press) + state);
        return;
    }
    const bool note69 = found->midiNotes.front().pitch == 69;
    const auto heard = s.run.hear(found->startBeat, found->startBeat + std::max(2.0, found->lengthBeats), kKeys);
    s.finish(heard, press.empty() && note69 && pitchIs(heard, kA4, 0.0),
             "note " + std::to_string(found->midiNotes.front().pitch) + ", heard " + describe(heard));
}

// --- Saving and reopening (heard) ---------------------------------------------

void saveThenOpenRecent(CaseState& s)
{
    s.row.interaction = "Lowered Melody 6 dB, chose File > Save Project, closed the window, reopened it from File > Open Recent";
    s.row.expected = "The reopened song plays the melody 6 dB quieter than before the change (+/- 0.25)";
    const auto original = s.run.hear(0.0, 4.0);
    s.row.before = describe(original);
    auto press = dragTrackFader(s, kMelody, -6.0f);
    if (s.planted) if (auto* cb = Access::menuCallbacks(s.ui())) cb->saveProject = nullptr;
    const juce::File song(s.song().projectFilePath);
    const auto stamp = song.getLastModificationTime();
    juce::Thread::sleep(20);
    if (press.empty())
        press = pressText(s.ui().selectMenuItemByCommand(AppMenuBarModel::kFileSave, "Save Project",
            [&] { return song.getLastModificationTime() != stamp; }, true));
    s.run.reopenEmptyWindow();
    const auto* cb = Access::menuCallbacks(s.ui());
    const auto recent = cb && cb->getRecentFiles ? cb->getRecentFiles() : juce::StringArray();
    const auto opened = recent.isEmpty() ? std::string("Open Recent is empty")
        : pressText(s.ui().selectMenuItemByCommand(1000, recent[0], [&] { return !s.song().tracks.empty(); }, true));
    const auto after = s.run.hear(0.0, 4.0);
    const float delta = after.level.peakDbFS - original.level.peakDbFS;
    const bool ok = press.empty() && opened.empty() && std::abs(delta + 6.0f) <= 0.25f;
    s.finish(after, ok, press.empty() ? (opened.empty() ? "reopened change " + std::to_string(delta) + " dB" : opened) : press);
}

void saveAsElsewhere(CaseState& s)
{
    s.row.interaction = "Save As into another folder (after its folder picker), moved the original sounds away, opened the copy (after its file picker)";
    s.row.expected = "The copy plays the same A4 at the same level without the original folder";
    const auto before = s.run.hear(0.0, 4.0);
    s.row.before = describe(before);
    const auto caseFolder = juce::File(s.song().projectFilePath).getParentDirectory();
    auto copy = caseFolder.getChildFile("elsewhere").getChildFile("copy.tocco");
    if (s.planted) {  // negative counterpart: a destination whose "folder" is a file
        caseFolder.getChildFile("not_a_folder").replaceWithText("x");
        copy = caseFolder.getChildFile("not_a_folder").getChildFile("copy.tocco");
    } else {
        copy.getParentDirectory().createDirectory();
    }
    const bool saved = s.ui().saveProjectTo(copy);
    // Close first: an open engine may still hold the original sounds.
    s.run.reopenEmptyWindow();
    if (!caseFolder.getChildFile("media").moveFileTo(caseFolder.getChildFile("media_moved_away"))) {
        s.finish({}, false, "setup: the original sounds could not be moved away");
        return;
    }
    const bool opened = saved && s.ui().loadProjectFromFile(copy);
    const auto after = s.run.hear(0.0, 4.0);
    const bool same = pitchIs(after, before.level.pitchHz, 0.0)
        && std::abs(after.level.peakDbFS - before.level.peakDbFS) <= 0.25f;
    s.finish(after, saved && opened && same,
             !saved ? "Save As reported failure" : !opened ? "the copy did not open" : "the copy sounds different");
}

// --- Named versions (heard, multi-step: the save and restore are jobs) --------

std::vector<ControlWorkflowStep> versionRestore(std::shared_ptr<CaseState> state)
{
    auto& s = *state;
    s.row.interaction = "Saved a named version (after its name box), lowered Melody 6 dB, restored the version (after its confirmation)";
    s.row.expected = "The melody comes back up 6 dB (+/- 0.25)";
    return {
        [state] {
            state->ui().startSaveNamedVersion("Before the fader", "Control check");
            return true;
        },
        [state] {
            const auto list = listVersions(versionStoreFolder(state->song()));
            if (list.versions.empty()) {
                // The save is a job; when it fails, Tocco says so on the status line.
                const auto said = state->ui().getStatusText().toStdString();
                if (said.find("The version was not saved") == std::string::npos) return false;
                state->finish({}, false, said);
                state->stopped = true;
                return true;
            }
            state->text = state->planted ? "v9999" : list.versions.back().id;  // negative: a version that does not exist
            return true;
        },
        [state] {
            if (state->stopped) return true;
            if (auto why = dragTrackFader(*state, kMelody, -6.0f); !why.empty()) {
                state->finish({}, false, "setup: " + why);
                return true;
            }
            state->before = state->run.hear(0.0, 4.0);
            state->row.before = describe(state->before);
            state->deadlineMs = juce::Time::currentTimeMillis() + 20000;
            state->ui().startRestoreVersion(state->text);
            return true;
        },
        [state] {
            if (state->stopped) return true;
            auto* t = state->track(kMelody);
            const bool restored = t && std::abs(t->volumeDb) < 0.11f;
            if (!restored && juce::Time::currentTimeMillis() < state->deadlineMs) return false;
            const auto after = state->run.hear(0.0, 4.0);
            const float delta = after.level.peakDbFS - state->before.level.peakDbFS;
            state->finish(after, restored && std::abs(delta - 6.0f) <= 0.25f,
                          restored ? "restored change " + std::to_string(delta) + " dB" : "the version was not restored within 20 s");
            return true;
        }};
}

// --- Exporting and background jobs (multi-step: exports are jobs) -------------

constexpr float kC5 = 523.25f;

juce::File caseFolder(CaseState& s) { return juce::File(s.song().projectFilePath).getParentDirectory(); }

/** Decodes [fromSec, toSec) of a file; toSec < 0 means "to the end". */
Heard decodeSpan(const juce::File& file, double fromSec, double toSec)
{
    Heard heard;
    juce::AudioFormatManager formats;
    MusiqueBox::registerToccoFormats(formats);
    std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
    if (!reader) { heard.error = "could not open " + file.getFullPathName().toStdString(); return heard; }
    const auto first = static_cast<juce::int64>(fromSec * reader->sampleRate);
    const auto end = toSec < 0.0 ? reader->lengthInSamples
                                 : std::min(reader->lengthInSamples, static_cast<juce::int64>(toSec * reader->sampleRate));
    if (end <= first) { heard.error = "the file is shorter than " + std::to_string(toSec) + " s"; return heard; }
    juce::AudioBuffer<float> audio(static_cast<int>(reader->numChannels), static_cast<int>(end - first));
    reader->read(&audio, 0, audio.getNumSamples(), first, true, true);
    heard.rendered = true;
    heard.level = AudioMeasurementCalculator::compute(audio, reader->sampleRate, 0.0, "equal_temperament",
        nullptr, 262144, MeasurementStages::Level | MeasurementStages::Pitch);
    return heard;
}

/** True once the job has stopped waiting or running; `job` then holds its outcome. */
bool jobFinished(const std::string& jobId, Job& job)
{
    return JobQueue::getSharedJobQueue().getJob(jobId, job)
        && job.status != JobStatus::Queued && job.status != JobStatus::Running;
}

std::string jobOutcome(const Job& job)
{
    return "the job ended " + jobStatusToString(job.status) + (job.error.empty() ? "" : ": " + job.error);
}

std::vector<ControlWorkflowStep> exportAudio(std::shared_ptr<CaseState> state)
{
    auto& s = *state;
    s.row.interaction = "File > Export Audio, beats 0-8 as WAV (after its settings dialog and file picker)";
    s.row.expected = "A 4.0 s WAV: A4 in its first 2 s, C5 in its last 2 s";
    s.row.before = "No exported file";
    const auto file = caseFolder(s).getChildFile("export").getChildFile("song.wav");
    return {
        [state, file] {
            file.getParentDirectory().createDirectory();
            const double from = state->planted ? 8.0 : 0.0;  // negative counterpart: the wrong range
            state->text = state->ui().startExportAudioTo(file, from, from + 8.0, kRate, 24, "wav", 256);
            return true;
        },
        [state, file] {
            Job job;
            if (!jobFinished(state->text, job)) return false;
            if (job.status != JobStatus::Done) { state->finish({}, false, jobOutcome(job)); return true; }
            const auto whole = decodeSpan(file, 0.0, -1.0);
            const auto head = decodeSpan(file, 0.0, 2.0), tail = decodeSpan(file, 2.0, 4.0);
            const double seconds = whole.level.durationSeconds;
            const bool ok = pitchIs(head, kA4, 0.0) && pitchIs(tail, kC5, 0.0) && std::abs(seconds - 4.0) <= 0.01;
            state->finish(whole, ok, "the file holds " + std::to_string(seconds) + " s; first 2 s " + describe(head)
                + "; last 2 s " + describe(tail));
            state->row.after = std::to_string(seconds) + " s; " + describe(head) + " then " + describe(tail);
            return true;
        }};
}

std::vector<ControlWorkflowStep> exportStems(std::shared_ptr<CaseState> state)
{
    auto& s = *state;
    s.row.interaction = "File > Export Stems, beats 0-12 as WAV (after its settings dialog and folder picker)";
    s.row.expected = "Melody.wav plays A4 then C5; Second.wav is silent for 4 s, then plays E5";
    s.row.before = "No stem files";
    auto folder = caseFolder(s).getChildFile("stems");
    if (s.planted) {  // negative counterpart: the chosen "folder" is really a file
        caseFolder(s).getChildFile("not_a_folder").replaceWithText("x");
        folder = caseFolder(s).getChildFile("not_a_folder").getChildFile("stems");
    }
    return {
        [state, folder] {
            state->text = state->ui().startExportStemsTo(folder, 0.0, 12.0, kRate, 24, "wav", 256);
            return true;
        },
        [state, folder] {
            Job job;
            if (!jobFinished(state->text, job)) return false;
            if (job.status != JobStatus::Done) { state->finish({}, false, jobOutcome(job)); return true; }
            const auto melody = folder.getChildFile("Melody.wav"), second = folder.getChildFile("Second.wav");
            const auto m1 = decodeSpan(melody, 0.0, 2.0), m2 = decodeSpan(melody, 2.0, 4.0);
            const auto quiet = decodeSpan(second, 0.0, 4.0), e5 = decodeSpan(second, 4.0, 6.0);
            const bool ok = pitchIs(m1, kA4, 0.0) && pitchIs(m2, kC5, 0.0)
                && quiet.rendered && quiet.level.silent && pitchIs(e5, kE5, 0.0);
            const auto heard = "Melody " + describe(m1) + " then " + describe(m2)
                + "; Second " + describe(quiet) + " then " + describe(e5);
            state->finish(e5, ok, heard);
            state->row.after = heard;
            return true;
        }};
}

/** Holds the one shared background worker so a job queued behind it is still
    waiting when the case acts. Lets go when the case's steps are destroyed, and
    by itself after 30 s (Rule 23). */
struct WorkerHold {
    std::shared_ptr<std::atomic<bool>> release = std::make_shared<std::atomic<bool>>(false);
    std::shared_ptr<std::atomic<bool>> holding = std::make_shared<std::atomic<bool>>(false);
    WorkerHold()
    {
        auto r = release;
        auto h = holding;
        JobQueue::getSharedJobQueue().enqueue("control_check_hold", "Check My Controls: holding the worker", 1,
            [r, h](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                h->store(true);
                const auto until = juce::Time::currentTimeMillis() + 30000;
                while (!r->load() && juce::Time::currentTimeMillis() < until) juce::Thread::sleep(2);
                return true;
            });
    }
    ~WorkerHold() { release->store(true); }
};

std::vector<ControlWorkflowStep> cancelJob(std::shared_ptr<CaseState> state)
{
    auto& s = *state;
    s.row.interaction = "After four earlier jobs finished, started Export Audio while the worker was busy, "
                        "opened the Jobs drawer and clicked Cancel on Export Audio";
    s.row.expected = "The export is cancelled and no file is written";
    s.row.before = "No exported file";
    const auto file = caseFolder(s).getChildFile("cancelled").getChildFile("song.wav");
    auto earlier = std::make_shared<std::vector<std::string>>();
    auto hold = std::make_shared<std::unique_ptr<WorkerHold>>();
    return {
        [earlier] {  // a session's history: work that already finished
            for (int i = 0; i < 4; ++i)
                earlier->push_back(JobQueue::getSharedJobQueue().enqueue("control_check_earlier", "Earlier work", 1,
                    [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) { return true; }));
            return true;
        },
        [earlier, hold] {
            Job job;
            for (const auto& id : *earlier) if (!jobFinished(id, job)) return false;
            *hold = std::make_unique<WorkerHold>();
            return true;
        },
        [state, file, hold] {
            if (!(*hold)->holding->load()) return false;
            file.getParentDirectory().createDirectory();
            state->text = state->ui().startExportAudioTo(file, 0.0, 8.0, kRate, 24, "wav", 256);
            auto* tray = ControlWorkflowAccess::jobTray(state->ui());
            if (!tray) { state->finish({}, false, "the window has no Jobs tray"); state->stopped = true; return true; }
            ControlWorkflowAccess::click(tray->drawerToggleButton());
            // Find and press in ONE step: the open drawer rebuilds its buttons 5 times a second.
            auto* cancel = tray->cancelButtonForJob(state->text);
            if (!cancel) {
                std::string listed;
                for (const auto& j : JobQueue::getSharedJobQueue().listJobs())
                    listed += (listed.empty() ? "" : ", ") + j.title + " (" + jobStatusToString(j.status) + ")";
                state->finish({}, false, "the Jobs drawer shows no Cancel for Export Audio; the session's jobs are: " + listed);
                state->stopped = true;
                return true;
            }
            if (state->planted) cancel->onClick = nullptr;  // negative counterpart: the button does nothing
            ControlWorkflowAccess::click(*cancel);
            (*hold)->release->store(true);
            return true;
        },
        [state, file] {
            if (state->stopped) return true;
            Job job;
            if (!jobFinished(state->text, job)) return false;
            const bool written = file.existsAsFile();
            state->row.after = jobStatusToString(job.status) + (written ? ", file written" : ", no file");
            state->row.passed = job.status == JobStatus::Cancelled && !written;
            state->row.failure = state->row.passed ? "" : "the export was not stopped: " + state->row.after;
            return true;
        }};
}

// --- Reviewing an AI option (checked another way) ------------------------------

juce::var turnMelodyDown(const ProjectState& song)
{
    auto* args = new juce::DynamicObject();
    args->setProperty("track_id", kMelody);
    args->setProperty("volume_db", -6.0);
    auto* op = new juce::DynamicObject();
    op->setProperty("command_name", "set_volume");
    op->setProperty("arguments", juce::var(args));
    juce::Array<juce::var> ops;
    ops.add(juce::var(op));
    auto* data = new juce::DynamicObject();
    data->setProperty("author", "Check My Controls");
    data->setProperty("source_revision", juce::String(focusedSongRevision(song)));
    data->setProperty("selection_revision", juce::String(focusedSelectionRevision(song)));
    data->setProperty("concern", "Test option");
    data->setProperty("explanation", "Turn the melody down 6 dB");
    data->setProperty("expected_effect", "A quieter melody");
    data->setProperty("range_start_beat", 0.0);
    data->setProperty("range_end_beat", 8.0);
    data->setProperty("allow_expanded_scope", true);
    data->setProperty("operations", ops);
    return juce::var(data);
}

void rejectOption(CaseState& s)
{
    s.row.interaction = "Selected the A4 region, an option to turn the melody down 6 dB arrived, chose "
                        "Review musical options... from the region menu, clicked Reject";
    s.row.expected = "The option leaves the list and the melody keeps its level";
    clickOnArrangement(s.ui(), pointInRow(s, kMelody, 2.0, 0.72f));
    auto& workspace = CollaborationWorkspace::instance();
    const auto offered = workspace.submit(s.song(), turnMelodyDown(s.song()));
    if (!offered) { s.finish({}, false, "setup: the option was refused: " + offered.error); return; }
    const auto id = offered.data.getProperty("proposal_id", "").toString().toStdString();
    const auto before = s.run.hear(0.0, 4.0);
    s.row.before = describe(before) + "; 1 option waiting";
    ControlWorkflowAccess::regionMenuChoice(s.ui(), 306, "rgn_a4", kMelody);
    auto* panel = ControlWorkflowAccess::collaborationPanel(s.ui());
    if (!panel) { s.finish({}, false, "the review window did not open"); return; }
    if (s.planted) panel->rejectButton().onClick = nullptr;  // negative counterpart
    ControlWorkflowAccess::click(panel->rejectButton());
    const auto said = panel->statusText().toStdString();
    ControlWorkflowAccess::closeCollaborationWindow(s.ui());
    const auto waiting = workspace.listIdsFor(s.song());
    const bool gone = std::find(waiting.begin(), waiting.end(), id) == waiting.end();
    const auto after = s.run.hear(0.0, 4.0);
    const bool same = std::abs(after.level.peakDbFS - before.level.peakDbFS) <= 0.25f;
    s.finish(after, gone && same, !gone ? "the option is still waiting (window said: " + said + ")" : "the melody level changed");
    s.row.after += gone ? "; no option waiting" : "; the option is still waiting";
}

// --- The table ---------------------------------------------------------------

// --- F59 s3: arranging without friction (heard unless noted) ----------------

/** Press on the E5 region at beat 10 and drag it towards beat `to` without letting go. */
void pressAndDragE5(CaseState& s, double to)
{
    s.ui().mouseDown(mouseAt(s.ui(), pointInRow(s, kSecond, 10.0, 0.72f), juce::ModifierKeys::leftButtonModifier));
    s.ui().mouseDrag(mouseAt(s.ui(), pointInRow(s, kSecond, to, 0.72f), juce::ModifierKeys::leftButtonModifier));
}

void releaseAt(CaseState& s, double beat)
{
    s.ui().mouseUp(mouseAt(s.ui(), pointInRow(s, kSecond, beat, 0.72f), juce::ModifierKeys::noModifiers));
}

/** E5 still at 8-12 and nothing at 16-20: the outcome every "nothing moved" case expects. */
void judgeE5Unmoved(CaseState& s, const std::string& extra = {})
{
    const auto kept = s.run.hear(8.0, 12.0, kSecond), moved = s.run.hear(16.0, 20.0, kSecond);
    const bool ok = pitchIs(kept, kE5, 0.0) && moved.rendered && moved.level.silent;
    s.finish(kept, ok, "8-12 " + describe(kept) + ", 16-20 " + describe(moved) + extra);
}

void escapeCancelsDrag(CaseState& s)
{
    s.row.interaction = "Pressed on the E5 region, dragged it to beat 16, pressed Escape, then let go";
    s.row.expected = "Nothing moved: E5 still sounds at beats 8-12 and beats 16-20 stay silent";
    pressAndDragE5(s, 18.0);
    if (!s.planted) s.ui().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)); // counterpart: no Escape
    releaseAt(s, 18.0);
    judgeE5Unmoved(s);
}

void autosaveNeverSavesADrag(CaseState& s)
{
    s.row.interaction = "Mid-drag of the E5 region towards beat 16, the autosave fired; then Escape";
    s.row.expected = "The autosave file has E5 at beat 8 -- a drag nobody let go of is never saved";
    pressAndDragE5(s, 18.0);
    if (s.planted) releaseAt(s, 18.0); // counterpart: the drag was released, so the move IS saved
    ControlWorkflowAccess::autosaveNow(s.ui());
    s.ui().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    ProjectState saved;
    const juce::File file(s.song().projectFilePath + ".tocco.autosave");
    if (!file.existsAsFile() || !deserializeProject(file.loadFileAsString().toStdString(), saved)) {
        s.finish({}, false, "no readable autosave at " + file.getFullPathName().toStdString());
        return;
    }
    const auto* region = findRegion(saved, "rgn_e5").second;
    const bool ok = region != nullptr && std::abs(region->startBeat - 8.0) < 1e-6;
    s.finish({}, ok, "autosave has E5 at beat " + (region ? std::to_string(region->startBeat) : std::string("(missing)")));
}

void lockRefusesDrag(CaseState& s)
{
    s.row.interaction = "Chose Lock Edits for the Second track, then dragged the E5 region from beat 8 to beat 16";
    s.row.expected = "E5 stays at beats 8-12 and the status bar says the track is locked";
    auto* tile = ControlWorkflowAccess::header(s.ui(), kSecond);
    if (tile == nullptr || !tile->onEditLockToggled) { s.finish({}, false, "the Second track has no Lock Edits route"); return; }
    if (!s.planted) tile->onEditLockToggled(); // the menu item's own callback; counterpart: not locked
    dragOnArrangement(s.ui(), pointInRow(s, kSecond, 10.0, 0.72f), pointInRow(s, kSecond, 18.0, 0.72f));
    const auto said = ControlWorkflowAccess::flashMessage(s.ui());
    if (said.find("locked") == std::string::npos) { s.finish({}, false, "status bar said: '" + said + "'"); return; }
    judgeE5Unmoved(s, "; status: " + said);
}

void stretchRegionEdge(CaseState& s)
{
    s.row.interaction = "Alt-dragged the right edge of the E5 region from beat 12 to beat 16";
    s.row.expected = "E5 now lasts beats 8-16 at the same pitch (stretched, not trimmed or sped up)";
    const float grabX = ControlWorkflowAccess::xForBeat(s.ui(), 12.0) - 3.0f;
    auto from = pointInRow(s, kSecond, 12.0, 0.72f);
    from.x = grabX;
    const juce::Point<float> to(grabX + ControlWorkflowAccess::widthForBeats(s.ui(), 4.0), from.y);
    // Counterpart: no Alt, so the same drag is a trim that runs past the 2-second recording.
    const auto mods = s.planted ? juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier)
                                : juce::ModifierKeys(juce::ModifierKeys::leftButtonModifier | juce::ModifierKeys::altModifier);
    s.ui().mouseDown(mouseAt(s.ui(), from, mods));
    s.ui().mouseDrag(mouseAt(s.ui(), to, mods));
    s.ui().mouseUp(mouseAt(s.ui(), to, juce::ModifierKeys::noModifiers));
    const auto early = s.run.hear(8.0, 12.0, kSecond), late = s.run.hear(12.0, 16.0, kSecond);
    s.finish(late, pitchIs(early, kE5, 0.0) && pitchIs(late, kE5, 0.0),
             "8-12 " + describe(early) + ", 12-16 " + describe(late));
}

void sectionMoveLater(CaseState& s)
{
    s.row.interaction = "Added a Chorus section at beats 8-16, then chose Move Later on the Verse section";
    s.row.expected = "The sections trade places: E5 (chorus) now sounds at beats 0-4, A4 (verse) at beats 8-12";
    if (!ControlWorkflowAccess::execute(s.ui(), std::make_unique<AddSectionCommand>("Chorus", 8.0, 8.0, "sec_chorus"))) {
        s.finish({}, false, "setup: could not add the Chorus section: " + ControlWorkflowAccess::flashMessage(s.ui()));
        return;
    }
    // Move Later puts Verse before the section after Chorus; there is none, so "" = the end.
    // Counterpart: the same menu, but Select All In Section (moves nothing).
    ControlWorkflowAccess::sectionMenuChoice(s.ui(), s.planted ? 3 : 8, "sec_verse", "", "");
    const auto chorus = s.run.hear(0.0, 4.0, kSecond), verse = s.run.hear(8.0, 12.0, kMelody);
    s.finish(chorus, pitchIs(chorus, kE5, 0.0) && pitchIs(verse, kA4, 0.0),
             "0-4 second " + describe(chorus) + ", 8-12 melody " + describe(verse));
}

void bigZoomedScrolledDrag(CaseState& s)
{
    s.row.interaction = "At 1920x1080, zoomed in four steps (Ctrl+=), scrolled two beats, dragged E5 from beat 8 to 16";
    s.row.expected = "E5 sounds at beats 16-20 and beats 8-12 are silent; the window returns to 1280x720";
    s.ui().setSize(1920, 1080);
    // Counterpart: the drag points are taken BEFORE zooming, so they aim at the old picture.
    const auto staleFrom = pointInRow(s, kSecond, 10.0, 0.72f), staleTo = pointInRow(s, kSecond, 18.0, 0.72f);
    for (int i = 0; i < 4; ++i) s.ui().keyPressed(juce::KeyPress('=', juce::ModifierKeys::ctrlModifier, '='));
    ControlWorkflowAccess::setScrollX(s.ui(), ControlWorkflowAccess::widthForBeats(s.ui(), 2.0));
    const auto from = s.planted ? staleFrom : pointInRow(s, kSecond, 10.0, 0.72f);
    const auto to = s.planted ? staleTo : pointInRow(s, kSecond, 18.0, 0.72f);
    dragOnArrangement(s.ui(), from, to);
    s.ui().setSize(1280, 720);
    const auto moved = s.run.hear(16.0, 20.0, kSecond), left = s.run.hear(8.0, 12.0, kSecond);
    s.finish(moved, pitchIs(moved, kE5, 0.0) && left.rendered && left.level.silent,
             "16-20 " + describe(moved) + ", 8-12 " + describe(left));
}

void autoscrollStopsOnRelease(CaseState& s)
{
    s.row.interaction = "Dragged the E5 region to the right edge, held it for 5 timer ticks, let go, 5 more ticks";
    s.row.expected = "The view scrolls while held and not at all after letting go (view state, not heard)";
    s.ui().mouseDown(mouseAt(s.ui(), pointInRow(s, kSecond, 10.0, 0.72f), juce::ModifierKeys::leftButtonModifier));
    auto edge = pointInRow(s, kSecond, 10.0, 0.72f);
    edge.x = ControlWorkflowAccess::arrangeRight(s.ui()) - 5.0f;
    s.ui().mouseDrag(mouseAt(s.ui(), edge, juce::ModifierKeys::leftButtonModifier));
    const float start = ControlWorkflowAccess::scrollX(s.ui());
    for (int i = 0; i < 5; ++i) ControlWorkflowAccess::autoscrollTick(s.ui());
    const float held = ControlWorkflowAccess::scrollX(s.ui());
    if (!s.planted) s.ui().mouseUp(mouseAt(s.ui(), edge, juce::ModifierKeys::noModifiers)); // counterpart: never let go
    for (int i = 0; i < 5; ++i) ControlWorkflowAccess::autoscrollTick(s.ui());
    const float after = ControlWorkflowAccess::scrollX(s.ui());
    if (s.planted) s.ui().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
    const bool ok = held > start + 1.0f && after == held;
    s.finish({}, ok, "scroll " + std::to_string(start) + " -> held " + std::to_string(held)
                         + " -> after release " + std::to_string(after));
}

std::vector<WorkflowCase> workflowCases()
{
    return {
        {"Play and Stop", false, once(playAndStop)},
        {"Metronome", false, once(metronome)},
        {"Count-In switch", false, once(countIn)},
        {"Punch from the Playback menu", false, once(punchMenu)},
        {"Mixer button", false, once(mixerPanel)},
        {"Master fader", true, once(masterFader)},
        {"Track fader", true, once(trackFader)},
        {"Track mute", true, once(trackMute)},
        {"Track solo", true, once(trackSolo)},
        {"Master mute", true, once(masterMute)},
        {"Tempo", true, once(tempo)},
        {"Undo from the Edit menu", true, once(undoMenu)},
        {"Redo from the Edit menu", true, once(redoMenu)},
        {"Delete a region", true, once(deleteRegion)},
        {"Split with scissors", true, once(splitWithScissors)},
        {"Move a region", true, once(moveRegion)},
        {"Trim a region's end", true, once(trimRegionEnd)},
        {"Region gain line", true, once(regionGain)},
        {"Select a take", true, once(takeSelection)},
        {"Move a section", true, once(moveSection)},
        {"Volume automation point", true, once(automationPoint)},
        {"Escape cancels a drag", true, once(escapeCancelsDrag)},
        {"Autosave never saves a drag", false, once(autosaveNeverSavesADrag)},
        {"Locked track refuses a drag", true, once(lockRefusesDrag)},
        {"Alt-drag stretches a region", true, once(stretchRegionEdge)},
        {"Move a section later", true, once(sectionMoveLater)},
        {"Drag at 1920x1080, zoomed and scrolled", true, once(bigZoomedScrolledDrag)},
        {"Autoscroll stops on release", false, once(autoscrollStopsOnRelease)},
        {"Drop a loop from the library", true, once(dropLoop)},
        {"Freeze a track", true, once(freezeTrack)},
        {"Unfreeze a track", true, once(unfreezeTrack)},
        {"Record audio", true, once(recordAudio)},
        {"Record MIDI", true, once(recordMidi)},
        {"Save, then Open Recent", true, once(saveThenOpenRecent)},
        {"Save As to another folder", true, once(saveAsElsewhere)},
        {"Restore a named version", true, versionRestore},
        {"Export Audio", true, exportAudio},
        {"Export Stems", true, exportStems},
        {"Cancel a job in the Jobs drawer", false, cancelJob},
        {"Reject an AI option", false, once(rejectOption)},
    };
}

std::vector<ControlHarnessReportEntry> manualRows()
{
    using D = ControlEvidenceDisposition;
    return {
        manualRow("Save As and Open file pickers", "Windows file pickers need a person; the check runs what happens after a folder or file is chosen", D::PendingManual),
        manualRow("Export settings dialog", "The check runs what happens after Export's settings dialog closes; the dialog itself needs a person", D::PendingManual),
        manualRow("Finish Song", "Starts with a file picker and a confirmation box", D::PendingManual),
        manualRow("Relink Missing Audio", "Asks with a message box and a file picker", D::PendingManual),
        manualRow("Keep an AI option", "Keep stays locked until a person has listened to both versions through speakers; the test copy has none", D::PendingManual),
        manualRow("Count-In length (Shift-click)", "The button reads the real Shift key, which a synthesised click cannot hold", D::PendingManual),
        manualRow("Punch range", "Setting the punch range on the ruler is not driven by this check", D::PendingManual),
        manualRow("Microphone and MIDI keyboard hardware", "The test copy has no sound card; recorded input is fed straight to the engine", D::Unsupported),
    };
}

} // namespace
} // namespace MusiqueBox
