/**
 * MainComponentAutomation.cpp -- F68 s2: editing automation lanes with the mouse
 * and the keyboard, on tracks and on the master.
 * =============================================================================
 * ROWS. In Automation mode every track row shows the lane chosen in the lane menu
 * beside the Automation button. Choosing "Master Volume" shows ONE extra row, the
 * master's, just below the last track; the track rows then show no lane, so it is
 * always clear which lane the mouse is editing. automationRows() is the one list
 * every handler walks, so the master is edited by exactly the same code.
 *
 * GESTURES (MANUAL.md Part 14):
 *   double-click empty lane  add a point (snapped to the grid, like a move)
 *   double-click a point     delete it
 *   click a point            select it (Shift+click adds or removes)
 *   drag a point             move it; one Undo on release
 *   Ctrl+A                   select every point of the active row's lane
 *   Delete / Backspace       delete the selected points (one Undo)
 *   Ctrl+C, then Ctrl+V      paste the selected points at the playhead, into the
 *                            same lane of the active track (or the master)
 * Every edit goes through the commands in state/AutomationCommands.h, through the
 * feedback path, so a refusal ("a beat can hold at most two points") is shown.
 */
#include <ui/MainComponent.h>
#include <state/CommandVocabulary.h>

#include <state/AutomationResolver.h>

namespace MusiqueBox {

namespace {
constexpr float kPointHitRadiusSq = 64.0f;   // 8 px
}

bool MainComponent::masterLaneSelected() const {
    return mAutomationParamCombo.getSelectedId() == kMasterLaneComboId;
}

std::vector<MainComponent::AutomationRow> MainComponent::automationRows() {
    std::vector<AutomationRow> rows;
    if (masterLaneSelected()) {
        rows.push_back({"master", &mProject.masterAutomationLanes,
                        yPosForTrackIndex(static_cast<int>(mProject.tracks.size())), kMasterLaneHeight});
        return rows;
    }
    for (size_t i = 0; i < mProject.tracks.size(); ++i)
        rows.push_back({mProject.tracks[i].id, &mProject.tracks[i].automationLanes,
                        yPosForTrackIndex(static_cast<int>(i)), mProject.tracks[i].rowHeight});
    return rows;
}

AutomationLane* MainComponent::rowLane(const AutomationRow& row, const std::string& parameterId) const {
    for (auto& lane : *row.lanes) if (lane.parameterId == parameterId) return &lane;
    return nullptr;
}

MainComponent::PointHit MainComponent::hitAutomationPoint(juce::Point<float> pos) {
    const auto param = getActiveAutomationParamId();
    for (const auto& row : automationRows()) {
        const auto* lane = rowLane(row, param);
        if (lane == nullptr) continue;
        for (const auto& pt : lane->points) {
            const float dx = pos.x - mTimelineTransform.getXForBeat(pt.beat);
            const float dy = pos.y - getYForValue(pt.value, row.y, param);
            if (dx * dx + dy * dy <= kPointHitRadiusSq) return {row.targetId, pt};
        }
    }
    return {};
}

const MainComponent::AutomationRow* MainComponent::automationRowAt(const std::vector<AutomationRow>& rows,
                                                                   juce::Point<float> pos) const {
    if (pos.x < arrangeLeftX()) return nullptr;
    for (const auto& row : rows)
        if (pos.y >= row.y && pos.y < row.y + row.h) return &row;
    return nullptr;
}

/** Click: select (Shift toggles), right-click: curve menu, then start a drag. True = handled. */
bool MainComponent::handleAutomationMouseDown(const juce::MouseEvent& event) {
    const auto hit = hitAutomationPoint(event.position);
    if (hit.targetId.empty()) {
        if (!event.mods.isShiftDown()) mSelectedAutomationPoints.clear();
        return false;   // falls through to "select the track under the mouse"
    }
    selectAutomationPoint(hit.targetId, hit.point.id, event.mods.isShiftDown());
    if (event.mods.isPopupMenu()) { showAutomationCurveMenu(hit.targetId); return true; }
    mIsDraggingAutomationPoint = true;
    mDragTrackId = hit.targetId;
    mDragParamId = getActiveAutomationParamId();
    mDragPointId = hit.point.id;
    mDragPointStartBeat = hit.point.beat;
    mDragPointStartValue = hit.point.value;
    if (hit.targetId != "master") setActiveTrack(hit.targetId);
    repaint();
    return true;
}

void MainComponent::selectAutomationPoint(const std::string& targetId, const std::string& pointId, bool toggle) {
    if (mSelectedAutomationTarget != targetId) { mSelectedAutomationPoints.clear(); mSelectedAutomationTarget = targetId; }
    auto& ids = mSelectedAutomationPoints;
    const auto found = std::find(ids.begin(), ids.end(), pointId);
    if (!toggle) { if (found == ids.end()) ids = {pointId}; return; }
    if (found == ids.end()) ids.push_back(pointId); else ids.erase(found);
}

void MainComponent::showAutomationCurveMenu(const std::string& targetId) {
    juce::PopupMenu menu;
    menu.addItem(1, "Curve: Linear");
    menu.addItem(2, "Curve: Exponential");
    menu.addItem(3, "Curve: S-Curve");
    juce::Component::SafePointer<MainComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options(),
        [safeThis, targetId, param = getActiveAutomationParamId(), ids = mSelectedAutomationPoints](int result) {
            if (!safeThis || result < 1 || result > 3) return;
            const std::string shape = result == 1 ? "linear" : (result == 2 ? "exponential" : "scurve");
            safeThis->executeCommandWithGUIFeedback(std::make_unique<SetAutomationCurveShapeCommand>(targetId, param, ids, shape));
            safeThis->repaint();
        });
}

/** Double-click: delete the point under the mouse, or add one (snapped) on the row. */
void MainComponent::handleAutomationDoubleClick(juce::Point<float> pos) {
    const auto param = getActiveAutomationParamId();
    const auto hit = hitAutomationPoint(pos);
    if (!hit.targetId.empty()) {
        executeCommandWithGUIFeedback(std::make_unique<DeleteAutomationPointCommand>(hit.targetId, param, hit.point.id));
        repaint();
        return;
    }
    const auto rows = automationRows();
    if (const auto* row = automationRowAt(rows, pos)) {
        const double beat = std::max(0.0, snapBeat(getBeatForX(pos.x)));
        executeCommandWithGUIFeedback(std::make_unique<AddAutomationPointCommand>(
            row->targetId, param, beat, getValueForY(pos.y, row->y, param)));
        repaint();
    }
}

/** While dragging a point: preview it in place (revertLiveGestureIn undoes this for Save/autosave). */
void MainComponent::handleAutomationPointDrag(juce::Point<float> pos) {
    for (const auto& row : automationRows()) {
        if (row.targetId != mDragTrackId) continue;
        auto* lane = rowLane(row, mDragParamId);
        if (lane == nullptr) return;
        for (auto& pt : lane->points)
            if (pt.id == mDragPointId) { pt.beat = std::max(0.0, snapBeat(getBeatForX(pos.x))); pt.value = getValueForY(pos.y, row.y, mDragParamId); }
        automation::sortPoints(lane->points);
    }
    repaint();
}

/** Release: put the point back, then move it with ONE command (so Undo has the true start). */
void MainComponent::finishAutomationPointDrag(juce::Point<float> pos) {
    mIsDraggingAutomationPoint = false;
    for (const auto& row : automationRows()) {
        if (row.targetId != mDragTrackId) continue;
        auto* lane = rowLane(row, mDragParamId);
        if (lane == nullptr) break;
        for (auto& pt : lane->points)
            if (pt.id == mDragPointId) { pt.beat = mDragPointStartBeat; pt.value = mDragPointStartValue; }
        automation::sortPoints(lane->points);
        const double beat = std::max(0.0, snapBeat(getBeatForX(pos.x)));
        const float value = getValueForY(pos.y, row.y, mDragParamId);
        if (beat != mDragPointStartBeat || value != mDragPointStartValue)
            executeCommandWithGUIFeedback(std::make_unique<MoveAutomationPointCommand>(mDragTrackId, mDragParamId, mDragPointId, beat, value));
        break;
    }
    repaint();
}

/** The pointing-hand cursor over a point. True = the mouse is over one. */
bool MainComponent::automationPointUnderMouse(juce::Point<float> pos) {
    return !hitAutomationPoint(pos).targetId.empty();
}

/** The target the keyboard acts on: the master row, or the active track. */
std::string MainComponent::activeAutomationTarget() const {
    return masterLaneSelected() ? std::string("master") : mActiveTrackId;
}

/** Delete, Ctrl+A, Ctrl+C, Ctrl+V while Automation mode is on. True = handled. */
bool MainComponent::handleAutomationShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!mAutomationMode) return false;
    const bool ctrl = key.getModifiers().isCtrlDown();
    const auto param = getActiveAutomationParamId();
    if (!ctrl && (keyCode == juce::KeyPress::deleteKey || keyCode == juce::KeyPress::backspaceKey)) {
        if (mSelectedAutomationPoints.empty()) return false;
        executeCommandWithGUIFeedback(std::make_unique<DeleteAutomationPointsCommand>(mSelectedAutomationTarget, param, mSelectedAutomationPoints));
        mSelectedAutomationPoints.clear();
        repaint();
        return true;
    }
    if (!ctrl) return false;
    const char c = static_cast<char>(std::tolower(keyCode));
    if (c == 'a') return selectWholeAutomationLane(param);
    if (c == 'c') return copyAutomationSelection(param);
    if (c == 'v') return pasteAutomationClipboard(param);
    return false;
}

bool MainComponent::selectWholeAutomationLane(const std::string& param) {
    const auto target = activeAutomationTarget();
    for (const auto& row : automationRows()) {
        if (row.targetId != target) continue;
        mSelectedAutomationTarget = target;
        mSelectedAutomationPoints.clear();
        if (const auto* lane = rowLane(row, param)) for (const auto& p : lane->points) mSelectedAutomationPoints.push_back(p.id);
    }
    repaint();
    return true;
}

bool MainComponent::copyAutomationSelection(const std::string& param) {
    mAutomationClipboard = {};
    for (const auto& row : automationRows()) {
        if (row.targetId != mSelectedAutomationTarget) continue;
        if (const auto* lane = rowLane(row, param))
            for (const auto& p : lane->points)
                if (std::find(mSelectedAutomationPoints.begin(), mSelectedAutomationPoints.end(), p.id) != mSelectedAutomationPoints.end())
                    mAutomationClipboard.points.push_back(p);
    }
    mAutomationClipboard.parameterId = param;
    if (mAutomationClipboard.points.empty())
        flashWarning("Select automation points first (click, Shift+click or Ctrl+A), then Ctrl+C.");
    else
        mStatusBar.setStatus("Copied " + juce::String(static_cast<int>(mAutomationClipboard.points.size()))
                             + " automation points. Ctrl+V pastes them at the playhead.", MetalStatusBar::Severity::Ok);
    return true;
}

bool MainComponent::pasteAutomationClipboard(const std::string& param) {
    if (mAutomationClipboard.points.empty()) { flashWarning("Nothing copied yet: select automation points and press Ctrl+C."); return true; }
    if (mAutomationClipboard.parameterId != param) {
        flashWarning("The copied points belong to the '" + mAutomationClipboard.parameterId + "' lane; choose that lane to paste them.");
        return true;
    }
    const auto target = activeAutomationTarget();
    if (target.empty()) { flashWarning("Select a track to paste automation into."); return true; }
    executeCommandWithGUIFeedback(std::make_unique<PasteAutomationPointsCommand>(target, param, mAutomationClipboard.points, mEngine.getPlayheadBeats()));
    repaint();
    return true;
}

/** The lane's line across the visible timeline, with the same curve rule the engine plays. */
juce::Path MainComponent::automationCurvePath(const AutomationLane* lane, float yPos, float fallback,
                                              const std::string& param) const {
    const float startX = mTimelineTransform.timelineStartX, endX = arrangeRightX();
    juce::Path path;
    if (lane == nullptr || lane->points.empty()) {
        const float y = getYForValue(fallback, yPos, param);
        path.startNewSubPath(startX, y);
        path.lineTo(endX, y);
        return path;
    }
    const auto& pts = lane->points;
    path.startNewSubPath(startX, getYForValue(pts.front().value, yPos, param));
    path.lineTo(std::clamp(mTimelineTransform.getXForBeat(pts.front().beat), startX, endX), getYForValue(pts.front().value, yPos, param));
    constexpr int kCurveSegments = 16;
    for (size_t i = 1; i < pts.size(); ++i)
        for (int seg = 1; seg <= kCurveSegments; ++seg) {
            const double beat = pts[i - 1].beat + (pts[i].beat - pts[i - 1].beat) * seg / kCurveSegments;
            path.lineTo(std::clamp(mTimelineTransform.getXForBeat(beat), startX, endX),
                        getYForValue(automation::between(pts[i - 1], pts[i], beat), yPos, param));
        }
    path.lineTo(endX, getYForValue(pts.back().value, yPos, param));
    return path;
}

/** The readout beside a point being dragged: "-6.0 dB", "0.35 L", or a plain number. */
static juce::String automationValueText(const std::string& param, float value) {
    if (param == "volume") return juce::String(value, 1) + " dB";
    if (param != "pan") return juce::String(value, 2);
    if (std::abs(value) < 0.05f) return "C";
    return value < 0.0f ? juce::String(-value, 2) + " L" : juce::String(value, 2) + " R";
}

void MainComponent::paintAutomationLane(juce::Graphics& g, const std::vector<AutomationLane>& lanes, float yPos,
                                        float staticVolume, float staticPan, const std::string& targetId) {
    const auto param = getActiveAutomationParamId();
    const AutomationLane* lane = nullptr;
    for (const auto& l : lanes) if (l.parameterId == param) lane = &l;
    g.setColour(juce::Colour(0xfff59e0b));   // amber
    g.strokePath(automationCurvePath(lane, yPos, param == "pan" ? staticPan : staticVolume, param), juce::PathStrokeType(2.0f));
    if (lane == nullptr) return;
    const float startX = mTimelineTransform.timelineStartX, endX = arrangeRightX();
    for (const auto& pt : lane->points) {
        const float px = mTimelineTransform.getXForBeat(pt.beat), py = getYForValue(pt.value, yPos, param);
        if (px < startX || px > endX) continue;
        const bool selected = targetId == mSelectedAutomationTarget
            && std::find(mSelectedAutomationPoints.begin(), mSelectedAutomationPoints.end(), pt.id) != mSelectedAutomationPoints.end();
        g.setColour(selected ? juce::Colour(0xfff59e0b) : juce::Colours::white);
        g.fillEllipse(px - 4.0f, py - 4.0f, 8.0f, 8.0f);
        g.setColour(juce::Colour(0xffd97706));
        g.drawEllipse(px - 4.0f, py - 4.0f, 8.0f, 8.0f, selected ? 2.5f : 1.5f);
        if (mIsDraggingAutomationPoint && targetId == mDragTrackId && pt.id == mDragPointId) {
            g.setColour(juce::Colours::black.withAlpha(0.8f));
            g.fillRect(px + 8.0f, py - 10.0f, 60.0f, 16.0f);
            g.setColour(juce::Colours::white);
            g.setFont(juce::Font(12.0f));
            g.drawText(automationValueText(param, pt.value), static_cast<int>(px + 10.0f), static_cast<int>(py - 10.0f), 56, 16, juce::Justification::centred);
        }
    }
}

/** The master's row, below the last track, while "Master Volume" is the chosen lane. */
void MainComponent::paintMasterLaneRow(juce::Graphics& g) {
    const float y = yPosForTrackIndex(static_cast<int>(mProject.tracks.size()));
    const float left = arrangeLeftX(), right = arrangeRightX();
    g.setColour(juce::Colour(0xff1b1d24));
    g.fillRect(left, y, right - left, kMasterLaneHeight - 2.0f);
    g.setColour(juce::Colour(0xffe2e8f0));
    g.setFont(juce::Font(13.0f, juce::Font::bold));
    g.drawText("Master", juce::Rectangle<float>(left + 4.0f, y + 2.0f, 80.0f, 16.0f), juce::Justification::centredLeft);
    paintAutomationLane(g, mProject.masterAutomationLanes, y, mProject.masterVolumeDb, 0.0f, "master");
}

} // namespace MusiqueBox
