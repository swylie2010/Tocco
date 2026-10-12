/** Notation presentation, command-driven edits, and cancellable external PDF export. */
#include <ui/ScoreView.h>
#include <state/CommandVocabulary.h>
#include <juce_gui_extra/juce_gui_extra.h>
#include <engine/ScoreExport.h>
#include <engine/JobQueue.h>
#include <agent/SongSwitch.h>
#include <unordered_set>

namespace MusiqueBox {
namespace {
/** Geometry and hit bounds share one page lifetime, owned by the editor. */
class ScorePageDrawable final : public juce::DrawableComposite {
public:
    explicit ScorePageDrawable(std::unique_ptr<juce::Drawable> shape) {
        const auto bounds = shape->getDrawableBounds();
        setContentArea(bounds); setBoundingBox(bounds); addChild(std::move(shape));
    }
    std::map<std::string, juce::Rectangle<float>> noteBounds;
    std::map<std::string, std::string> noteSources;

    /** Resolve an exact displayed fragment, or the first visible fragment of a source. */
    juce::Rectangle<float> boundsFor(const std::string& id) const {
        const auto exact = noteBounds.find(id); if (exact != noteBounds.end()) return exact->second;
        for (const auto& entry : noteSources) if (entry.second == id) {
            const auto found = noteBounds.find(entry.first);
            if (found != noteBounds.end()) return found->second;
        }
        return {};
    }
};

/** Resolve complete note identities before interpreting generated tie suffixes. */
std::string sourceScoreId(std::string id, const std::unordered_set<std::string>& ids) {
    if (ids.count(id)) return id;
    const auto segment = id.rfind("__score_");
    if (segment != std::string::npos) id.resize(segment);
    return ids.count(id) ? id : std::string{};
}

/** One bounded page transformation; original export SVG and shared glyphs stay intact. */
struct ScoreHitContext {
    std::unordered_set<std::string> notes;
    std::map<std::string, const juce::XmlElement*> references;
    std::map<std::string, std::string> owners;
    std::map<std::string, std::string> fragments;
    juce::XmlElement* definitions{};
    const juce::String prefix = "tocco_hit_" + juce::Uuid().toString() + "_";
    int count{};
    juce::String nextId() {
        if (++count > 200000) throw std::runtime_error("Score page is too complex for note selection.");
        return prefix + juce::String(count);
    }
};

/** Index original glyph definitions before adding private copies for hit testing. */
void indexScoreSvg(const juce::XmlElement& element, ScoreHitContext& context) {
    const auto id = element.getStringAttribute("id").toStdString();
    if (!id.empty()) context.references[id] = &element;
    for (auto* child : element.getChildIterator()) indexScoreSvg(*child, context);
}

void markScoreGeometry(juce::XmlElement&, const std::string&, ScoreHitContext&, int);

/** A referenced glyph needs its own leaf IDs: JUCE flattens SVG group identities. */
void copyScoreGlyph(juce::XmlElement& use, const std::string& owner, ScoreHitContext& context, int depth) {
    const auto attribute = use.hasAttribute("href") ? "href" : "xlink:href";
    const auto href = use.getStringAttribute(attribute);
    const auto found = context.references.find(href.substring(1).toStdString());
    if (!href.startsWithChar('#') || found == context.references.end()) return;
    auto glyph = std::make_unique<juce::XmlElement>(*found->second);
    markScoreGeometry(*glyph, owner, context, depth + 1);
    use.setAttribute(attribute, "#" + glyph->getStringAttribute("id"));
    context.definitions->prependChildElement(glyph.release());
}

/** Give each rendered leaf a unique identity without changing its geometry. */
void markScoreGeometry(juce::XmlElement& element, const std::string& owner, ScoreHitContext& context, int depth) {
    if (element.isTextElement()) return;
    if (depth > 32) throw std::runtime_error("Score glyph nesting exceeds the selection limit.");
    const auto id = context.nextId(); element.setAttribute("id", id);
    context.owners[id.toStdString()] = owner;
    if (element.hasTagName("use")) copyScoreGlyph(element, owner, context, depth);
    for (auto* child : element.getChildIterator()) markScoreGeometry(*child, owner, context, depth + 1);
}

/** Only note groups become selectable; staff, rests and lyrics retain their layout. */
void markScoreNotes(juce::XmlElement& element, ScoreHitContext& context) {
    if (element.hasTagName("defs")) return;
    const auto classes = " " + element.getStringAttribute("class") + " ";
    const auto displayId = element.getStringAttribute("id").toStdString();
    const auto sourceId = sourceScoreId(displayId, context.notes);
    if (classes.contains(" note ") && !sourceId.empty()) {
        context.fragments[displayId] = sourceId;
        markScoreGeometry(element, displayId, context, 0); return;
    }
    for (auto* child : element.getChildIterator()) markScoreNotes(*child, context);
}

/** Read public Drawable names and bounds, including nested opacity groups. */
void collectScoreShapes(const juce::Drawable& shape, const juce::AffineTransform& ancestors,
    const ScoreHitContext& context, std::map<std::string, juce::Rectangle<float>>& bounds) {
    const auto owner = context.owners.find(shape.getName().toStdString());
    if (owner != context.owners.end()) {
        const auto rect = shape.getDrawableBounds().transformedBy(ancestors);
        const auto found = bounds.find(owner->second);
        if (!rect.isEmpty()) bounds[owner->second] = found == bounds.end() ? rect : found->second.getUnion(rect);
    }
    if (const auto* group = dynamic_cast<const juce::DrawableComposite*>(&shape))
        for (int i = 0; i < group->getNumChildren(); ++i)
            collectScoreShapes(group->getChild(i), shape.getDrawableTransform().followedBy(ancestors), context, bounds);
}

/** Parse once per page refresh; mouse movement and painting reuse cached bounds. */
std::unique_ptr<juce::Drawable> makeScorePage(const std::string& svg, const ProjectState& project) {
    auto document = juce::parseXML(svg); if (!document) return {};
    ScoreHitContext context; indexScoreSvg(*document, context);
    context.definitions = document->getChildByName("defs");
    if (!context.definitions) context.definitions = document->createNewChildElement("defs");
    for (const auto& track : project.tracks) for (const auto& region : track.regions)
        for (const auto& note : region.midiNotes) context.notes.insert(note.id);
    markScoreNotes(*document, context);
    auto shape = juce::Drawable::createFromSVGString(document->toString()); if (!shape) return {};
    auto page = std::make_unique<ScorePageDrawable>(std::move(shape));
    collectScoreShapes(*page, {}, context, page->noteBounds);
    page->noteSources = std::move(context.fragments);
    return page;
}

/** Highlight each continuation locally instead of drawing one box across several systems. */
void paintScoreSelection(juce::Graphics& graphics, const ScorePageDrawable& page,
    const juce::AffineTransform& transform, const std::string& selected) {
    if (selected.empty()) return;
    for (const auto& entry : page.noteSources) if (entry.second == selected) {
        const auto found = page.noteBounds.find(entry.first); if (found == page.noteBounds.end()) continue;
        const auto bounds = found->second.transformedBy(transform).expanded(4.0f);
        graphics.setColour(juce::Colours::dodgerblue); graphics.drawRect(bounds, 2.0f);
        graphics.setColour(juce::Colours::dodgerblue.withAlpha(0.2f)); graphics.fillRect(bounds);
    }
}
}

ScoreView::ScoreView(ProjectState& project, UndoStack& undoStack, std::function<void()> onCloseCallback)
    : mProject(project), mUndoStack(&undoStack), mOnClose(onCloseCallback)
{
    addAndMakeVisible(mCloseButton);
    mCloseButton.onClick = [this] { if (mOnClose) mOnClose(); };

    addAndMakeVisible(mCancelExport); addAndMakeVisible(mExportStatus);
    mCancelExport.onClick = [this] {
        for (const auto& id : mExportJobs) JobQueue::getSharedJobQueue().cancelJob(id);
    };
    startTimer(100);
    addAndMakeVisible(mPrintButton);
    mPrintButton.onClick = [this] { printScore(); };
    addAndMakeVisible(mMusicXmlButton);
    mMusicXmlButton.onClick = [this] { exportMusicXml(); };
    mMusicXmlButton.setTooltip("Export editable notation. Display rounding does not change recorded note timing.");

    addAndMakeVisible(mPrevPageButton);
    mPrevPageButton.onClick = [this] {
        if (mCurrentPage > 1) {
            mCurrentPage--;
            renderCurrentPage();
        }
    };

    addAndMakeVisible(mNextPageButton);
    mNextPageButton.onClick = [this] {
        if (mCurrentPage < mTotalPages) {
            mCurrentPage++;
            renderCurrentPage();
        }
    };

    addAndMakeVisible(mPageLabel);
    mPageLabel.setJustificationType(juce::Justification::centred);
    mPageLabel.setColour(juce::Label::textColourId, juce::Colours::white);

    addAndMakeVisible(mTrackSelector);
    mTrackSelector.addListener(this);

    addAndMakeVisible(mZoomSlider);
    mZoomSlider.setRange(20.0, 100.0, 5.0);
    mZoomSlider.setValue(mZoomScale);
    mZoomSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mZoomSlider.setScrollWheelEnabled(true);
    mZoomSlider.setDoubleClickReturnValue(true, 40.0);
    mZoomSlider.setTooltip("Score zoom percentage");
    mZoomSlider.addListener(this);

    addAndMakeVisible(mZoomLabel);
    mZoomLabel.setText("Zoom", juce::dontSendNotification);
    mZoomLabel.setColour(juce::Label::textColourId, juce::Colours::white);

    // Notation Editing Palette Toolbar
    addAndMakeVisible(mAddNoteBtn);
    mAddNoteBtn.addListener(this);
    addAndMakeVisible(mDeleteNoteBtn);
    mDeleteNoteBtn.addListener(this);
    addAndMakeVisible(mDurWholeBtn);
    mDurWholeBtn.addListener(this);
    addAndMakeVisible(mDurHalfBtn);
    mDurHalfBtn.addListener(this);
    addAndMakeVisible(mDurQuarterBtn);
    mDurQuarterBtn.addListener(this);
    addAndMakeVisible(mDurEighthBtn);
    mDurEighthBtn.addListener(this);
    addAndMakeVisible(mDurSixteenthBtn);
    mDurSixteenthBtn.addListener(this);
    addAndMakeVisible(mSharpBtn);
    mSharpBtn.addListener(this);
    addAndMakeVisible(mFlatBtn);
    mFlatBtn.addListener(this);
    addAndMakeVisible(mNaturalBtn);
    mNaturalBtn.addListener(this);

    setWantsKeyboardFocus(true);
    loadVerovio();
}

ScoreView::~ScoreView() {
    stopTimer();
    for (const auto& id : mExportJobs) JobQueue::getSharedJobQueue().cancelJob(id);
    mTrackSelector.removeListener(this);
    mZoomSlider.removeListener(this);
    mAddNoteBtn.removeListener(this);
    mDeleteNoteBtn.removeListener(this);
    mDurWholeBtn.removeListener(this);
    mDurHalfBtn.removeListener(this);
    mDurQuarterBtn.removeListener(this);
    mDurEighthBtn.removeListener(this);
    mDurSixteenthBtn.removeListener(this);
    mSharpBtn.removeListener(this);
    mFlatBtn.removeListener(this);
    mNaturalBtn.removeListener(this);
}

void ScoreView::loadVerovio() {
    try {
        mToolkit = std::make_unique<vrv::Toolkit>(false);
        juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File resourceDir = exeDir.getChildFile("data");
        
        if (resourceDir.exists()) {
            mVerovioLoaded = mToolkit->SetResourcePath(resourceDir.getFullPathName().toStdString());
        }
    } catch (...) {
        mVerovioLoaded = false;
    }
}

void ScoreView::visibilityChanged() {
    if (isVisible()) {
        mTrackSelector.clear();
        mTrackSelector.addItem("Project (All Tracks)", 1);
        
        int itemIndex = 2;
        for (const auto& t : mProject.tracks) {
            if (t.type == TrackType::Midi || t.type == TrackType::Drummer) {
                mTrackSelector.addItem(t.name + " (" + t.id + ")", itemIndex++);
            }
        }
        mTrackSelector.setSelectedId(1, juce::dontSendNotification);
        mSelectedTrackId = "";
        
        refreshScore();
    }
}

void ScoreView::comboBoxChanged(juce::ComboBox* comboBox) {
    if (comboBox == &mTrackSelector) {
        int id = mTrackSelector.getSelectedId();
        if (id == 1) {
            mSelectedTrackId = "";
        } else {
            int currentIdx = 2;
            for (const auto& t : mProject.tracks) {
                if (t.type == TrackType::Midi || t.type == TrackType::Drummer) {
                    if (currentIdx == id) {
                        mSelectedTrackId = t.id;
                        break;
                    }
                    currentIdx++;
                }
            }
        }
        mCurrentPage = 1;
        refreshScore();
    }
}

void ScoreView::sliderValueChanged(juce::Slider* slider) {
    // Zoom slider updates are handled in sliderDragEnded to prevent layout lag
}

void ScoreView::sliderDragEnded(juce::Slider* slider) {
    if (slider == &mZoomSlider) {
        mZoomScale = mZoomSlider.getValue();
        refreshScore();
    }
}

void ScoreView::buttonClicked(juce::Button* button) {
    if (button == &mAddNoteBtn) {
        triggerAddNote();
    } else if (button == &mDeleteNoteBtn) {
        triggerDeleteSelectedNote();
    } else if (button == &mDurWholeBtn) {
        triggerChangeDuration(4.0);
    } else if (button == &mDurHalfBtn) {
        triggerChangeDuration(2.0);
    } else if (button == &mDurQuarterBtn) {
        triggerChangeDuration(1.0);
    } else if (button == &mDurEighthBtn) {
        triggerChangeDuration(0.5);
    } else if (button == &mDurSixteenthBtn) {
        triggerChangeDuration(0.25);
    } else if (button == &mSharpBtn) {
        triggerAccidental(1);
    } else if (button == &mFlatBtn) {
        triggerAccidental(-1);
    } else if (button == &mNaturalBtn) {
        triggerAccidental(0);
    }
}

void ScoreView::collectNoteBoundsFromDrawable(juce::Drawable* d, std::map<std::string, juce::Rectangle<float>>& outMap) const {
    if (const auto* page = dynamic_cast<const ScorePageDrawable*>(d)) outMap = page->noteBounds;
}

juce::AffineTransform ScoreView::getPageTransform() const {
    if (!mCurrentDrawable) return {};
    auto bounds = getLocalBounds().reduced(20);
    bounds.removeFromTop(75);
    float pageW = 210.0f;
    float pageH = 297.0f;
    float aspect = pageH / pageW;

    int sheetW = bounds.getWidth();
    int sheetH = static_cast<int>(sheetW * aspect);
    if (sheetH > bounds.getHeight()) {
        sheetH = bounds.getHeight();
        sheetW = static_cast<int>(sheetH / aspect);
    }

    juce::Rectangle<float> sheetBounds(
        bounds.getX() + (bounds.getWidth() - sheetW) / 2.0f,
        bounds.getY() + (bounds.getHeight() - sheetH) / 2.0f,
        static_cast<float>(sheetW), static_cast<float>(sheetH));

    juce::RectanglePlacement placement(juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize);
    return placement.getTransformToFit(mCurrentDrawable->getDrawableBounds(), sheetBounds);
}

juce::Rectangle<float> ScoreView::getNoteComponentBounds(const std::string& noteId) const {
    const auto* page = dynamic_cast<const ScorePageDrawable*>(mCurrentDrawable.get());
    return page ? page->boundsFor(noteId).transformedBy(getPageTransform()) : juce::Rectangle<float>{};
}

std::string ScoreView::findClickedNoteId(const juce::Point<float>& compPos) const {
    const auto* page = dynamic_cast<const ScorePageDrawable*>(mCurrentDrawable.get());
    if (!page) return "";
    auto transform = getPageTransform();
    std::string closestId;
    float minDistance = 35.0f;
    for (const auto& kv : page->noteBounds) {
        auto r = kv.second.transformedBy(transform);
        float dist = compPos.getDistanceFrom(r.getCentre());
        if (dist < minDistance) {
            minDistance = dist;
            closestId = page->noteSources.at(kv.first);
        }
    }
    return closestId;
}

void ScoreView::setSelectedNoteId(const std::string& noteId) {
    mActiveSelectedNoteId = noteId;
    mProject.selection.selectedNoteIds = noteId.empty() ? std::vector<std::string>{} : std::vector<std::string>{ noteId };
    repaint();
}

void ScoreView::mouseDown(const juce::MouseEvent& event) {
    grabKeyboardFocus();
    std::string clickedId = findClickedNoteId(event.position);
    if (!clickedId.empty()) {
        setSelectedNoteId(clickedId);
    } else if (!getNoteComponentBounds(mActiveSelectedNoteId).isEmpty()) {
        setSelectedNoteId("");
    }
    if (!mActiveSelectedNoteId.empty()) {
        auto res = findNote(mProject, mActiveSelectedNoteId);
        if (res.note) {
            mIsDraggingNote = true;
            mDragStartPos = event.position;
            mDragStartPitch = res.note->pitch;
            mDragStartBeat = res.note->startBeat;
        }
    } else {
        mIsDraggingNote = false;
    }
}

void ScoreView::mouseDrag(const juce::MouseEvent& event) {
    if (!mIsDraggingNote || mActiveSelectedNoteId.empty()) return;
    float deltaY = event.position.y - mDragStartPos.y;
    float deltaX = event.position.x - mDragStartPos.x;
    
    int semitoneShift = static_cast<int>(std::round(-deltaY / 8.0f));
    int targetPitch = juce::jlimit(0, 127, mDragStartPitch + semitoneShift);
    
    double beatShift = std::round((deltaX / 40.0f) * 4.0) / 4.0;
    double targetStartBeat = std::max(0.0, mDragStartBeat + beatShift);

    auto res = findNote(mProject, mActiveSelectedNoteId);
    if (res.note && mUndoStack) {
        if (res.note->pitch != targetPitch || res.note->startBeat != targetStartBeat) {
            mUndoStack->executeCommand(std::make_unique<UpdateMidiNoteCommand>(
                mActiveSelectedNoteId, targetPitch, targetStartBeat, res.note->lengthBeats, res.note->velocity, res.note->pitchOffsetCents), mProject);
            refreshScore();
        }
    }
}

void ScoreView::mouseUp(const juce::MouseEvent& /*event*/) {
    mIsDraggingNote = false;
}

bool ScoreView::keyPressed(const juce::KeyPress& key) {
    int keyCode = key.getKeyCode();
    if (keyCode == juce::KeyPress::deleteKey || keyCode == juce::KeyPress::backspaceKey) {
        triggerDeleteSelectedNote();
        return true;
    }
    if (keyCode == juce::KeyPress::upKey) {
        triggerAccidental(1);
        return true;
    }
    if (keyCode == juce::KeyPress::downKey) {
        triggerAccidental(-1);
        return true;
    }
    if (keyCode == juce::KeyPress::leftKey) {
        auto res = findNote(mProject, mActiveSelectedNoteId);
        if (res.note && mUndoStack) {
            double targetStart = std::max(0.0, res.note->startBeat - 0.25);
            mUndoStack->executeCommand(std::make_unique<UpdateMidiNoteCommand>(
                mActiveSelectedNoteId, res.note->pitch, targetStart, res.note->lengthBeats, res.note->velocity, res.note->pitchOffsetCents), mProject);
            refreshScore();
        }
        return true;
    }
    if (keyCode == juce::KeyPress::rightKey) {
        auto res = findNote(mProject, mActiveSelectedNoteId);
        if (res.note && mUndoStack) {
            double targetStart = res.note->startBeat + 0.25;
            mUndoStack->executeCommand(std::make_unique<UpdateMidiNoteCommand>(
                mActiveSelectedNoteId, res.note->pitch, targetStart, res.note->lengthBeats, res.note->velocity, res.note->pitchOffsetCents), mProject);
            refreshScore();
        }
        return true;
    }
    if (keyCode == '1' || key.getTextCharacter() == '1') { triggerChangeDuration(4.0); return true; }
    if (keyCode == '2' || key.getTextCharacter() == '2') { triggerChangeDuration(2.0); return true; }
    if (keyCode == '4' || key.getTextCharacter() == '4') { triggerChangeDuration(1.0); return true; }
    if (keyCode == '8' || key.getTextCharacter() == '8') { triggerChangeDuration(0.5); return true; }
    if (keyCode == '6' || key.getTextCharacter() == '6') { triggerChangeDuration(0.25); return true; }
    return false;
}

void ScoreView::triggerDeleteSelectedNote() {
    if (mActiveSelectedNoteId.empty() || !mUndoStack) return;
    auto res = findNote(mProject, mActiveSelectedNoteId);
    if (res.region) {
        mUndoStack->executeCommand(std::make_unique<DeleteMidiNotesCommand>(res.region->id, std::vector<std::string>{ mActiveSelectedNoteId }), mProject);
        mActiveSelectedNoteId.clear();
        mProject.selection.clear();
        refreshScore();
    }
}

void ScoreView::triggerAddNote() {
    if (!mUndoStack) return;
    std::string targetRegionId;
    for (const auto& t : mProject.tracks) {
        if (t.type == TrackType::Midi && !t.regions.empty()) {
            targetRegionId = t.regions.front().id;
            break;
        }
    }
    if (!targetRegionId.empty()) {
        MidiNote newNote;
        newNote.pitch = 60;
        newNote.startBeat = 0.0;
        newNote.lengthBeats = 1.0;
        newNote.velocity = 0.8f;
        auto cmd = std::make_unique<AddMidiNoteCommand>(targetRegionId, newNote);
        mUndoStack->executeCommand(std::move(cmd), mProject);
        refreshScore();
    }
}

void ScoreView::triggerChangeDuration(double lengthBeats) {
    if (mActiveSelectedNoteId.empty() || !mUndoStack) return;
    auto res = findNote(mProject, mActiveSelectedNoteId);
    if (res.note) {
        mUndoStack->executeCommand(std::make_unique<UpdateMidiNoteCommand>(
            mActiveSelectedNoteId, res.note->pitch, res.note->startBeat, lengthBeats, res.note->velocity, res.note->pitchOffsetCents), mProject);
        refreshScore();
    }
}

void ScoreView::triggerAccidental(int semitoneOffset) {
    if (mActiveSelectedNoteId.empty() || !mUndoStack) return;
    auto res = findNote(mProject, mActiveSelectedNoteId);
    if (res.note) {
        int targetPitch = juce::jlimit(0, 127, res.note->pitch + semitoneOffset);
        mUndoStack->executeCommand(std::make_unique<UpdateMidiNoteCommand>(
            mActiveSelectedNoteId, targetPitch, res.note->startBeat, res.note->lengthBeats, res.note->velocity, res.note->pitchOffsetCents), mProject);
        refreshScore();
    }
}

void ScoreView::refreshScore() {
    if (!mVerovioLoaded || !mToolkit) return;

    std::string errorMsg;
    std::string xml = ExportMusicXmlCommand::generateMusicXml(mProject, mSelectedTrackId, errorMsg);
    if (xml.empty()) {
        mCurrentDrawable.reset();
        mCurrentSvg.clear();
        mExportStatus.setText(juce::String(errorMsg), juce::dontSendNotification);
        mTotalPages = 1;
        mCurrentPage = 1;
        updatePageLabel();
        repaint();
        return;
    }

    std::string jsonOptions = "{\"pageHeight\":2970,\"pageWidth\":2100,\"pageMarginTop\":150,\"pageMarginLeft\":150,\"pageMarginRight\":150,\"pageMarginBottom\":150,\"scale\":" + std::to_string(static_cast<int>(mZoomScale)) + "}";
    mToolkit->SetOptions(jsonOptions);

    if (mToolkit->LoadData(xml)) {
        mExportStatus.setText({}, juce::dontSendNotification);
        mTotalPages = mToolkit->GetPageCount();
        if (mCurrentPage > mTotalPages) mCurrentPage = mTotalPages;
        if (mCurrentPage < 1) mCurrentPage = 1;
        renderCurrentPage();
    }
}

void ScoreView::renderCurrentPage() {
    if (!mToolkit) return;
    
    try {
        mCurrentSvg = mToolkit->RenderToSVG(mCurrentPage);
        mCurrentDrawable = makeScorePage(mCurrentSvg, mProject);
    } catch (const std::exception& error) {
        mCurrentDrawable.reset();
        mExportStatus.setText("Score rendering failed: " + juce::String(error.what()), juce::dontSendNotification);
    }
    
    updatePageLabel();
    repaint();
}

void ScoreView::updatePageLabel() {
    mPageLabel.setText("Page " + juce::String(mCurrentPage) + " of " + juce::String(mTotalPages), juce::dontSendNotification);
    mPrevPageButton.setEnabled(mCurrentPage > 1);
    mNextPageButton.setEnabled(mCurrentPage < mTotalPages);
}

void ScoreView::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff12131c));

    if (!mVerovioLoaded) {
        g.setColour(juce::Colours::red);
        g.setFont(18.0f);
        g.drawText("Verovio SMuFL resources failed to load. Ensure 'data' folder is present next to executable.", getLocalBounds(), juce::Justification::centred);
        return;
    }

    if (!mCurrentDrawable) {
        g.setColour(juce::Colours::grey);
        g.setFont(16.0f);
        g.drawText("No musical notation to display for current selection.", getLocalBounds(), juce::Justification::centred);
        return;
    }

    // Draw page backing sheet
    auto bounds = getLocalBounds().reduced(20);
    bounds.removeFromTop(75); // space for toolbars

    float pageW = 210.0f;
    float pageH = 297.0f;
    float aspect = pageH / pageW;

    int sheetW = bounds.getWidth();
    int sheetH = static_cast<int>(sheetW * aspect);
    if (sheetH > bounds.getHeight()) {
        sheetH = bounds.getHeight();
        sheetW = static_cast<int>(sheetH / aspect);
    }

    juce::Rectangle<int> sheetBounds(bounds.getX() + (bounds.getWidth() - sheetW) / 2, bounds.getY() + (bounds.getHeight() - sheetH) / 2, sheetW, sheetH);
    
    g.setColour(juce::Colours::white);
    g.fillRect(sheetBounds);
    g.setColour(juce::Colours::black);
    g.drawRect(sheetBounds, 1);

    // Draw notation page
    mCurrentDrawable->drawWithin(g, sheetBounds.toFloat(), juce::RectanglePlacement::centred | juce::RectanglePlacement::onlyReduceInSize, 1.0f);

    if (const auto* page = dynamic_cast<const ScorePageDrawable*>(mCurrentDrawable.get()))
        paintScoreSelection(g, *page, getPageTransform(), mActiveSelectedNoteId);
}

void ScoreView::resized() {
    auto bounds = getLocalBounds();
    auto topBar = bounds.removeFromTop(38).reduced(4);

    mCloseButton.setBounds(topBar.removeFromRight(80));
    topBar.removeFromRight(10);
    mPrintButton.setBounds(topBar.removeFromRight(80));
    mMusicXmlButton.setBounds(topBar.removeFromRight(90));
    
    topBar.removeFromRight(30);
    mZoomSlider.setBounds(topBar.removeFromRight(120));
    mZoomLabel.setBounds(topBar.removeFromRight(50));

    topBar.removeFromLeft(10);
    mTrackSelector.setBounds(topBar.removeFromLeft(180));

    // Centered navigation elements
    int startX = 210;
    mPrevPageButton.setBounds(startX, 4, 30, 30);
    mPageLabel.setBounds(startX + 35, 4, 100, 30);
    mNextPageButton.setBounds(startX + 140, 4, 30, 30);

    // Palette Toolbar
    auto paletteBar = bounds.removeFromTop(32).reduced(4, 2);
    mAddNoteBtn.setBounds(paletteBar.removeFromLeft(60));
    paletteBar.removeFromLeft(4);
    mDeleteNoteBtn.setBounds(paletteBar.removeFromLeft(60));
    paletteBar.removeFromLeft(12);

    mDurWholeBtn.setBounds(paletteBar.removeFromLeft(40));
    paletteBar.removeFromLeft(2);
    mDurHalfBtn.setBounds(paletteBar.removeFromLeft(40));
    paletteBar.removeFromLeft(2);
    mDurQuarterBtn.setBounds(paletteBar.removeFromLeft(40));
    paletteBar.removeFromLeft(2);
    mDurEighthBtn.setBounds(paletteBar.removeFromLeft(40));
    paletteBar.removeFromLeft(2);
    mDurSixteenthBtn.setBounds(paletteBar.removeFromLeft(45));
    paletteBar.removeFromLeft(12);

    mSharpBtn.setBounds(paletteBar.removeFromLeft(30));
    paletteBar.removeFromLeft(2);
    mFlatBtn.setBounds(paletteBar.removeFromLeft(30));
    paletteBar.removeFromLeft(2);
    mNaturalBtn.setBounds(paletteBar.removeFromLeft(30));
    paletteBar.removeFromLeft(8);
    mCancelExport.setBounds(paletteBar.removeFromLeft(95));
    mExportStatus.setBounds(paletteBar);
}

/** The chooser callback is message-thread-only and guards view/song lifetime. */
void ScoreView::printScore() {
    mFileChooser = std::make_unique<juce::FileChooser>("Export PDF File",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.pdf");
    const auto projectId = mProject.projectId; const auto session = currentSongSession();
    juce::Component::SafePointer<ScoreView> view(this);
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [view, projectId, session](const juce::FileChooser& chooser) {
            if (view == nullptr || view->mProject.projectId != projectId || session != currentSongSession()) return;
            const auto file = chooser.getResult();
            if (file.getFullPathName().isNotEmpty()) view->exportScoreTo(file);
        });
}

void ScoreView::exportScoreTo(const juce::File& destination) {
    std::string error;
    const auto id = enqueueScoreExport(mProject, mSelectedTrackId, destination, static_cast<int>(mZoomScale),
        JobQueue::getSharedJobQueue(), error);
    if (!id.empty()) mExportJobs.push_back(id);
    mExportStatus.setText(id.empty() ? juce::String(error) : "Export queued. Cancel here or in Jobs.", juce::dontSendNotification);
}

/** File chooser is tied to this song and view; export does not enter musical Undo. */
void ScoreView::exportMusicXml() {
    mFileChooser = std::make_unique<juce::FileChooser>("Export MusicXML",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory), "*.musicxml");
    const auto projectId = mProject.projectId; const auto session = currentSongSession();
    juce::Component::SafePointer<ScoreView> view(this);
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [view, projectId, session](const juce::FileChooser& chooser) {
            if (!view || view->mProject.projectId != projectId || session != currentSongSession()) return;
            const auto destination = chooser.getResult(); if (destination == juce::File{}) return;
            ExportMusicXmlCommand command(destination.getFullPathName().toStdString(), view->mSelectedTrackId);
            const bool ok = command.execute(view->mProject);
            view->mExportStatus.setText(ok ? "MusicXML exported. Performance timing unchanged."
                : juce::String(command.getErrorMessage()), juce::dontSendNotification);
        });
}

/** Poll snapshots on the message thread; no worker ever calls back into this view. */
void ScoreView::timerCallback() {
    auto& queue = JobQueue::getSharedJobQueue();
    for (auto it = mExportJobs.begin(); it != mExportJobs.end();) {
        Job job;
        if (!queue.getJob(*it, job)) { it = mExportJobs.erase(it); continue; }
        if (job.projectContext.projectId != mProject.projectId || job.projectContext.sessionGeneration != currentSongSession()) {
            queue.cancelJob(*it); it = mExportJobs.erase(it); continue;
        }
        if (job.status == JobStatus::Done || job.status == JobStatus::Failed || job.status == JobStatus::Cancelled) {
            mExportStatus.setText(job.status == JobStatus::Done ? "PDF exported: " + juce::String(job.resultRef)
                : juce::String(job.error.empty() ? "cancelled: Score export cancelled" : job.error), juce::dontSendNotification);
            it = mExportJobs.erase(it);
        } else ++it;
    }
    mCancelExport.setEnabled(!mExportJobs.empty());
}

} // namespace MusiqueBox
