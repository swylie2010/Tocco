/**
 * MainComponent implementation wiring transport buttons, volume/tempo sliders,
 * and tracks display to commands while piping real-time audio blocks.
 */
#include <ui/MainComponent.h>
#include <state/SectionPlacement.h>
#include <state/SongFeelCommand.h>   // R39
#include <state/StemsFolderImport.h> // R39: Import a Stems Folder
#include <ui/HelpContentComponent.h>
#include <ui/ConnectAiWindow.h>
#include <ui/SpeechReaderInstall.h>
#include <ui/RecordingWordsWindow.h>
#include <ui/IdeasHeardWindow.h>
#include <ui/FitCheckWindow.h>
#include <state/PitchTakeJobs.h>   // Hearing H5b: enqueueIdeaSpotting
#include <ui/HeardSheetWindow.h>
#include <ui/MusicalIdeasWindow.h>
#include <state/WordsReading.h>
#include <state/RecordingWordsCommand.h>
#include <ui/PluginDependenciesPanel.h>
#include <shadow/ShadowStateWriter.h>
#include <engine/PluginParameters.h>
#include <state/MixReport.h>   // F68: meter sentences
#include <state/CapturedTakeClock.h>
#include <agent/McpServer.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/OpenedSongTidy.h>
#include <agent/ServiceRegistry.h>
#include <agent/SongSwitch.h>
#include <engine/PreviewText.h>
#include <engine/InstrumentAudition.h>
#include <engine/TakeAudition.h>
#include <state/TakeOwnership.h>
#include <state/TakeImportCommand.h>
#include <state/CommandVocabulary.h>
#include <state/EditProtection.h>
#include <state/SectionCommands.h>
#include <ui/EditGrid.h>
#include <ui/DragAutoscroll.h>
#include <state/TimingCommands.h>
#include <state/MidiScanUtils.h>
#include <state/PathUtils.h>
#include <state/SessionState.h>
#include <state/VoiceResolver.h>
#include <ui/Icons.h>
#include <ui/ControlHarness.h>
#include <ui/DistributeLyricsDialog.h>
#include <ui/PluginManagerDialog.h>
#include <ui/BuiltInInsertEditorPanel.h>
#include <common/RealTimeTripwire.h>
#include <common/AppPaths.h>
#include <state/ProjectTemplates.h>
#include <ui/TemplatePickerDialog.h>
#include <ui/VersionsPanel.h>
#include <ui/SongNotesPanel.h>
#include <engine/ExportFormats.h>
#include <state/SongNotes.h>
#include <ui/CollaborationPanel.h>
#include <ui/ExploreOptionsPanel.h>
#include <ui/InstrumentFinderPanel.h>
#include <state/UserPatches.h>
#include <ui/StylePacksPanel.h>
#include <ui/RecordSetupPanel.h>
#include <agent/MusicalOptions.h>
#include <theory/MusicalOperations.h>
#include <state/VersionCommands.h>
#include <state/ProjectFilePolicy.h>
#include <state/ProjectPersistence.h>
#include <theory/MusicTheory.h>
#include <common/Version.h>
#include <common/AppLogger.h>
#include <engine/AudioDeviceSettings.h>
#include <engine/MessageThreadWatch.h>
#include <common/SlowSectionLog.h>
#include <limits>
#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <objbase.h>
#endif

namespace MusiqueBox {

static bool shouldShowPlugin(const juce::var& var) {
    if (auto* obj = var.getDynamicObject()) {
        std::string name = obj->getProperty("name").toString().toStdString();
        bool isMock = (name.rfind("Mock ", 0) == 0);
        if (isMock) {
            bool isTest = juce::JUCEApplication::getCommandLineParameters().contains("--headless") || 
                          (juce::JUCEApplication::getInstance() == nullptr) || 
                          (std::getenv("MUSIQUEBOX_TEST") != nullptr);
            return isTest;
        }
    }
    return true;
}

#if JUCE_WINDOWS
#include <windows.h>
static void* doAllocateDeviceManager() {
    return new juce::AudioDeviceManager();
}
static void* createDeviceManagerRaw() {
    __try {
        return doAllocateDeviceManager();
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}
bool gIsHeadlessTesting = true;

static bool executeInitialiseCall(juce::AudioDeviceManager* mgr) {
    if (MusiqueBox::gIsHeadlessTesting) {
        mgr->initialise(0, 0, nullptr, false);
        return true;
    }
    // F73: open the device the way the person (or agent) last chose; until F73 the
    // saved state was nullptr every launch, so a chosen block size was forgotten.
    const auto saved = MusiqueBox::loadAudioDeviceState();
    juce::String res = mgr->initialise(2, 2, saved.get(), true);
    if (res.isEmpty() && mgr != nullptr) {
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        mgr->getAudioDeviceSetup(setup);
        if (setup.inputChannels.findNextSetBit(0) < 0) {
            setup.inputChannels.setRange(0, 2, true);
            mgr->setAudioDeviceSetup(setup, true);
        }
    }
    return res.isEmpty();
}
static char doInitialiseDeviceManager(void* devMgr) {
    __try {
        return executeInitialiseCall(static_cast<juce::AudioDeviceManager*>(devMgr)) ? 1 : 0;
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}
static bool safeInitialiseDeviceManager(juce::AudioDeviceManager* devMgr, juce::String& outFailure) {
    if (devMgr == nullptr) {
        outFailure = "AudioDeviceManager allocation failed";
        return false;
    }
    char res = doInitialiseDeviceManager(devMgr);
    if (res == 1) {
        return true;
    } else if (res == 0) {
        outFailure = "Audio device initialization error";
        return false;
    } else {
        outFailure = "WASAPI / Sound Card Driver Access Violation";
        return false;
    }
}
#else
static juce::AudioDeviceManager* createDeviceManagerRaw() { return new juce::AudioDeviceManager(); }
static bool safeInitialiseDeviceManager(juce::AudioDeviceManager* devMgr, juce::String& outFailure) {
    if (devMgr == nullptr) return false;
    outFailure = devMgr->initialise(2, 2, nullptr, true);
    return true;
}
#endif

MainComponent::MainComponent(ProjectState& project, AudioEngine& engine, UndoStack& undoStack)
    : mProject(project), mEngine(engine), mUndoStack(undoStack) {
    juce::LookAndFeel::setDefaultLookAndFeel(&mMetalLnf);
    setLookAndFeel(&mMetalLnf);

    juce::Component::SafePointer<MainComponent> safeThis(this);
    setGlobalLogListener([safeThis](const std::string& tag, const std::string& msg) {
        if (msg.rfind("ERROR:", 0) == 0 || msg.rfind("WARNING:", 0) == 0) {
            juce::MessageManager::callAsync([safeThis, msg]() {
                if (auto* comp = safeThis.getComponent()) {
                    auto severity = (msg.rfind("ERROR:", 0) == 0) ? MetalStatusBar::Severity::Error : MetalStatusBar::Severity::Warn;
                    comp->mStatusBar.setStatus(msg, severity);
                }
            });
        }
    });

    auto logStep = [](const std::string& step) {
        writeGlobalAppLog("MainComp", step);
    };
    logStep("Step 0: scanServicesDirectory");
    ServiceRegistry::getInstance().scanDefaultServicesDirectory();

    logStep("Step 1: loadRecentFiles");
    try { loadRecentFiles(); } catch (const std::exception& e) { logStep("EXCEPTIONAL ERROR in loadRecentFiles: " + std::string(e.what())); } catch (...) { logStep("UNKNOWN EXCEPTIONAL ERROR in loadRecentFiles"); }
    
    logStep("Step 2: loadUiSettings");
    try { loadUiSettings(); } catch (const std::exception& e) { logStep("EXCEPTIONAL ERROR in loadUiSettings: " + std::string(e.what())); } catch (...) { logStep("UNKNOWN EXCEPTIONAL ERROR in loadUiSettings"); }
    
    logStep("Step 4: AudioDeviceManager creation (A22-6)");
    mDeviceManager = std::unique_ptr<juce::AudioDeviceManager>(static_cast<juce::AudioDeviceManager*>(createDeviceManagerRaw()));
    if (mDeviceManager != nullptr) {
        if (!safeInitialiseDeviceManager(mDeviceManager.get(), mAudioDeviceFailure)) {
            writeGlobalAppLog("MainComp", "AudioDeviceManager init failure: " + mAudioDeviceFailure.toStdString());
        }
        mDeviceManager->addAudioCallback(this);
        // R30 s2: the one preview output lives on the engine and plays through this device.
        mEngine.previews().attachDevice(mDeviceManager.get());
        // F53 s1: dropouts, counted by the device itself; -1 when it cannot say.
        mEngine.setUnderrunProbe([this]() -> int {
            auto* device = mDeviceManager != nullptr ? mDeviceManager->getCurrentAudioDevice() : nullptr;
            return device != nullptr ? device->getXRunCount() : -1;
        });
        mEngine.setDeviceManager(mDeviceManager.get());   // F73: get_audio_device / set_audio_device
    } else {
        mAudioDeviceFailure = "AudioDeviceManager allocation failed";
    }

    logStep("Step 5: initWidgets");
    try { initWidgets(); } catch (const std::exception& e) { logStep("EXCEPTIONAL ERROR in initWidgets: " + std::string(e.what())); } catch (...) { logStep("UNKNOWN EXCEPTIONAL ERROR in initWidgets"); }
    logStep("Step 5.1: initWidgets finished");

    logStep("Step 3: TooltipWindow creation");
    try {
        mTooltipWindow = std::make_unique<juce::TooltipWindow>(nullptr, 700);
        logStep("Step 3.1: TooltipWindow created cleanly on MainComponent");
    } catch (...) {
        logStep("EXCEPTIONAL ERROR in TooltipWindow creation");
    }
    logStep("Step 6: setWantsKeyboardFocus");
    setWantsKeyboardFocus(true);
    logStep("Step 6.1: setWantsKeyboardFocus done");

    logStep("Step 9: MidiDeviceListConnection deferred");
    if (!MusiqueBox::gIsHeadlessTesting) {
        juce::MessageManager::callAsync([safeThis] {
            if (safeThis == nullptr) return;
            try {
                safeThis->mMidiDeviceListConnection = std::make_unique<juce::MidiDeviceListConnection>(
                    juce::MidiDeviceListConnection::make([safeThis] {
                        if (safeThis != nullptr) {
                            safeThis->updateMidiDevices();
                        }
                    })
                );
                writeGlobalAppLog("MainComp", "Step 9.1: MidiDeviceListConnection done");
            } catch (...) {
                writeGlobalAppLog("MainComp", "EXCEPTIONAL ERROR in MidiDeviceListConnection");
            }
        });
        juce::MessageManager::callAsync([safeThis] {
            if (safeThis == nullptr) return;
            writeGlobalAppLog("MainComp", "Step 10: updateMidiDevices");
            try { safeThis->updateMidiDevices(); writeGlobalAppLog("MainComp", "Step 10.1: updateMidiDevices done"); } catch (...) { writeGlobalAppLog("MainComp", "EXCEPTIONAL ERROR in updateMidiDevices"); }

            writeGlobalAppLog("MainComp", "Step 11: cachePresets");
            try { safeThis->cachePresets(); writeGlobalAppLog("MainComp", "Step 11.1: cachePresets done"); } catch (...) { writeGlobalAppLog("MainComp", "EXCEPTIONAL ERROR in cachePresets"); }

            writeGlobalAppLog("MainComp", "Step 12: GuestServiceClient addListener");
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                client->addListener(safeThis.getComponent());
                writeGlobalAppLog("MainComp", "Step 12.1: GuestServiceClient addListener done");
            }
            writeGlobalAppLog("MainComp", "Step 14: MainComponent constructor completed successfully!");
        });
    }

    logStep("Step 13: startTimerHz");
    if (!MusiqueBox::gIsHeadlessTesting) {
        startTimerHz(60);
    }
    logStep("Step 13.1: startTimerHz done");
    logStep("Step 14: checkForCrashRecovery");
    try { checkForCrashRecovery(); logStep("Step 14.1: checkForCrashRecovery done"); } catch (...) { logStep("EXCEPTIONAL ERROR in checkForCrashRecovery"); }
    // The saved Finish was set on the look-and-feel before the widgets existed;
    // apply it once more so Finish-coloured text starts in the right colour.
    applyFinish(mMetalLnf.finishId(), false);
    logStep("MainComponent constructor finished successfully.");
    ControlHarness::setActiveSurface(this);
}

MainComponent::~MainComponent() {
    mMovieWindow.reset();
    mLessonWindow.reset();
    mRemoteWindow.reset();
    mImportErrorAlert.reset();
    invalidateCurrentProjectJobs("Application window closed before the result could be applied");
    CollaborationWorkspace::instance().clearForProject(mProject.projectId, getJobQueue());
    MusicalOptionStore::instance().clearForProject(mProject.projectId);
    if (ControlHarness::activeSurface() == this)
        ControlHarness::setActiveSurface(nullptr);
    mAliveToken.reset();
    setGlobalLogListener(nullptr);
    closeAllPluginEditors();
    mEngine.setPluginEditorOpenPredicate(nullptr);
    mEngine.setStopCallback(nullptr);
    stopTimer();

    juce::File appDataAutosave = toccoApplicationDataDirectory().getChildFile("unsaved.tocco.autosave");
    if (appDataAutosave.existsAsFile()) appDataAutosave.deleteFile();

    if (!mCurrentProjectPath.empty()) {
        juce::File autoSaveFile(mCurrentProjectPath + ".tocco.autosave");
        if (autoSaveFile.existsAsFile()) autoSaveFile.deleteFile();
    }

    mTooltipWindow.reset();
    mKeyboardComponent.reset();
    mLoopBrowserPanel.reset();
    mMixerPanel.reset();
    mPianoRollEditor.reset();

    // R27 sitting 2b. Detach BEFORE releasing, and do not remove either line.
    //
    // juce::MenuBarComponent keeps a RAW, non-owning pointer to its model and
    // calls removeListener on it from its own destructor. mMenuBar is a
    // by-value member, so it is destroyed AFTER this body finishes -- which is
    // why MainComponent.h declares mMenuBarModel before mMenuBar, and says so.
    // Releasing the model here in the BODY defeated that ordering: the model
    // was freed, then ~MenuBarComponent read it. Freed heap is usually still
    // mapped, so the read usually returned rubbish nobody looked at; it faulted
    // only once the allocator recycled the page, which read as "the suite dies
    // about one run in two, somewhere" and was twice blamed on the wrong file.
    // Read out of a minidump on 2026-09-03: MenuBarModel::removeListener <-
    // ~MenuBarComponent <- ~MainComponent, on the main thread.
    mMenuBar.setModel(nullptr);
    mMenuBarModel.reset();
    setLookAndFeel(nullptr);
    // R30 s2: silence any audition and let go of the device BEFORE the device manager is destroyed.
    mEngine.previews().attachDevice(nullptr);
    mEngine.setUnderrunProbe(nullptr);
    mEngine.setDeviceManager(nullptr);   // F73: the engine outlives this window's device manager
    if (mDeviceManager != nullptr) {
        mDeviceManager->removeAudioCallback(this);
    }
    mMidiDeviceListConnection.reset();
    {
        const juce::ScopedLock sl (mMidiDeviceLock);
        if (mDeviceManager != nullptr) {
            for (auto& device : mActiveMidiDevices) {
                mDeviceManager->removeMidiInputDeviceCallback(device.identifier, this);
            }
        }
    }
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        client->removeListener(this);
    }
}

void MainComponent::initWidgets() {
    auto logW = [](const std::string& step) {
        writeGlobalAppLog("initWidgets", step);
    };
    logW("initButtons");
    initButtons();
    logW("initSliders");
    initSliders();
    logW("initSynthSliders");
    initSynthSliders();

    logW("mHeaderViewport setup");
    mHeaderViewport.setViewedComponent(&mHeaderStack, false);
    mHeaderViewport.setScrollBarsShown(false, false);
    mHeaderViewport.addMouseListener(this, true); // Intercept mouse wheel events for vertical scrolling (UX1-Scroll)
    addAndMakeVisible(mHeaderViewport);
    logW("mHeaderViewport setup done");

    mPlayheadLabel.setFont(juce::Font(24.0f, juce::Font::bold));
    mPlayheadLabel.setJustificationType(juce::Justification::centred);
    // Not shown since 2026-09-17: the LCD's Bar.Beat.Tick already says where the
    // playhead is. The label is still kept current for anything reading it.
    logW("mPlayheadLabel setup done");

    mArmedTrackLabel.setFont(juce::Font(13.0f, juce::Font::bold));
    mArmedTrackLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(mArmedTrackLabel);
    logW("mArmedTrackLabel setup done");

    mSnapCombo.addItem("Snap: Bar", 1);
    mSnapCombo.addItem("Snap: Beat", 2);
    mSnapCombo.addItem("Snap: 1/4 Beat", 3);
    mSnapCombo.addItem("Snap: 1/8 Beat", 4);
    mSnapCombo.addItem("Snap: 1/16 Beat", 5);
    
    mEngine.setPluginEditorOpenPredicate([this](juce::AudioPluginInstance* instance) {
        for (const auto& pair : mPluginWindows) {
            if (pair.second != nullptr && pair.second->getContentComponent() != nullptr) {
                if (auto* editor = instance->getActiveEditor()) {
                    if (pair.second->getContentComponent() == editor || pair.second->getContentComponent()->isParentOf(editor)) return true;
                }
                // Fallback check if plugin instance matches key trackId:pluginId in window map
                auto colonPos = pair.first.find(':');
                if (colonPos != std::string::npos) {
                    std::string tId = pair.first.substr(0, colonPos);
                    std::string pId = pair.first.substr(colonPos + 1);
                    if (mEngine.getPluginInstance(tId, pId) == instance) return true;
                }
            }
        }
        return false;
    });
    mSnapCombo.addItem("Snap: Triplet (1/3 Beat)", 6);
    mSnapCombo.addItem("Snap: Off", 7);
    mSnapCombo.setSelectedId(2);
    mSnapCombo.addListener(this);
    addAndMakeVisible(mSnapCombo);
    logW("mSnapCombo setup done");

    mAutomationParamCombo.addItem("Volume", 1);
    mAutomationParamCombo.addItem("Pan", 2);
    mAutomationParamCombo.setSelectedId(1);
    mAutomationParamCombo.addListener(this);
    mAutomationParamCombo.setVisible(mAutomationMode);
    addChildComponent(mAutomationParamCombo);
    logW("mAutomationParamCombo setup done");

    logW("mPianoRollEditor creation entry");
    try {
        mPianoRollEditor = std::make_unique<PianoRollEditor>(mProject, mEngine, mUndoStack, [this]() {
            mActiveRegionId = "";
            mActiveTrackId = "";
            showPianoRoll(false);
        });
        mPianoRollEditor->setSnapFunction([this](double beat) {
            return snapBeat(beat);
        });
        mPianoRollEditor->setOnDistributeLyrics([this](const std::string& rId) {
            showDistributeLyricsDialog(rId);
        });
        addAndMakeVisible(mPianoRollEditor.get());
        logW("mPianoRollEditor created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mPianoRollEditor: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mPianoRollEditor");
    }

    showPianoRoll(false);

    mInstrumentPickerCombo.addListener(this);
    mInstrumentPickerCombo.setVisible(false);
    addAndMakeVisible(mInstrumentPickerCombo);
    addAndMakeVisible(mInstrumentPickerLabel);

    mPresetPickerCombo.addListener(this);
    mPresetPickerCombo.setVisible(false);
    addAndMakeVisible(mPresetPickerCombo);
    addAndMakeVisible(mPresetPickerLabel);

    mDrummerStyleCombo.clear();
    int styleComboId = 1;
    for (const auto& styleInfo : DrummerPatternEngine::getAvailableStyles()) {
        mDrummerStyleCombo.addItem(styleInfo.displayName, styleComboId++);
    }
    mDrummerStyleCombo.setSelectedId(1);
    mDrummerStyleCombo.setTooltip("What the drummer plays. Each style says what it plays underneath.");
    mDrummerStyleCombo.addListener(this);
    mDrummerStyleCombo.setVisible(false);
    addAndMakeVisible(mDrummerStyleCombo);

    mDrummerStyleLabel.setText("Drummer Style", juce::dontSendNotification);
    mDrummerStyleLabel.setFont(juce::Font(12.0f));
    mDrummerStyleLabel.setVisible(false);
    addAndMakeVisible(mDrummerStyleLabel);

    mDrummerMeterWarningLabel.setFont(juce::Font(11.0f, juce::Font::italic));
    mDrummerMeterWarningLabel.setColour(juce::Label::textColourId, juce::Colour(0xffef4444));
    mDrummerMeterWarningLabel.setVisible(false);
    addAndMakeVisible(mDrummerMeterWarningLabel);

    setupLinearSlider(mDrummerIntensitySlider, mDrummerIntensityLabel, 0.0, 1.0, 0.5, juce::Colour(0xffec4899));
    // F65: words a musician uses. One command when the slider is let go -- not one per
    // pixel of a drag, each of which used to re-generate the whole track.
    mDrummerIntensityLabel.setText("Soft to loud", juce::dontSendNotification);
    mDrummerIntensitySlider.setChangeNotificationOnlyOnRelease(true);
    mDrummerIntensitySlider.setVisible(false);
    mDrummerIntensityLabel.setVisible(false);

    setupLinearSlider(mDrummerComplexitySlider, mDrummerComplexityLabel, 0.0, 1.0, 0.5, juce::Colour(0xff8b5cf6));
    mDrummerComplexityLabel.setText("Simple to busy", juce::dontSendNotification);
    mDrummerComplexitySlider.setChangeNotificationOnlyOnRelease(true);
    mDrummerComplexitySlider.setVisible(false);
    mDrummerComplexityLabel.setVisible(false);

    mDrummerFillButton.addListener(this);
    mDrummerFillButton.setVisible(false);
    addAndMakeVisible(mDrummerFillButton);

    mDrummerGenerateButton.addListener(this);
    mDrummerGenerateButton.setVisible(false);
    addAndMakeVisible(mDrummerGenerateButton);
    setupDrummerControls();
    setupSoundControls();   // F67
    setupRigWindow();       // F70

    mDrummerMeterWarningLabel.setFont(juce::Font(11.0f, juce::Font::italic));
    mDrummerMeterWarningLabel.setColour(juce::Label::textColourId, juce::Colour(0xffef4444));
    mDrummerMeterWarningLabel.setVisible(false);
    addChildComponent(mDrummerMeterWarningLabel);

    addAndMakeVisible(mStatusBar);
    mJobTrayPanel = std::make_unique<JobTrayPanel>(getJobQueue());
    mJobTrayPanel->setOnResumeJob([this](const std::string& jobId) {
        executeCommandWithGUIFeedback(std::make_unique<ResumeJobCommand>(jobId));
    });
    mJobTrayPanel->setOnDiscardJob([this](const std::string& jobId) {
        executeCommandWithGUIFeedback(std::make_unique<DiscardJobCommand>(jobId));
    });
    mStatusBar.setJobTrayPanel(mJobTrayPanel.get());
    addAndMakeVisible(mLcd);
    initLcdCallbacks();
    mPlayhead.setVisible(false);
    addChildComponent(mPlayhead);

    // Finish menu: swaps the whole metal palette live (roadmap v9 M1).
    mFinishButton.onClick = [this] { showFinishMenu(); };
    addAndMakeVisible(mFinishButton);

    // Initialize responsive toolbar controls and drawer (v9 M5)
    mMenuButton.onClick = [this] {
        if (mMenuBarModel) {
            juce::PopupMenu menu;
            auto names = mMenuBarModel->getMenuBarNames();
            for (int i = 0; i < names.size(); ++i) {
                menu.addSubMenu(names[i], mMenuBarModel->getMenuForIndex(i, names[i]));
            }
            menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mMenuButton),
                               [this](int /*result*/) {});
        }
    };
    addAndMakeVisible(mMenuButton);
    mMenuButton.setVisible(false);

    mPanelsButton.onClick = [this] {
        juce::PopupMenu menu;
        menu.addItem(1, "Loops Panel", true, mLoopBrowserPanel && mLoopBrowserPanel->isVisible());
        menu.addItem(2, "Automation Mode", true, mAutomationMode);
        menu.addItem(3, "Mixer Panel", true, mMixerPanel && mMixerPanel->isVisible());
        
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mPanelsButton),
                           [this](int result) {
                               if (result == 1) {
                                   mLoopBrowserButton.triggerClick();
                               } else if (result == 2) {
                                   mAutomationButton.triggerClick();
                               } else if (result == 3) {
                                   mMixerToggleButton.triggerClick();
                               }
                           });
    };
    addAndMakeVisible(mPanelsButton);
    mPanelsButton.setVisible(false);

    mOverflowButton.onClick = [this] {
        mDrawerOpen = !mDrawerOpen;
        resized();
    };
    addAndMakeVisible(mOverflowButton);
    mOverflowButton.setVisible(false);

    addChildComponent(mDrawer);

    logW("mLoopBrowserPanel creation");
    try {
        mLoopBrowserPanel = std::make_unique<LoopBrowserPanel>(mProject, mEngine, mDeviceManager.get());
        addChildComponent(mLoopBrowserPanel.get());
        logW("mLoopBrowserPanel created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mLoopBrowserPanel: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mLoopBrowserPanel");
    }

    logW("mMixerPanel creation");
    createMasterInsertList();
    MixerPanel::Widgets mw;
    mw.volumeLabel = &mVolumeLabel;             mw.volumeSlider = &mVolumeSlider;
    mw.instrumentLabel = &mInstrumentPickerLabel; mw.instrumentCombo = &mInstrumentPickerCombo;
    mw.presetLabel = &mPresetPickerLabel;       mw.presetCombo = &mPresetPickerCombo;
    mw.waveLabel = &mWaveShapeLabel;            mw.waveCombo = &mWaveShapeCombo;
    mw.attackLabel = &mAttackLabel;             mw.attackSlider = &mAttackSlider;
    mw.decayLabel = &mDecayLabel;               mw.decaySlider = &mDecaySlider;
    mw.sustainLabel = &mSustainLabel;           mw.sustainSlider = &mSustainSlider;
    mw.releaseLabel = &mReleaseLabel;           mw.releaseSlider = &mReleaseSlider;
    mw.editRegionButton = &mEditRegionButton;
    mw.drummerStyleLabel = &mDrummerStyleLabel;       mw.drummerStyleCombo = &mDrummerStyleCombo;
    mw.drummerIntensityLabel = &mDrummerIntensityLabel; mw.drummerIntensitySlider = &mDrummerIntensitySlider;
    mw.drummerComplexityLabel = &mDrummerComplexityLabel; mw.drummerComplexitySlider = &mDrummerComplexitySlider;
    mw.drummerFillButton = &mDrummerFillButton;       mw.drummerGenerateButton = &mDrummerGenerateButton;
    mw.drummerMeterWarningLabel = &mDrummerMeterWarningLabel;
    mw.drummerControls = &mDrummerControls;
    mw.soundControlsButton = &mSoundControlsButton;   // F67
    mw.rigButton = &mRigButton;                       // F70
    mw.masterMuteButton = &mMasterMuteButton;
    mw.masterDimButton  = &mMasterDimButton;
    mw.masterMonoButton = &mMasterMonoButton;
    mw.masterClipResetButton = &mMasterResetClipButton;
    mw.masterLoudnessLabel   = &mMasterLoudnessLabel;
    mw.referenceLoadButton    = &mReferenceLoadButton;
    mw.referenceActiveButton  = &mReferenceActiveButton;
    mw.referenceMatchButton   = &mReferenceMatchButton;
    mw.masterOutputCombo = &mMasterOutputCombo;
    // F33c s1, found while building rule 3 and NOT named in the spec: these two
    // were never assigned anywhere, and MixerPanel::resized() lays out the whole
    // master column inside `if (mW.masterSlider != nullptr)`. So the master
    // fader, mute, dim, mono, clip reset, loudness readout, Ref A/B, Match LUFS,
    // the output combo and the EQ curve were every one of them adopted as
    // children, made visible, and never given bounds. Two lines, and the master
    // strip has a size on screen for the first time.
    mw.masterLabel  = &mMasterVolumeLabel;
    mw.masterSlider = &mMasterVolumeSlider;
    mw.masterInsertList   = mMasterInsertList.get();
    mw.masterPresetButton = &mMasterPresetButton;
    try {
        mMixerPanel = std::make_unique<MixerPanel>(mw);
        addChildComponent(mMixerPanel.get());
        logW("mMixerPanel created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mMixerPanel: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mMixerPanel");
    }

    logW("mKeyboardComponent creation");
    try {
        mKeyboardComponent = std::make_unique<KeyboardComponent>(mKeyboardState);
        addChildComponent(mKeyboardComponent.get());
        mKeyboardComponent->setVisible(mMusicalTypingActive);
        logW("mKeyboardComponent created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mKeyboardComponent: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mKeyboardComponent");
    }

    logW("mTempoLane creation");
    try {
        mTempoLane = std::make_unique<TempoLaneComponent>(mProject, mUndoStack, mEngine, mTimelineTransform);
        addChildComponent(mTempoLane.get());
        mTempoLane->setVisible(false);
        logW("mTempoLane created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mTempoLane: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mTempoLane");
    }

    logW("mTimeSigStrip creation");
    try {
        mTimeSigStrip = std::make_unique<TimeSignatureStripComponent>(mProject, mUndoStack, mEngine, mTimelineTransform);
        addChildComponent(mTimeSigStrip.get());
        mTimeSigStrip->setVisible(false);
        mTranspositionLane = std::make_unique<TranspositionLaneComponent>(mProject, mUndoStack, mTimelineTransform,
            [this](double beat) { return snapBeat(beat); });
        addChildComponent(mTranspositionLane.get());
        logW("mTimeSigStrip created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mTimeSigStrip: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mTimeSigStrip");
    }

    logW("mListenPanel creation");
    try {
        mListenPanel = std::make_unique<ListenPanel>(mProject, mEngine);
        mListenPanel->onCritiqueRequested = [this](double sb, double eb) {
            executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "critique_range", "", sb, eb));
        };
        addChildComponent(mListenPanel.get());
        mListenPanel->setVisible(false);
        logW("mListenPanel created successfully");
    } catch (const std::exception& e) {
        logW("EXCEPTIONAL ERROR creating mListenPanel: " + std::string(e.what()));
    } catch (...) {
        logW("UNKNOWN EXCEPTIONAL ERROR creating mListenPanel");
    }

    logW("mKeyboardComponent callbacks");
    mKeyboardComponent->onNoteOn = [this](int note, float vel) {
        mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOn(1, note, vel));
        handleRecordNoteOn(note, vel);
    };
    mKeyboardComponent->onNoteOnWithCents = [this](int note, double cents, float vel) {
        mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOn(1, note, vel));
        handleRecordNoteOn(note, vel, -1, cents);
    };
    mKeyboardComponent->onNoteOff = [this](int note) {
        mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOff(1, note, 0.0f));
        handleRecordNoteOff(note);
    };
    mKeyboardComponent->onHide = [this] {
        mMusicalTypingActive = false;
        mMusicalTypingButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1f212a));
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) mKeyboardComponent->setVisible(false);
        resized();
        repaint();
    };
    mKeyboardComponent->onOctaveChanged = [this](int newOctave) {
        mBaseOctave = juce::jlimit(1, 9, newOctave);
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) mKeyboardComponent->setOctave(mBaseOctave);
    };
    mKeyboardComponent->onSoundChanged = [this](int presetId) {
        mPresetPickerCombo.setSelectedId(presetId, juce::sendNotification);
    };

    logW("mMixerPanel callbacks");
    mMixerPanel->console().onInstrumentClick = [this](const std::string& id, juce::Component* comp) {
        showInstrumentPickerMenu(id, comp);
    };

    // F68 s2: a fader or pan drag is either a recording gesture (Touch/Latch while the
    // song plays: one Undo, the static value untouched) or a plain move of the static
    // value (one Undo on release). Both live in MainComponentMixGestures.cpp.
    mMixerPanel->console().onVolumeDragStarted = [this](const std::string& id, float db) { beginStripDrag(id, "volume", db); };
    mMixerPanel->console().onVolumeDragEnded = [this](const std::string& id, float db) { endStripDrag(id, "volume", db); };
    mMixerPanel->console().onVolumeChanged = [this](const std::string& id, float db) { moveStripControl(id, "volume", db); };
    mMixerPanel->console().onPanDragStarted = [this](const std::string& id, float p) { beginStripDrag(id, "pan", p); };
    mMixerPanel->console().onPanDragEnded = [this](const std::string& id, float p) { endStripDrag(id, "pan", p); };
    mMixerPanel->console().onPanChanged = [this](const std::string& id, float p) { moveStripControl(id, "pan", p); };
    mMixerPanel->console().onMuteToggled = [this](const std::string& id) {
        mUndoStack.executeCommand(std::make_unique<ToggleMuteCommand>(id), mProject);
    };
    mMixerPanel->console().onSoloToggled = [this](const std::string& id) {
        mUndoStack.executeCommand(std::make_unique<ToggleSoloCommand>(id), mProject);
    };
    mMixerPanel->console().onSelect = [this](const std::string& id) {
        mActiveTrackId = id;
        syncTrackHeaders();
        resized();
    };
    mMixerPanel->console().onAutomationModeChanged = [this](const std::string& id, TrackAutomationMode mode) {
        mUndoStack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>(id, mode), mProject);
        syncEngineTracks(mProject, mEngine);
    };
    mMixerPanel->console().onNameRenamed = [this](const std::string& id, const std::string& newName) {
        mUndoStack.executeCommand(std::make_unique<RenameTrackCommand>(id, newName), mProject);
    };
    mMixerPanel->console().onOutputChanged = [this](const std::string& id, const std::string& targetOutputTrackId) {
        mUndoStack.executeCommand(std::make_unique<SetTrackOutputCommand>(mEngine, id, targetOutputTrackId), mProject);
    };
    mMixerPanel->console().onApplyChannelStripPreset = [this](const std::string& id, const std::string& presetPath) {
        executeCommandWithGUIFeedback(std::make_unique<ApplyChannelStripPresetCommand>(mEngine, id, presetPath));
    };
    mMixerPanel->console().onSendLevelDragStarted = [this](const std::string& id, const std::string& targetBusId, float db) {
        mActiveHeaderConsoleDragTrackId = id;
        mActiveHeaderConsoleDragStartValue = db;
        mActiveHeaderConsoleDragExisted = false;
        mIsDraggingHeaderConsoleFader = true;
        if (auto* t = findTrack(mProject, id)) {
            auto it = std::find_if(t->sends.begin(), t->sends.end(),
                                   [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; });
            if (it != t->sends.end()) {
                mActiveHeaderConsoleDragExisted = true;
                mActiveHeaderConsoleDragStartValue = it->sendLevelDb;
            }
        }
    };
    mMixerPanel->console().onSendLevelDragEnded = [this](const std::string& id, const std::string& targetBusId, float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            mIsDraggingHeaderConsoleFader = false;
            if (auto* t = findTrack(mProject, id)) {
                if (mActiveHeaderConsoleDragExisted) {
                    auto it = std::find_if(t->sends.begin(), t->sends.end(),
                                           [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; });
                    if (it != t->sends.end()) {
                        it->sendLevelDb = mActiveHeaderConsoleDragStartValue;
                    }
                } else {
                    t->sends.erase(std::remove_if(t->sends.begin(), t->sends.end(),
                                                  [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; }),
                                   t->sends.end());
                }
            }
            bool isPre = false;
            bool isBypassed = false;
            if (auto* t = findTrack(mProject, id)) {
                auto it = std::find_if(t->sends.begin(), t->sends.end(),
                                       [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; });
                if (it != t->sends.end()) {
                    isPre = it->isPreFader;
                    isBypassed = it->isBypassed;
                }
            }
            mUndoStack.executeCommand(std::make_unique<SetAuxSendCommand>(mEngine, id, targetBusId, db, isPre, isBypassed), mProject);
        }
    };
    mMixerPanel->console().onSendLevelChanged = [this](const std::string& id, const std::string& targetBusId, float db) {
        bool isPre = false;
        bool isBypassed = false;
        if (auto* t = findTrack(mProject, id)) {
            auto it = std::find_if(t->sends.begin(), t->sends.end(),
                                   [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; });
            if (it != t->sends.end()) {
                isPre = it->isPreFader;
                isBypassed = it->isBypassed;
            }
        }
        mUndoStack.executeCommand(std::make_unique<SetAuxSendCommand>(mEngine, id, targetBusId, db, isPre, isBypassed), mProject);
    };
    mMixerPanel->onEnterThisTrack = [this] { updateParamsPanel(); };

    // F33c s3 rule 4: dragging a node on the master EQ curve lands on the undo
    // stack through the insert-parameter command that already exists. The
    // component works out WHICH parameters moved; the command is issued here,
    // because MixerPanel positions controls and MainComponent owns the wiring
    // (rule S3). One command per changed parameter, so a diagonal drag is two
    // undo steps -- the alternative is a new compound command, which is a
    // proposal in this sitting's notes and not something to invent here.
    mMixerPanel->masterEqCurve().onBandDragged =
        [this](const std::string& effectId, const std::vector<std::pair<std::string, float>>& changed) {
            for (const auto& [paramName, value] : changed) {
                mUndoStack.executeCommand(
                    std::make_unique<SetInsertEffectParameterCommand>(
                        mEngine, std::string(kMasterDestinationId), effectId, paramName, value),
                    mProject);
            }
            syncMixerUiToState();
        };

    logW("initTooltips");
    initTooltips();
    logW("initMenuBar");
    initMenuBar();
    logW("initWidgets finished successfully");
}

void MainComponent::initMenuBar() {
    auto logM = [](const std::string& step) {
        writeGlobalAppLog("initMenuBar", step);
    };
    logM("initMenuBar entry");
    AppMenuBarModel::Callbacks cb;
    // Task 7: the always-visible menu bar. Every callback below is a thin
    // lambda that either calls an EXISTING MainComponent method directly, or
    // (for actions whose logic today only lives inline inside buttonClicked)
    // replays the exact toolbar-button click path -- so the menu never
    // reimplements logic that already exists (rule S3).

    // --- File ---
    // New must go through the same unsaved-changes guard the old File-button
    // popup used (askToSaveChanges) -- calling createNewProject() directly
    // would silently discard unsaved work, since the button was previously
    // the only path to New. Same async continuation as Ctrl+N below.
    cb.newProject     = [this] { askToSaveChanges([this](bool proceed) { if (proceed) createNewProject(); }); };
    cb.newFromTemplate = [this] { askToSaveChanges([this](bool proceed) { if (proceed) createNewProjectWithTemplate(); }); };
    cb.openProject    = [this] { openProject(); };
    cb.openWithoutPlugins = [this] { openProject(true); };
    cb.saveProject    = [this] { saveProject(); };
    cb.saveProjectAs  = [this] { saveProjectAs(); };
    cb.importFile     = [this] { triggerImportFileDialog(); };
    cb.importStemsFolder = [this] { triggerImportStemsFolderDialog(); };   // R39
    cb.analyzeSong    = [this] { triggerAnalyzeSongCommand(); };
    cb.adoptAnalysis  = [this] { mUndoStack.executeCommand(std::make_unique<AdoptAnalysisCommand>(), mProject); };
    cb.separateStems  = [this] { triggerSeparateStemsCommand(); };
    cb.exportFile     = [this] { triggerExportCommand(); };
    cb.exportForOstinati = [this] { triggerExportForOstinatiCommand(); };
    cb.exportMidiFile = [this] { triggerExportMidiCommand(); };
    cb.exportMusicXml = [this] { triggerExportMusicXmlCommand(); };
    cb.printScore     = [this] {
        if (!mScoreView) {
            // R20 s4: mUndoStack, not a leaked private one. Every score edit was
            // properly command-routed -- into an UndoStack nobody owned, so the
            // note moved on screen, never reached the engine, could not be undone
            // and did not mark the project unsaved.
            mScoreView = std::make_unique<ScoreView>(mProject, mUndoStack, [this] { toggleScoreView(); });
            addChildComponent(*mScoreView);
        }
        mScoreView->printScore();
    };
    cb.setProjectKey  = [this] { showSetProjectKeyMenu(); };
    cb.checkProjectAudio = [this] { checkProjectAudio(); };
    cb.relinkMissingAudio = [this] { relinkMissingAudio(); };
    // R20 s3: the six that had no place to click, plus the pitch editor (s4).
    cb.exportStems        = [this] { triggerExportStemsCommand(); };
    cb.finishSong         = [this] { triggerPublishSongCommand(); };
    cb.archiveProject     = [this] { triggerArchiveProjectCommand(); };
    cb.songNotes          = [this] { showSongNotesWindow(); };
    cb.songFeel           = [this] { showSongFeelQuestion(); };   // R39
    cb.whatIHeard         = [this] { showWhatIHeardWindow(); };
    cb.musicalIdeas       = [] { showMusicalIdeasWindow(); };
    cb.proposeArrangement = [this] { triggerProposeArrangementCommand(); };
    cb.generateVariation  = [this] { triggerGenerateVariationCommand(); };
    cb.keepVariation      = [this] { triggerAcceptVariationCommand(); };
    cb.compareVariation   = [this] { setVariationAuditionSource(!mVariationAuditionActive); };
    cb.discardVariation   = [this] { discardVariation(); };
    cb.openPitchEditor    = [this] { togglePitchEditor(); };
    cb.openTimingEditor   = [this] { toggleTimingEditor(); };
    cb.saveNamedVersion   = [this] { showSaveNamedVersionDialog(); };
    cb.showVersions       = [this] { showVersionsWindow(); };
    cb.getRecentFiles = [this] { return mRecentFiles; };
    cb.openRecentFile = [this](std::string path) { askToSaveChanges([this, path](bool proceed) { if (proceed) openProjectFile(path); }); };

    // --- Edit / Playback / View(Loops+Mixer) ---
    // buttonClicked() already branches on these exact pointers; replaying a
    // click through it reuses that logic verbatim instead of duplicating it.
    // (Safe for these buttons specifically -- none of them use JUCE's
    // clickingTogglesState, so there's no toggle-state a synthetic call could
    // desync from a real mouse click.)
    cb.undo           = [this] { buttonClicked(&mUndoButton); };
    cb.redo           = [this] { buttonClicked(&mRedoButton); };
    cb.cut            = [this] { handleClipboardShortcuts('x', juce::KeyPress('x', juce::ModifierKeys::commandModifier, 0)); };
    cb.copy           = [this] { handleClipboardShortcuts('c', juce::KeyPress('c', juce::ModifierKeys::commandModifier, 0)); };
    cb.paste          = [this] { handleClipboardShortcuts('v', juce::KeyPress('v', juce::ModifierKeys::commandModifier, 0)); };
    cb.play           = [this] { buttonClicked(&mPlayButton); };
    cb.stop            = [this] { buttonClicked(&mStopButton); };
    cb.record          = [this] { buttonClicked(&mRecordButton); };
    // onPunchBraceDrag
    cb.togglePunch     = [this] { executeCommandWithGUIFeedback(std::make_unique<TogglePunchCommand>(mEngine, !mProject.punchEnabled)); };
    // R30 s1: ranges are edited on purpose, from the menu, never by the ruler.
    cb.toggleCycle       = [this] { executeCommandWithGUIFeedback(std::make_unique<SetCycleEnabledCommand>(!mProject.loopActive, &mEngine)); repaint(); };
    cb.editCycleRange    = [this] { setRangeEditMode(RangeEditMode::Cycle); };
    cb.clearCycle        = [this] { clearCycleRange(); };
    cb.editPunchRange    = [this] { setRangeEditMode(RangeEditMode::Punch); };
    cb.cycleActive       = [this] { return mProject.loopActive; };
    cb.cycleRangeExists  = [this] { return mProject.loopEnd > mProject.loopStart; };
    cb.editingCycleRange = [this] { return mRangeEditMode == RangeEditMode::Cycle; };
    cb.editingPunchRange = [this] { return mRangeEditMode == RangeEditMode::Punch; };
    cb.toggleLoops     = [this] { buttonClicked(&mLoopBrowserButton); };
    cb.toggleMixer      = [this] { buttonClicked(&mMixerToggleButton); };
    cb.toggleListen     = [this] { toggleListenPanel(); };

    // mAutomationButton IS a clickingTogglesState button: a real click has
    // JUCE flip its toggle state before buttonClicked() runs, but a synthetic
    // buttonClicked() call would not, so read the CURRENT state and flip it
    // by calling toggleAutomationMode() -- the same method the button
    // ultimately calls -- directly.
    cb.toggleAutomation = [this] { toggleAutomationMode(!mAutomationMode); };
    cb.toggleScore      = [this] { toggleScoreView(); };
    cb.toggleTempoLane  = [this] { toggleTempoLane(); };
    cb.transposeProject = [this] { promptTransposeProject(); };

    // --- Track (kept light per S3) ---
    cb.addMidiTrack  = [this] { triggerAddTrackCommand(); };
    cb.addAudioTrack = [this] { triggerAddAudioTrackCommand(); };
    cb.addGuitarBassTrack = [this] { addGuitarBassTrack(); };   // F70
    cb.addDrummerTrack = [this] { triggerAddDrummerTrackCommand(); };
    cb.addBusTrack = [this] { triggerAddBusTrackCommand(); };

    // --- Options ---
    cb.importMovie = [this] { triggerImportMovieDialog(); };
    cb.showMovie = [this] { showMovieWindow(); };
    cb.showLessons = [this] { showLessonWindow(); };
    cb.showRemote = [this] { showRemoteWindow(); };
    cb.exportMovie = [this] { triggerMovieExportDialog(); };
    cb.showFinishMenu    = [this] { showFinishMenu(); };
    cb.showAudioSettings = [this] { showAudioSettings(); };
    // Driver trim by hand. Calibrate Latency measures it; this is for nudging it.
    cb.adjustDriverTrim = [this] {
        auto* aw = new juce::AlertWindow("Driver Trim",
            "Shifts recordings earlier or later to make up for audio interface delay, "
            "in milliseconds (-200 to 200). Calibrate Latency measures it for you.",
            juce::AlertWindow::QuestionIcon);
        aw->addTextEditor("ms", juce::String(mManualLatencySlider.getValue(), 1), "Milliseconds:");
        aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
        aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
        aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw](int res) {
            const auto text = aw->getTextEditorContents("ms").trim();
            const double ms = text.getDoubleValue();
            if (res == 1 && text.containsAnyOf("0123456789") && ms >= -200.0 && ms <= 200.0) {
                mManualLatencySlider.setValue(ms, juce::dontSendNotification);
                mEngine.setManualLatencyOffsetMs(ms);
            } else if (res == 1) {
                mStatusBar.setStatus("Driver trim not changed: type a number from -200 to 200.",
                                     MetalStatusBar::Severity::Warn);
            }
            delete aw;
        }));
    };
    cb.toggleFinishButton = [this] {
        mShowFinishButtonInToolbar = !mShowFinishButtonInToolbar;
        saveUiSettings();
        updateToolbarLayout();
        resized();
    };
    cb.finishButtonVisible = [this] { return mShowFinishButtonInToolbar; };
    cb.checkAudioSafety = [this] {
        RunRealtimeSelfTestCommand cmd;
        cmd.execute(mProject);
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon,
            "Audio Safety Check",
            cmd.getResultMessage(),
            "OK"
        );
    };
    // F53 s1: the same report the agent reads with get_resource_report.
    cb.showMemoryAndResources = [this] {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Memory and Resources",
            juce::String::fromUTF8(resourceReportForPerson(mEngine.buildResourceReport()).c_str()), "OK");
    };
    // R32: register Tocco with the AI apps on this PC (agent/AiConnections.h).
    cb.showConnectAi = [] { openConnectAiWindow(); };
    cb.addSection = [this] { addSectionAtPlayhead(); };
    cb.toggleGeneratedAudioCleanup = [this] {
        mUndoStack.executeCommand(std::make_unique<SetStoragePolicyCommand>(!mProject.enableStorageCleanup), mProject);
        repaint();
    };
    cb.generatedAudioCleanupEnabled = [this] { return mProject.enableStorageCleanup; };
    cb.runControlHarness = [this] {
        const auto report = runControlHarness(true);
        // In the real window the check runs in a separate test copy and its
        // report opens when that copy finishes; say so now, not in a minute.
        if (!gIsHeadlessTesting)
            mStatusBar.setStatus(report.entries.empty() ? "" : report.entries.front().failure,
                                 MetalStatusBar::Severity::Ok);
        else
            showControlHarnessReport();
    };
    cb.showControlHarnessReport = [this] { showControlHarnessReport(); };
    cb.scanPlugins       = [this] { 
        auto dialog = std::make_unique<PluginManagerDialog>(mEngine, mUndoStack, mProject);
        juce::DialogWindow::LaunchOptions opt;
        opt.dialogTitle = "Plugin Manager";
        opt.content.release();
        opt.content.set(dialog.release(), true);
        opt.componentToCentreAround = this;
        opt.dialogBackgroundColour = juce::Colour(0xff222222);
        opt.escapeKeyTriggersCloseButton = true;
        opt.useNativeTitleBar = true;
        opt.resizable = false;
        opt.launchAsync();
    };

    // --- Help (kept light per S3) ---
    cb.showHelp = [this] { showHelpWindow(); };
    cb.showLicenceReport = [this] { showLicenceReportWindow(); };
    cb.verifyLoopPack = [this] { showLoopPackVerificationWindow(); };
    cb.showMusicalOperations = [this] { showMusicalOperationsWindow(); };
    cb.installSpeechReader = [] { showSpeechReaderInstall(""); };
    cb.showStylePacks = [this] { showStylePacksWindow(); };
    cb.toggleMetronome = [this] { toggleMetronome(); };
    cb.toggleCountIn = [this] { toggleCountIn(); };
    cb.showRecordSetup = [this] { showRecordSetupWindow(); };
    cb.showAbout = [this] { showAboutWindow(); };

    // --- Read-only state for menu ticks/enablement ---
    cb.loopsVisible    = [this] { return mLoopBrowserVisible; };
    cb.mixerVisible     = [this] { return mMixerVisible; };
    cb.listenVisible    = [this] { return mListenPanelVisible && mListenPanel && mListenPanel->isVisible(); };
    cb.automationActive = [this] { return false; };
    cb.scoreVisible     = [this] { return mScoreView != nullptr && mScoreView->isVisible(); };
    cb.tempoLaneVisible = [this] { return mTempoLaneVisible; };
    cb.punchActive      = [this] { return mProject.punchEnabled; };
    cb.metronomeOn      = [this] { return mProject.metronomeEnabled; };
    cb.countInOn        = [this] { return mProject.countInEnabled; };
    cb.canUndo = [this] { return mUndoStack.canUndo(); };
    cb.canRedo = [this] { return mUndoStack.canRedo(); };

    logM("addAndMakeVisible(mMenuBar)");
    mMenuBar.setLookAndFeel(&mMetalLnf);
    addAndMakeVisible(mMenuBar);
    logM("AppMenuBarModel instantiation");
    mMenuBarModel = std::make_unique<AppMenuBarModel>(std::move(cb));
    logM("mMenuBar.setModel start");
    try {
        mMenuBar.setModel(mMenuBarModel.get());
        logM("mMenuBar.setModel completed cleanly");
    } catch (const std::exception& ex) {
        logM("EXCEPTIONAL ERROR in mMenuBar.setModel: " + std::string(ex.what()));
    } catch (...) {
        logM("UNKNOWN EXCEPTIONAL ERROR in mMenuBar.setModel");
    }
    logM("initMenuBar finished");
}

void MainComponent::initTooltips() {
    // Painted toolbar glyphs deliberately have no button text. Give their
    // accessibility peers stable names independent of the current layout.
    const auto name = [](juce::Component& control, const char* title) {
        control.setTitle(title);
    };
    name(mPlayButton, "Play");
    name(mStopButton, "Stop");
    name(mRecordButton, "Record audio or MIDI");
    name(mPunchButton, "Punch in and out");
    name(mMetronomeButton, "Metronome");
    name(mCountInButton, "Count-in bars");
    name(mUndoButton, "Undo");
    name(mRedoButton, "Redo");
    name(mAddTrackButton, "Add MIDI track");
    name(mAddAudioTrackButton, "Add audio track");
    name(mImportButton, "Import audio or MIDI");
    name(mGenerateButton, "Generate audio");
    name(mExportButton, "Export mixdown");
    name(mAudioSettingsButton, "Audio settings");
    name(mCalibrateButton, "Calibrate latency");
    name(mMixerToggleButton, "Mixer panel");
    name(mScissorsButton, "Split tool");
    name(mAutomationButton, "Automation mode");
    name(mLoopBrowserButton, "Loop browser");
    name(mMusicalTypingButton, "On-screen keyboard");
    name(mHelpButton, "Help and shortcuts");
    name(mFinishButton, "Metal finish");
    mSnapCombo.setTitle("Editor snap interval");
    mAutomationParamCombo.setTitle("Automation parameter");
    mVoiceCombo.setTitle("Guest voice selection");
    mToggleControlsButton.setTitle("Show or hide track controls");
    mPlayButton.setTooltip("Play playback (Space)");
    mStopButton.setTooltip("Stop playback (Space)");
    mRecordButton.setTooltip("Record audio/MIDI (R)");
    mPunchButton.setTooltip("Toggle Punch In/Out (F16)");
    mMetronomeButton.setTooltip("Toggle Metronome Click");
    // Both doors this button carries are named here: the switch and, since
    // F34c s1, the length. updateMetronomeButtonsState() rewrites it with the
    // current setting the moment the project has one.
    mCountInButton.setTooltip("Toggle Count-In. Count-In Bars: Shift-click to choose 1, 2, or 4 bars");
    mUndoButton.setTooltip("Undo last action (Ctrl+Z)");
    mRedoButton.setTooltip("Redo last undone action (Ctrl+Y)");
    mAddTrackButton.setTooltip("Add MIDI Track");
    mAddAudioTrackButton.setTooltip("Add Audio Track");
    mImportButton.setTooltip("Import Audio/MIDI file (Ctrl+I)");
    mGenerateButton.setTooltip("Generate Audio via SVS (sine tone stub)");
    mExportButton.setTooltip("Export Mixdown (Ctrl+E)");
    mAudioSettingsButton.setTooltip("Open Audio Settings dialog");
    mCalibrateButton.setTooltip("Calibrate Latency");
    mMixerToggleButton.setTooltip("Toggle Mixer Panel");
    mScissorsButton.setTooltip("Toggle Split Tool (Scissors)");
    mAutomationButton.setTooltip("Toggle Automation Mode");
    mLoopBrowserButton.setTooltip("Toggle Loop Browser");
    mMusicalTypingButton.setTooltip("Toggle On-screen keyboard");
    mHelpButton.setTooltip("Show help and shortcuts (F1)");
    // R20 s3: this button changes the UI's metal theme; it has nothing to do
    // with finishing a song, and the File menu now has a "Finish Song..." that
    // does. Two controls named "Finish" doing unrelated things is a bug even
    // when both work.
    mFinishButton.setButtonText("Metal Finish");
    mFinishButton.setTooltip("Change UI theme metallic finish");
}

void MainComponent::initButtons() {
    writeGlobalAppLog("initButtons", "entry");
    try {
        tagButtonStyles();
        // These controls are updated from project/UI state after their command
        // runs. Mark them checkable without making a click pre-toggle them.
        mPunchButton.setToggleable(true);
        mMetronomeButton.setToggleable(true);
        mCountInButton.setToggleable(true);
        mMusicalTypingButton.setToggleable(true);
        writeGlobalAppLog("initButtons", "tagButtonStyles done");
        mPlayButton.addListener(this);
        mStopButton.addListener(this);
        mRecordButton.addListener(this);
        mPunchButton.addListener(this);
        mMetronomeButton.addListener(this);
        mCountInButton.addListener(this);
        mUndoButton.addListener(this);
        mRedoButton.addListener(this);
        mAddTrackButton.addListener(this);
        mAddAudioTrackButton.addListener(this);
        mImportButton.addListener(this);
        mGenerateButton.addListener(this);
        mExportButton.addListener(this);
        mAudioSettingsButton.addListener(this);
        mCalibrateButton.addListener(this);
        mToggleControlsButton.addListener(this);
        writeGlobalAppLog("initButtons", "base addListener done");
    } catch (const std::exception& e) {
        writeGlobalAppLog("initButtons", "EXCEPTIONAL ERROR: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("initButtons", "UNKNOWN EXCEPTIONAL ERROR");
    }
    
    // All chrome colours now come from the metal LookAndFeel (skin rule S2);
    // buttons only carry a style TAG saying which metal treatment they get.
    tagButtonStyles();
    mMixerToggleButton.addListener(this);
    mScissorsButton.addListener(this);
    mScissorsButton.setClickingTogglesState(true);
    mAutomationButton.addListener(this);
    mAutomationButton.setClickingTogglesState(true);
    mLoopBrowserButton.addListener(this);

    mEditRegionButton.addListener(this);
    mMusicalTypingButton.addListener(this);
    mHelpButton.addListener(this);
    updateMusicalTypingButtonText();
    mEditRegionButton.setVisible(false);

    addAndMakeVisible(mPlayButton);
    addAndMakeVisible(mStopButton);
    addAndMakeVisible(mRecordButton);
    addAndMakeVisible(mPunchButton);
    addAndMakeVisible(mMetronomeButton);
    addAndMakeVisible(mCountInButton);
    addAndMakeVisible(mUndoButton);
    addAndMakeVisible(mRedoButton);
    addAndMakeVisible(mAddTrackButton);
    addAndMakeVisible(mAddAudioTrackButton);
    addAndMakeVisible(mImportButton);
    addAndMakeVisible(mGenerateButton);
    addAndMakeVisible(mExportButton);
    addAndMakeVisible(mAudioSettingsButton);
    addAndMakeVisible(mCalibrateButton);
    addAndMakeVisible(mToggleControlsButton);
    addAndMakeVisible(mMixerToggleButton);
    addAndMakeVisible(mScissorsButton);
    addAndMakeVisible(mAutomationButton);
    addAndMakeVisible(mLoopBrowserButton);
    addAndMakeVisible(mEditRegionButton);
    addAndMakeVisible(mMusicalTypingButton);
    addAndMakeVisible(mHelpButton);

    mVoiceCombo.setTextWhenNothingSelected(juce::String::fromUTF8("No voices — guest not started"));
    mVoiceCombo.addListener(this);
    addAndMakeVisible(mVoiceCombo);
    
    mVoiceLabel.setText("Voice Selection", juce::dontSendNotification);
    addAndMakeVisible(mVoiceLabel);
    addAndMakeVisible(mArmedTrackLabel);
    mAutomationParamCombo.addListener(this);
    addChildComponent(mAutomationParamCombo);
    mAutomationParamCombo.setVisible(mAutomationMode);
}

void MainComponent::tagButtonStyles() {
    // The three transports render as round chrome buttons with painted
    // glyphs, so their text would double up — clear it.
    mPlayButton.getProperties().set("metalStyle", "transportPlay");
    mStopButton.getProperties().set("metalStyle", "transportStop");
    mRecordButton.getProperties().set("metalStyle", "transportRecord");
    mPlayButton.setButtonText("");
    mStopButton.setButtonText("");
    mRecordButton.setButtonText("");
    
    // Set icon type properties for toolbar buttons (Roadmap v9 M4)
    mScissorsButton.getProperties().set("iconType", static_cast<int>(Icons::Split));
    mScissorsButton.getProperties().set("iconOnly", true);
    mScissorsButton.setButtonText(""); // Icon replaces text

    mUndoButton.getProperties().set("iconType", static_cast<int>(Icons::Undo));
    mUndoButton.getProperties().set("iconOnly", true);
    mUndoButton.setButtonText("");

    mRedoButton.getProperties().set("iconType", static_cast<int>(Icons::Undo));
    mRedoButton.getProperties().set("mirrorIcon", true);
    mRedoButton.getProperties().set("iconOnly", true);
    mRedoButton.setButtonText("");

    mMetronomeButton.getProperties().set("iconType", static_cast<int>(Icons::Click));
    mMetronomeButton.getProperties().set("iconOnly", true);
    mMetronomeButton.setButtonText("");

    mCountInButton.getProperties().set("iconType", static_cast<int>(Icons::CountIn));
    mCountInButton.getProperties().set("iconOnly", true);
    mCountInButton.setButtonText("");

    mMusicalTypingButton.getProperties().set("iconType", static_cast<int>(Icons::Keys));
    mMusicalTypingButton.getProperties().set("iconOnly", true);

    mHelpButton.getProperties().set("iconType", static_cast<int>(Icons::Help));
    mHelpButton.getProperties().set("iconOnly", true);
    mHelpButton.setButtonText("");

    mLoopBrowserButton.getProperties().set("iconType", static_cast<int>(Icons::Loops));
    mLoopBrowserButton.getProperties().set("iconOnly", true);
    mLoopBrowserButton.getProperties().set("metalStyle", "accent");
    mLoopBrowserButton.setButtonText("");

    mAutomationButton.getProperties().set("iconType", static_cast<int>(Icons::Automation));
    mAutomationButton.getProperties().set("iconOnly", true);
    mAutomationButton.getProperties().set("metalStyle", "accent");
    mAutomationButton.setButtonText("");

    mMixerToggleButton.getProperties().set("iconType", static_cast<int>(Icons::Mixer));
    mMixerToggleButton.getProperties().set("iconOnly", true);
    mMixerToggleButton.getProperties().set("metalStyle", "accent");
    mMixerToggleButton.setButtonText("");

    // Snap Combo Box
    mSnapCombo.getProperties().set("isSnap", true);

    // Sidebar add track buttons:
    mAddTrackButton.setButtonText("+ MIDI");
    mAddAudioTrackButton.setButtonText("+ Audio");
    mAddAudioTrackButton.getProperties().set("iconType", static_cast<int>(Icons::Audio));
    mAddTrackButton.getProperties().set("iconType", static_cast<int>(Icons::Keys));

    // Responsive toolbar buttons (v9 M5)
    mMenuButton.getProperties().set("metalStyle", "");
    mPanelsButton.getProperties().set("metalStyle", "");
    mOverflowButton.getProperties().set("metalStyle", "");
}

void MainComponent::showFinishMenu() {
    juce::PopupMenu menu;
    const auto& finishes = allFinishes();
    for (size_t i = 0; i < finishes.size(); ++i) {
        bool active = (static_cast<FinishId>(i) == mMetalLnf.finishId());
        menu.addItem(static_cast<int>(i) + 1, finishes[i].name, true, active);
    }
    auto opts = juce::PopupMenu::Options();
    if (mShowFinishButtonInToolbar && mFinishButton.isVisible()) {
        opts = opts.withTargetComponent(&mFinishButton);
    } else {
        opts = opts.withMousePosition();
    }
    menu.showMenuAsync(opts,
        [this](int result) {
            if (result > 0) applyFinish(static_cast<FinishId>(result - 1), true);
        });
}

void MainComponent::showSetProjectKeyMenu() {
    juce::PopupMenu menu;
    
    juce::PopupMenu rootMenu;
    std::vector<std::string> roots = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    for (int i = 0; i < roots.size(); ++i) {
        rootMenu.addItem(100 + i, roots[i], true, mProject.keyRoot == roots[i]);
    }
    menu.addSubMenu("Key Root", rootMenu);
    
    juce::PopupMenu scaleMenu;
    std::vector<std::string> scales = { "major", "minor" };
    for (int i = 0; i < scales.size(); ++i) {
        scaleMenu.addItem(200 + i, scales[i], true, mProject.keyScale == scales[i]);
    }
    menu.addSubMenu("Scale", scaleMenu);
    
    menu.showMenuAsync(juce::PopupMenu::Options().withMousePosition(), [this, roots, scales](int result) {
        if (result >= 100 && result < 100 + (int)roots.size()) {
            std::string newRoot = roots[result - 100];
            mUndoStack.executeCommand(std::make_unique<SetProjectKeyCommand>(newRoot, mProject.keyScale), mProject);
            repaint();
        } else if (result >= 200 && result < 200 + (int)scales.size()) {
            std::string newScale = scales[result - 200];
            mUndoStack.executeCommand(std::make_unique<SetProjectKeyCommand>(mProject.keyRoot, newScale), mProject);
            repaint();
        }
    });
}

void MainComponent::applyFinish(FinishId id, bool save) {
    mMetalLnf.setFinish(id);
    if (save) saveUiSettings();
    // The "Voice Selection" caption sits directly on the column's metal, which is
    // light in four Finishes. JUCE's default label text is white, readable only
    // while a paint bug hid the metal (1.4-1.7:1 once repaired, 2026-09-17).
    mVoiceLabel.setColour(juce::Label::textColourId, mMetalLnf.finish().ink);
    // Children cache LookAndFeel-derived colours; force a re-query so the
    // whole window swaps palette in one frame, no restart (README behavior).
    sendLookAndFeelChange();
    repaint();
}

juce::File MainComponent::getUiSettingsFile() {
    return AudioEngine::getAppDataDirectory().getChildFile("ui_settings.txt");
}

void MainComponent::loadUiSettings() {
    writeGlobalAppLog("loadUiSettings", "entry");
    try {
        juce::File f = getUiSettingsFile();
        mShowFinishButtonInToolbar = false; // Default off
        if (!f.existsAsFile()) {
            writeGlobalAppLog("loadUiSettings", "no file exit");
            return;
        }

        juce::StringArray lines;
        f.readLines(lines);

        bool oldFormat = true;
        for (const auto& line : lines) {
            if (line.containsChar('=')) {
                oldFormat = false;
                break;
            }
        }

        if (oldFormat) {
            juce::String name = f.loadFileAsString().trim();
            if (auto id = finishIdFromName(name)) {
                mMetalLnf.setFinish(*id);
            }
            saveUiSettings();
        } else {
            for (const auto& line : lines) {
                auto key = line.upToFirstOccurrenceOf("=", false, false).trim();
                auto value = line.fromFirstOccurrenceOf("=", false, false).trim();
                if (key == "finish") {
                    if (auto id = finishIdFromName(value)) {
                        mMetalLnf.setFinish(*id);
                    }
                } else if (key == "show_finish_button") {
                    mShowFinishButtonInToolbar = (value == "1");
                }
            }
        }
    } catch (const std::exception& e) {
        writeGlobalAppLog("loadUiSettings", "EXCEPTIONAL ERROR: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("loadUiSettings", "UNKNOWN EXCEPTIONAL ERROR");
    }
    writeGlobalAppLog("loadUiSettings", "exit");
}

void MainComponent::saveUiSettings() {
    juce::File f = getUiSettingsFile();
    f.getParentDirectory().createDirectory();
    juce::String content;
    content << "finish=" << mMetalLnf.finish().name << "\n";
    content << "show_finish_button=" << (mShowFinishButtonInToolbar ? "1" : "0") << "\n";
    if (!f.replaceWithText(content)) {
        DBG("MusiqueBox: could not write ui_settings.txt");
    }
}

void MainComponent::updateLcdFromEngine() {
    double beats = juce::jmax(0.0, mEngine.getPlayheadBeats());

    // F32c s3: the display asks the maps the engine is already playing from. It
    // used to divide the beat by ONE numerator and show ONE tempo, so in a song
    // that changed either, the numbers on the front panel described a song Tocco
    // was not playing.
    BarPosition pos = mProject.timeSignatureMap.barAtBeat(
        beats, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);

    int bar = pos.bar;
    int beat = static_cast<int>(std::floor(pos.beatInBar)) + 1;
    int tick = static_cast<int>((beats - std::floor(beats)) * 960.0);
    double bpmHere = mProject.tempoMap.getBpmAtBeat(beats, mProject.bpm);

    juce::String sigStr = juce::String(pos.numerator) + "/" + juce::String(pos.denominator);
    juce::String keyStr = juce::String(mProject.keyRoot) + (mProject.keyScale == "minor" ? "m" : "");
    mLcd.setTransport(bar, beat, tick, bpmHere, sigStr, keyStr);
}


juce::String MainComponent::buildMidiStatusText() const {
    const juce::ScopedLock sl (mMidiDeviceLock);
    if (mActiveMidiDevices.isEmpty()) return "MIDI: None";
    juce::StringArray names;
    for (auto& dev : mActiveMidiDevices) {
        names.add(dev.name);
    }
    juce::String text = "MIDI: " + names.joinIntoString(", ");
    if (mMidiFlashTicks.load(std::memory_order_relaxed) > 0) text += juce::String::fromUTF8(" ⚡"); // Flash marker on incoming MIDI.
    return text;
}

/** Builds the sentence shown when Tocco has no usable sound card at all.
    Inputs: none (reads mAudioDeviceFailure and the device manager).
    Output: a plain-language sentence naming the missing thing first.
    Side effects: none.

    Deliberately says "sound card" and not "audio device initialisation failed":
    the reader is a musician, and the first words have to be the thing that is
    missing, not the name of the function that failed. JUCE's own reason is
    appended for diagnostics rather than replacing the human sentence. */
juce::String MainComponent::buildAudioFailureText() const {
    juce::String text = "Tocco can't find a sound card, so it can't play or record. "
                        "Check your speakers or audio interface are plugged in and "
                        "enabled in Windows sound settings.";
    if (mAudioDeviceFailure.isNotEmpty()) {
        text += " (Windows said: " + mAudioDeviceFailure + ")";
    }
    return text;
}

void MainComponent::updateStatusBarFromDevices() {
    // R30 s1: while a take is running, the one thing the status bar says is
    // that it is running, into which tracks, and for how long. It outranks
    // every flash so it cannot be scrolled away mid-take.
    if (mEngine.isRecording()) {
        mStatusBar.setStatus(recordingIndicatorText(), MetalStatusBar::Severity::Error);
        mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
        return;
    }
    if (mFlashMessageTicks > 0) {
        mFlashMessageTicks--;
        mStatusBar.setStatus(mFlashMessage, mFlashMessageSeverity);
        mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
        return;
    }
    // R30 s2 (A30-04): while a loop, voice, version or comparison is playing, SAY so -- a sound that is not the
    // song and that no track can mute is exactly what Sowily could not find. Amber, and carried by words.
    if (const auto hearing = previewIndicatorText(); hearing.isNotEmpty()) {
        mStatusBar.setStatus(hearing, MetalStatusBar::Severity::Warn);
        mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
        return;
    }

    // A total failure to open any sound card outranks every other status: without
    // it nothing plays, nothing records, and reporting it as merely "no audio INPUT"
    // would send the user hunting for a microphone problem they do not have.
    if (mAudioDeviceFailure.isNotEmpty() || mDeviceManager == nullptr || mDeviceManager->getCurrentAudioDevice() == nullptr) {
        mStatusBar.setStatus(buildAudioFailureText(), MetalStatusBar::Severity::Error);
        mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
        return;
    }

    auto* audioDevice = mDeviceManager->getCurrentAudioDevice();
    bool hasAudioInput = (audioDevice != nullptr &&
                          audioDevice->getActiveInputChannels().countNumberOfSetBits() > 0);
    juce::String midiStatus = buildMidiStatusText();
    juce::String text;
    MetalStatusBar::Severity severity;
    bool midiEmpty = false;
    {
        const juce::ScopedLock sl (mMidiDeviceLock);
        midiEmpty = mActiveMidiDevices.isEmpty();
    }
    if (!hasAudioInput && midiEmpty) {
        text = "No Audio Input or MIDI Input Devices active.";
        severity = MetalStatusBar::Severity::Error;
    } else if (!hasAudioInput) {
        text = "No Audio Input Device active. (Active " + midiStatus + ")";
        severity = MetalStatusBar::Severity::Warn;
    } else if (midiEmpty) {
        text = "No MIDI Input Device detected. Audio input: " + audioDevice->getName() + ".";
        severity = MetalStatusBar::Severity::Warn;
    } else {
        text = "Ready. Audio: " + audioDevice->getName() + " ("
             + juce::String(audioDevice->getCurrentSampleRate() / 1000.0, 1) + " kHz). " + midiStatus;
        severity = MetalStatusBar::Severity::Ok;
    }
    if (ServiceRegistry::getInstance().getServices().empty()) {
        text += " [Service Registry: No AI services loaded]";
        if (severity == MetalStatusBar::Severity::Ok) {
            severity = MetalStatusBar::Severity::Warn;
        }
    }
    // F53 s4: memory and dropouts join the line only when they need attention --
    // a healthy song adds nothing, so the line stays as short as it was.
    if (juce::Time::currentTimeMillis() - mResourceHealthCheckedMs >= 1000) refreshResourceHealth();
    if (const auto clause = resourceHealthStatusClause(mResourceHealth); !clause.empty()) {
        text += " | " + juce::String::fromUTF8(clause.c_str());
        if (severity == MetalStatusBar::Severity::Ok) severity = MetalStatusBar::Severity::Warn;
    }
    mStatusBar.setStatus(text, severity);
    mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
}

const ResourceHealth& MainComponent::refreshResourceHealth() {
    mResourceHealthCheckedMs = juce::Time::currentTimeMillis();
    mResourceHealth = observeAndJudgeResourceHealth(mEngine.buildResourceReport(), mResourceHealthCheckedMs);
    return mResourceHealth;
}

void MainComponent::initSliders() {
    auto logS = [](const std::string& step) {
        writeGlobalAppLog("initSliders", step);
    };
    // Tempo is set ON the LCD's BPM digits (Sowily, 2026-09-17: the sidebar tempo
    // bar was "too much real estate for too little benefit"). Drag up or right
    // to speed up, down or left to slow down, half a BPM per pixel; a click
    // without dragging opens the typing box (sliderDragEnded). The slider paints
    // nothing -- the glowing digits are what a person sees and grabs.
    mTempoSlider.setRange(20.0, 300.0, 0.1);
    mTempoSlider.setValue(120.0, juce::dontSendNotification);
    mTempoSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    mTempoSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    mTempoSlider.setMouseDragSensitivity(560);
    mTempoSlider.setAlpha(0.0f);
    mTempoSlider.setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    mTempoSlider.setTooltip("Tempo: drag up or down to change it, or click to type a number");
    mTempoSlider.setTitle("Project tempo in beats per minute");
    mTempoSlider.addListener(static_cast<juce::Slider::Listener*>(this));
    mLcd.addAndMakeVisible(mTempoSlider);
    mLcd.setBpmControl(&mTempoSlider);
    
    logS("mVolumeSlider start");
    try {
        mVolumeSlider.setValue(0.0, juce::dontSendNotification);
        logS("mVolumeSlider setValue done");
        mVolumeSlider.setRange(-60.0, 6.0, 0.1);
        logS("mVolumeSlider setRange done");
        mVolumeSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        logS("mVolumeSlider setSliderStyle done");
        mVolumeSlider.addListener(static_cast<juce::Slider::Listener*>(this));
        logS("mVolumeSlider addListener done");
        mVolumeSlider.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xff10b981));
        mVolumeSlider.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xff2d2f3f));
        mVolumeSlider.setColour(juce::Slider::thumbColourId, juce::Colour(0xff10b981));
        logS("mVolumeSlider setColour done");
        mVolumeSlider.setDoubleClickReturnValue(true, 0.0);
        logS("mVolumeSlider setDoubleClickReturnValue done");
        mVolumeSlider.setTooltip("Synth volume level (dB)");
        mVolumeSlider.setTitle("Synth volume in decibels");
        logS("mVolumeSlider setTooltip done");
        addAndMakeVisible(mVolumeSlider);
        logS("mVolumeSlider addAndMakeVisible done");
        addAndMakeVisible(mVolumeLabel);
        logS("mVolumeLabel addAndMakeVisible done");
    } catch (const std::exception& e) {
        logS("EXCEPTIONAL ERROR in mVolumeSlider: " + std::string(e.what()));
    } catch (...) {
        logS("UNKNOWN EXCEPTIONAL ERROR in mVolumeSlider");
    }
    
    logS("mManualLatencySlider");
    try {
        setupLinearSlider(mManualLatencySlider, mManualLatencyLabel, -200.0, 200.0, 0.0, juce::Colour(0xff00e5ff));
        mManualLatencySlider.setTooltip("Manual driver/interface latency calibration trim (ms)");
        mManualLatencySlider.setTitle("Manual latency trim in milliseconds");
        // Not shown: the sidebar bar is gone (2026-09-17). The slider still holds
        // the trim value; a person sets it with Calibrate Latency (measured) or
        // Options -> Driver Trim... (typed).
        logS("mManualLatencySlider done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mManualLatencySlider"); }
    
    logS("mMasterVolumeSlider");
    try {
        mMasterVolumeSlider.setValue(0.0, juce::dontSendNotification);
        mMasterVolumeSlider.setRange(-60.0, 6.0, 0.1);
        mMasterVolumeSlider.setSliderStyle(juce::Slider::LinearVertical);
        mMasterVolumeSlider.addListener(this);
        mMasterVolumeSlider.setDoubleClickReturnValue(true, 0.0);
        mMasterVolumeSlider.setTooltip("Master output volume (dB)");
        mMasterVolumeSlider.setTitle("Master output volume in decibels");
        logS("mMasterVolumeSlider done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mMasterVolumeSlider"); }

    logS("mMasterMuteButton");
    try {
        mMasterMuteButton.setClickingTogglesState(true);
        mMasterMuteButton.addListener(static_cast<juce::Button::Listener*>(this));
        mMasterMuteButton.setTooltip("Mute Master Output");
        mMasterMuteButton.getProperties().set("metalStyle", "danger");
        logS("mMasterMuteButton done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mMasterMuteButton"); }

    logS("mMasterDimButton");
    try {
        mMasterDimButton.getProperties().set("metalStyle", "amber");
        logS("mMasterDimButton metalStyle set");
        mMasterDimButton.setClickingTogglesState(true);
        logS("mMasterDimButton toggles set");
        mMasterDimButton.setTooltip("Dim Master Output (-20 dB)");
        logS("mMasterDimButton tooltip set");
        mMasterDimButton.addListener(static_cast<juce::Button::Listener*>(this));
        logS("mMasterDimButton done");
    } catch (const std::exception& e) { logS("EXCEPTIONAL ERROR in mMasterDimButton: " + std::string(e.what())); }
    catch (...) { logS("UNKNOWN EXCEPTIONAL ERROR in mMasterDimButton"); }

    try {
        mMasterMonoButton.getProperties().set("metalStyle", "amber");
        mMasterMonoButton.setClickingTogglesState(true);
        mMasterMonoButton.setTooltip("Sum Master Output to Mono");
        mMasterMonoButton.addListener(static_cast<juce::Button::Listener*>(this));

        mMasterResetClipButton.getProperties().set("metalStyle", "chip");
        mMasterResetClipButton.setTooltip("Reset Master Clip Indicator");
        mMasterResetClipButton.addListener(static_cast<juce::Button::Listener*>(this));

        // F33c s3. The label says what the thing IS, not what the code calls
        // it: "reference track" means nothing to somebody who has not used one,
        // and this is the control that has to teach it.
        mReferenceLoadButton.getProperties().set("metalStyle", "chip");
        mReferenceLoadButton.setTooltip("Load Reference Song for A/B Comparison");
        mReferenceLoadButton.addListener(static_cast<juce::Button::Listener*>(this));

        mReferenceActiveButton.getProperties().set("metalStyle", "cyan");
        mReferenceActiveButton.setClickingTogglesState(true);
        mReferenceActiveButton.setTooltip("Toggle Reference Track A/B Listening");
        mReferenceActiveButton.addListener(static_cast<juce::Button::Listener*>(this));

        mReferenceMatchButton.getProperties().set("metalStyle", "chip");
        mReferenceMatchButton.setTooltip("Auto-match Reference Track Loudness to Mix");
        mReferenceMatchButton.addListener(static_cast<juce::Button::Listener*>(this));

        mMasterLoudnessLabel.setTooltip(juce::String("Short-term loudness (ITU-R BS.1770-4, K-weighted, 3 s). ") + kMasterMeterTap);
        mMasterLoudnessLabel.setFont(juce::Font(11.0f, juce::Font::bold));
        mMasterLoudnessLabel.setJustificationType(juce::Justification::centred);
        updateMasterLoudnessReadout();
    } catch (const std::exception& e) {
        writeGlobalAppLog("MainComponent", std::string("Master/reference control setup failed: ") + e.what());
    } catch (...) {
        writeGlobalAppLog("MainComponent", "Master/reference control setup failed with an unknown exception.");
    }

    logS("mMasterOutputCombo setup");
    try {
        mMasterOutputCombo.addItem("Out 1/2", 1);
        mMasterOutputCombo.addItem("Out 3/4", 2);
        mMasterOutputCombo.setSelectedId(1, juce::dontSendNotification);
        mMasterOutputCombo.addListener(static_cast<juce::ComboBox::Listener*>(this));
        mMasterOutputCombo.setTooltip("Select Master Hardware Output Channel Pair");
        mMasterOutputCombo.setTitle("Master hardware output channel pair");
        logS("mMasterOutputCombo done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mMasterOutputCombo"); }
    logS("initSliders finished");
}

/**
 * Put the measured master loudness on screen, or say plainly that there is
 * none yet.
 *
 * The readout is SHORT-TERM loudness (LUFS-S), not integrated: integrated
 * loudness is gated over a whole programme and only means something once the
 * song has been rendered end to end, whereas this label has to move while music
 * plays. The unit is spelled out on the label so the two can never be read as
 * the same number — `get_master_loudness` is where the integrated figure lives.
 */
void MainComponent::updateMasterLoudnessReadout() {
    float lufs = 0.0f;
    if (!mEngine.getMasterShortTermLufs(lufs)) {
        mMasterLoudnessLabel.setText("not measured", juce::dontSendNotification);
        return;
    }
    if (lufs <= -119.0f) {
        // Real measurement, genuine digital silence. Saying "-120.0 LUFS-S"
        // would be arithmetically true and useless to read.
        mMasterLoudnessLabel.setText("silent", juce::dontSendNotification);
        return;
    }
    mMasterLoudnessLabel.setText(juce::String(lufs, 1) + " LUFS-S", juce::dontSendNotification);
}

void MainComponent::initSynthSliders() {
    writeGlobalAppLog("initSynthSliders", "entry");
    try {
        mWaveShapeCombo.setLookAndFeel(&mMetalLnf);
        mWaveShapeCombo.addItem("Sine", 1);
        mWaveShapeCombo.addItem("Square", 2);
        mWaveShapeCombo.addItem("Triangle", 3);
        mWaveShapeCombo.addItem("Sawtooth", 4);
        writeGlobalAppLog("initSynthSliders", "mWaveShapeCombo addItems done");
    } catch (const std::exception& e) {
        writeGlobalAppLog("initSynthSliders", "EXCEPTIONAL ERROR in addItems: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("initSynthSliders", "UNKNOWN EXCEPTIONAL ERROR in addItems");
    }

    try {
        mWaveShapeCombo.setSelectedId(1, juce::dontSendNotification);
        writeGlobalAppLog("initSynthSliders", "setSelectedId done");
    } catch (const std::exception& e) {
        writeGlobalAppLog("initSynthSliders", "EXCEPTIONAL ERROR in setSelectedId: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("initSynthSliders", "UNKNOWN EXCEPTIONAL ERROR in setSelectedId");
    }

    try {
        mWaveShapeCombo.addListener(this);
        writeGlobalAppLog("initSynthSliders", "mWaveShapeCombo addListener done");
    } catch (...) {
        writeGlobalAppLog("initSynthSliders", "EXCEPTIONAL ERROR in addListener");
    }

    juce::Colour purple(0xffd946ef);
    writeGlobalAppLog("initSynthSliders", "mAttackSlider setup start");
    setupLinearSlider(mAttackSlider, mAttackLabel, 0.01, 2.0, 0.1, purple);
    mAttackSlider.setTooltip("Attack Time (0.01s - 2.0s)");
    writeGlobalAppLog("initSynthSliders", "mDecaySlider setup start");
    setupLinearSlider(mDecaySlider, mDecayLabel, 0.01, 2.0, 0.1, purple);
    mDecaySlider.setTooltip("Decay Time (0.01s - 2.0s)");
    writeGlobalAppLog("initSynthSliders", "mSustainSlider setup start");
    setupLinearSlider(mSustainSlider, mSustainLabel, 0.0, 1.0, 0.8, purple);
    mSustainSlider.setTooltip("Sustain Level (0.0 - 1.0)");
    writeGlobalAppLog("initSynthSliders", "mReleaseSlider setup start");
    setupLinearSlider(mReleaseSlider, mReleaseLabel, 0.01, 3.0, 0.3, purple);
    mReleaseSlider.setTooltip("Release Time (0.01s - 3.0s)");
    writeGlobalAppLog("initSynthSliders", "initSynthSliders finished successfully");
}

void MainComponent::setupLinearSlider(juce::Slider& s, juce::Label& l, double min, double max, double defVal, juce::Colour color) {
    writeGlobalAppLog("setupLinearSlider", "entry");
    try {
        s.setValue(defVal, juce::dontSendNotification);
        writeGlobalAppLog("setupLinearSlider", "setValue done");
        s.setRange(min, max, 0.01);
        writeGlobalAppLog("setupLinearSlider", "setRange done");
        s.setSliderStyle(juce::Slider::LinearBar);
        writeGlobalAppLog("setupLinearSlider", "setSliderStyle done");
        s.setColour(juce::Slider::trackColourId, color.withAlpha(0.2f));
        s.setColour(juce::Slider::thumbColourId, color);
        writeGlobalAppLog("setupLinearSlider", "setColour done");
        s.setDoubleClickReturnValue(true, defVal);
        writeGlobalAppLog("setupLinearSlider", "setDoubleClickReturnValue done");
        s.addListener(static_cast<juce::Slider::Listener*>(this));
        writeGlobalAppLog("setupLinearSlider", "addListener done");    } catch (const std::exception& e) {
        writeGlobalAppLog("setupLinearSlider", "EXCEPTIONAL ERROR: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("setupLinearSlider", "UNKNOWN EXCEPTIONAL ERROR");
    }
}

void MainComponent::resized() {
    try {
        auto area = getLocalBounds();
        mStatusBar.setBounds(area.removeFromBottom(26)); // README status bar: 26px
        if (mKeyboardComponent && mKeyboardComponent->isVisible()) {
            mKeyboardComponent->setBounds(area.removeFromBottom(96));
        }
        
        mMenuBar.setBounds(area.removeFromTop(static_cast<int>(getMenuBarHeight())));
        
        // 1. Update toolbar layout mapping parent-child relationships first
        updateToolbarLayout();
        
        // 2. Position right drawer if visible
        if (mDrawer.isVisible()) {
            mDrawer.setBounds(area.removeFromRight(210));
        }
        
        int topBarHeight = static_cast<int>(toolbarRowHeight());
        auto topBarArea = area.removeFromTop(topBarHeight).reduced(5);
        layoutToolbar(topBarArea);
        
        if (mPianoRollEditor && mPianoRollEditor->isVisible()) {
            mPianoRollEditor->setBounds(area);
            return;
        }
        if (mTimingEditor && mTimingEditor->isVisible()) {
            // F48 s2: the editor owns the whole area; nothing is laid out underneath it.
            mTimingEditor->setBounds(area);
            return;
        }
        if (mPitchEditor && mPitchEditor->isVisible()) {
            mPitchEditor->setBounds(area);
        }
        if (mScoreView && mScoreView->isVisible()) {
            mScoreView->setBounds(area);
            return;
        }
        layoutWidgets();
    } catch (const std::exception& e) {
        writeGlobalAppLog("resized", "EXCEPTIONAL ERROR: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("resized", "UNKNOWN EXCEPTIONAL ERROR");
    }
}

int MainComponent::getFullTierWidth() const {
    // Scissors(36) + Undo(36) + Redo(36) + Play(44) + Stop(44) + Record(44) + LCD(200) + Snap(100) + Click(36) + CountIn(36) + Keys(36)
    // plus 10 gaps of 8px = 764px
    int leftW = 36 * 7 + 44 * 3 + 200 + 100 + 10 * 8;
    // Help(36) + Mixer(36) + Automation(36) + Loops(36) + 3 gaps of 8 = 168px
    int rightW = 36 * 4 + 3 * 8;
    if (mShowFinishButtonInToolbar) {
        rightW += 72 + 8; // Finish(72) + gap(8)
    }
    return leftW + rightW + 16; // 16px middle gap
}

int MainComponent::getCondensedTierWidth() const {
    // Menu(28) + Scissors(36) + Undo(36) + Redo(36) + Play(44) + Stop(44) + Record(44) + LCD(140) + Snap(80) + Click(36) + CountIn(36) + Keys(36)
    // plus 11 gaps of 8px = 720px
    int leftW = 28 + 36 * 7 + 44 * 3 + 140 + 80 + 11 * 8;
    // Overflow(28) + Panels(80) + Help(36) + 2 gaps of 8 = 160px
    int rightW = 28 + 80 + 36 + 2 * 8;
    if (mShowFinishButtonInToolbar) {
        rightW += 72 + 8; // Finish(72) + gap(8)
    }
    return leftW + rightW + 16; // 16px middle gap
}

void MainComponent::layoutToolbar(juce::Rectangle<int> topBarArea) {
    int w = getWidth();
    int fullW = getFullTierWidth();
    int condensedW = getCondensedTierWidth();
    bool isFull = (w >= fullW);
    bool isCondensed = (!isFull && w >= condensedW);
    bool isMinimal = (!isFull && !isCondensed);
    
    auto chip = [this, &topBarArea](juce::Component& c, int cw, int ch) {
        if (c.isVisible() && c.getParentComponent() == this) {
            if (topBarArea.getWidth() < cw) {
                c.setVisible(false);
            } else {
                c.setBounds(topBarArea.removeFromLeft(cw).withSizeKeepingCentre(cw, ch));
                topBarArea.removeFromLeft(8);
            }
        }
    };
    auto rightChip = [this, &topBarArea](juce::Component& c, int cw, int ch) {
        if (c.isVisible() && c.getParentComponent() == this) {
            if (topBarArea.getWidth() < cw) {
                c.setVisible(false);
            } else {
                c.setBounds(topBarArea.removeFromRight(cw).withSizeKeepingCentre(cw, ch));
                topBarArea.removeFromRight(8);
            }
        }
    };
    
    if (isFull) {
        mMenuButton.setVisible(false);
        mOverflowButton.setVisible(false);
        mPanelsButton.setVisible(false);
        
        chip(mScissorsButton, 36, 28);
        chip(mUndoButton, 36, 28);
        chip(mRedoButton, 36, 28);
        chip(mPlayButton, 44, 44);
        chip(mStopButton, 44, 44);
        chip(mRecordButton, 44, 44);
        chip(mPunchButton, 48, 28);
        chip(mLcd, 200, 44);
        chip(mSnapCombo, 100, 28);
        if (mAutomationMode) {
            mAutomationParamCombo.setVisible(true);
            chip(mAutomationParamCombo, 110, 28);
        } else {
            mAutomationParamCombo.setVisible(false);
        }
        chip(mMetronomeButton, 36, 28);
        chip(mCountInButton, 54, 28);
        chip(mMusicalTypingButton, 36, 28);
        
        rightChip(mHelpButton, 36, 28);
        if (mShowFinishButtonInToolbar) {
            rightChip(mFinishButton, 72, 28);
        }
        rightChip(mMixerToggleButton, 36, 28);
        rightChip(mAutomationButton, 36, 28);
        rightChip(mLoopBrowserButton, 36, 28);
    } else if (isCondensed) {
        mMenuButton.setVisible(true);
        mOverflowButton.setVisible(true);
        mPanelsButton.setVisible(true);
        
        chip(mMenuButton, 28, 28);
        chip(mScissorsButton, 36, 28);
        chip(mUndoButton, 36, 28);
        chip(mRedoButton, 36, 28);
        chip(mPlayButton, 44, 44);
        chip(mStopButton, 44, 44);
        chip(mRecordButton, 44, 44);
        chip(mPunchButton, 48, 28);
        chip(mLcd, 140, 44);
        chip(mSnapCombo, 80, 28);
        if (mAutomationMode) {
            mAutomationParamCombo.setVisible(true);
            chip(mAutomationParamCombo, 110, 28);
        } else {
            mAutomationParamCombo.setVisible(false);
        }
        chip(mMetronomeButton, 36, 28);
        chip(mCountInButton, 54, 28);
        chip(mMusicalTypingButton, 36, 28);
        
        rightChip(mOverflowButton, 28, 28);
        rightChip(mPanelsButton, 80, 28);
        if (mShowFinishButtonInToolbar) {
            rightChip(mFinishButton, 72, 28);
        }
        rightChip(mHelpButton, 36, 28);
    } else { // isMinimal
        mMenuButton.setVisible(true);
        mOverflowButton.setVisible(true);
        mPanelsButton.setVisible(false);
        
        chip(mMenuButton, 28, 28);
        chip(mPlayButton, 44, 44);
        chip(mStopButton, 44, 44);
        chip(mRecordButton, 44, 44);
        chip(mPunchButton, 48, 28);
        chip(mLcd, 75, 44);
        
        rightChip(mOverflowButton, 28, 28);
    }
}

void MainComponent::RightDrawer::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), f, false, 0.0f);
    
    g.setColour(f.line);
    g.drawVerticalLine(0, 0.0f, static_cast<float>(getHeight()));
    
    g.setColour(f.ink);
    g.setFont(juce::Font(12.0f, juce::Font::bold));
    g.drawText("Menu & Controls", 12, 12, getWidth() - 24, 20, juce::Justification::centredLeft, true);
    
    g.setColour(f.line.withAlpha(0.5f));
    g.drawHorizontalLine(40, 12.0f, static_cast<float>(getWidth() - 12));
}

void MainComponent::RightDrawer::resized() {
    auto r = getLocalBounds();
    r.removeFromTop(44);
    
    auto placeRow = [this, &r](juce::Component& c, int h) {
        if (c.getParentComponent() == this) {
            c.setBounds(r.removeFromTop(h).reduced(12, 4));
        }
    };
    
    placeRow(mOwner.mScissorsButton, 36);
    placeRow(mOwner.mSnapCombo, 36);
    placeRow(mOwner.mMetronomeButton, 36);
    placeRow(mOwner.mCountInButton, 36);
    placeRow(mOwner.mMusicalTypingButton, 36);
    
    if (mOwner.mUndoButton.getParentComponent() == this) {
        auto undoRow = r.removeFromTop(36).reduced(12, 4);
        mOwner.mUndoButton.setBounds(undoRow.removeFromLeft(undoRow.getWidth() / 2 - 4));
        mOwner.mRedoButton.setBounds(undoRow.withTrimmedLeft(8));
    }
    
    placeRow(mOwner.mLoopBrowserButton, 36);
    placeRow(mOwner.mAutomationButton, 36);
    placeRow(mOwner.mMixerToggleButton, 36);
    placeRow(mOwner.mFinishButton, 36);
    placeRow(mOwner.mHelpButton, 36);
}

void MainComponent::setToolbarLabeled(bool labeled) {
    mScissorsButton.getProperties().set("iconOnly", !labeled);
    mUndoButton.getProperties().set("iconOnly", !labeled);
    mRedoButton.getProperties().set("iconOnly", !labeled);
    mMetronomeButton.getProperties().set("iconOnly", !labeled);
    mCountInButton.getProperties().set("iconOnly", !labeled);
    mMusicalTypingButton.getProperties().set("iconOnly", !labeled);
    mLoopBrowserButton.getProperties().set("iconOnly", !labeled);
    mAutomationButton.getProperties().set("iconOnly", !labeled);
    mMixerToggleButton.getProperties().set("iconOnly", !labeled);
    mHelpButton.getProperties().set("iconOnly", !labeled);

    if (labeled) {
        mScissorsButton.setButtonText("Split");
        mUndoButton.setButtonText("Undo");
        mRedoButton.setButtonText("Redo");
        mMetronomeButton.setButtonText("Click");
        mCountInButton.setButtonText("Count-In");
        mMusicalTypingButton.setButtonText("Keys");
        mLoopBrowserButton.setButtonText("Loops");
        mAutomationButton.setButtonText("Automation");
        mMixerToggleButton.setButtonText("Mixer");
        mHelpButton.setButtonText("Help");
    } else {
        mScissorsButton.setButtonText("");
        mUndoButton.setButtonText("");
        mRedoButton.setButtonText("");
        mMetronomeButton.setButtonText("");
        mCountInButton.setButtonText("");
        mMusicalTypingButton.setButtonText("");
        mLoopBrowserButton.setButtonText("");
        mAutomationButton.setButtonText("");
        mMixerToggleButton.setButtonText("");
        mHelpButton.setButtonText("");
    }
    // The Count-In caption carries its bar count, and this function has just
    // overwritten it with the plain word.
    updateMetronomeButtonsState();
    
    for (auto* b : { &mScissorsButton, &mUndoButton, &mRedoButton, &mMetronomeButton, &mCountInButton,
                     &mMusicalTypingButton, &mLoopBrowserButton, &mAutomationButton, &mMixerToggleButton, &mHelpButton }) {
        b->sendLookAndFeelChange();
    }
}

void MainComponent::updateToolbarLayout() {
    int w = getWidth();
    int fullW = getFullTierWidth();
    int condensedW = getCondensedTierWidth();
    bool isFull = (w >= fullW);
    bool isCondensed = (!isFull && w >= condensedW);
    bool isMinimal = (!isFull && !isCondensed);
    
    auto assignParent = [this](juce::Component& c, juce::Component* newParent) {
        if (c.getParentComponent() != newParent) {
            if (newParent != nullptr) {
                newParent->addAndMakeVisible(c);
            } else {
                removeChildComponent(&c);
            }
        }
    };
    
    if (isMinimal) {
        assignParent(mScissorsButton, &mDrawer);
        assignParent(mUndoButton, &mDrawer);
        assignParent(mRedoButton, &mDrawer);
        assignParent(mMetronomeButton, &mDrawer);
        assignParent(mCountInButton, &mDrawer);
        assignParent(mMusicalTypingButton, &mDrawer);
        assignParent(mSnapCombo, &mDrawer);
        assignParent(mLoopBrowserButton, &mDrawer);
        assignParent(mAutomationButton, &mDrawer);
        assignParent(mMixerToggleButton, &mDrawer);
        assignParent(mFinishButton, &mDrawer);
        assignParent(mHelpButton, &mDrawer);
        
        mPanelsButton.setVisible(false);
    } else if (isCondensed) {
        assignParent(mScissorsButton, this);
        assignParent(mUndoButton, this);
        assignParent(mRedoButton, this);
        assignParent(mMetronomeButton, this);
        assignParent(mCountInButton, this);
        assignParent(mMusicalTypingButton, this);
        assignParent(mSnapCombo, this);
        assignParent(mHelpButton, this);
        
        if (mShowFinishButtonInToolbar) {
            assignParent(mFinishButton, this);
        } else {
            assignParent(mFinishButton, &mDrawer);
        }
        
        assignParent(mLoopBrowserButton, nullptr);
        assignParent(mAutomationButton, nullptr);
        assignParent(mMixerToggleButton, nullptr);
        
        mPanelsButton.setVisible(true);
    } else {
        assignParent(mScissorsButton, this);
        assignParent(mUndoButton, this);
        assignParent(mRedoButton, this);
        assignParent(mMetronomeButton, this);
        assignParent(mCountInButton, this);
        assignParent(mMusicalTypingButton, this);
        assignParent(mSnapCombo, this);
        assignParent(mLoopBrowserButton, this);
        assignParent(mAutomationButton, this);
        assignParent(mMixerToggleButton, this);
        assignParent(mHelpButton, this);

        if (mShowFinishButtonInToolbar) {
            assignParent(mFinishButton, this);
        } else {
            assignParent(mFinishButton, &mDrawer);
        }
        
        mPanelsButton.setVisible(false);
    }
    
    if (isFull) {
        setToolbarLabeled(false); // Symbols instead of words by default
        mMenuButton.setVisible(false);
        mOverflowButton.setVisible(false);
        mDrawer.setVisible(false);
        mLcd.setShowSig(true);
        mLcd.setShowBpmOnly(false);
        mLcd.setVisible(true);
        
        mScissorsButton.setVisible(true);
        mUndoButton.setVisible(true);
        mRedoButton.setVisible(true);
        mPlayButton.setVisible(true);
        mStopButton.setVisible(true);
        mRecordButton.setVisible(true);
        mSnapCombo.setVisible(true);
        mMetronomeButton.setVisible(true);
        mCountInButton.setVisible(true);
        mMusicalTypingButton.setVisible(true);
        mHelpButton.setVisible(true);

        if (mShowFinishButtonInToolbar) {
            mFinishButton.setVisible(true);
        } else {
            mFinishButton.setVisible(mDrawerOpen);
        }
    } else if (isCondensed) {
        setToolbarLabeled(false);
        mMenuButton.setVisible(true);
        mOverflowButton.setVisible(true);
        mDrawer.setVisible(mDrawerOpen);
        mLcd.setShowSig(false);
        mLcd.setShowBpmOnly(false);
        mLcd.setVisible(true);
        
        mScissorsButton.setVisible(true);
        mUndoButton.setVisible(true);
        mRedoButton.setVisible(true);
        mPlayButton.setVisible(true);
        mStopButton.setVisible(true);
        mRecordButton.setVisible(true);
        mSnapCombo.setVisible(true);
        mMetronomeButton.setVisible(true);
        mCountInButton.setVisible(true);
        mMusicalTypingButton.setVisible(true);
        mHelpButton.setVisible(true);

        if (mShowFinishButtonInToolbar) {
            mFinishButton.setVisible(true);
        } else {
            mFinishButton.setVisible(mDrawerOpen);
        }
    } else {
        mMenuButton.setVisible(true);
        mOverflowButton.setVisible(true);
        mDrawer.setVisible(mDrawerOpen);
        mLcd.setShowSig(false);
        mLcd.setShowBpmOnly(true);
        mLcd.setVisible(true);
        
        mScissorsButton.setVisible(mDrawerOpen);
        mUndoButton.setVisible(mDrawerOpen);
        mRedoButton.setVisible(mDrawerOpen);
        mSnapCombo.setVisible(mDrawerOpen);
        mMetronomeButton.setVisible(mDrawerOpen);
        mCountInButton.setVisible(mDrawerOpen);
        mMusicalTypingButton.setVisible(mDrawerOpen);
        mHelpButton.setVisible(mDrawerOpen);

        if (mShowFinishButtonInToolbar) {
            mFinishButton.setVisible(mDrawerOpen);
        } else {
            mFinishButton.setVisible(mDrawerOpen);
        }
    }
}

void MainComponent::layoutWidgets() {
    setMixerControlsVisible(true);
    auto area = getLocalBounds();
    mStatusBar.setBounds(area.removeFromBottom(26));
    
    if (mKeyboardComponent && mKeyboardComponent->isVisible()) {
        area.removeFromBottom(96);
    }
    
    if (mListenPanel && mListenPanelVisible) {
        auto listenArea = area.removeFromBottom(200);
        mListenPanel->setBounds(listenArea);
        mListenPanel->setVisible(true);
    } else if (mListenPanel) {
        mListenPanel->setVisible(false);
    }
    
    if (mDrawer.isVisible()) {
        area.removeFromRight(210);
    }
    
    area.removeFromTop(static_cast<int>(getTopBarHeight())); // menu bar + toolbar, combined
    auto sidebarArea = area.removeFromLeft(static_cast<int>(Layout::kLeftColumnW));
    // The arrange origin (x for beat 0) IS the left column's right edge. This
    // is the one place timelineStartX gets set; it defaulted to 280 and was
    // never assigned, disagreeing with the layout's actual left band.
    mTimelineTransform.timelineStartX = arrangeLeftX();
    layoutSidebar(sidebarArea);

    // Task 6: ONE docked 280px right column showing EITHER Loops (default) OR
    // the Mixer panel -- never both, never a bottom strip or right param strip.
    // rightColumnShown() is true when either is docked, so arrangeRightX() (and
    // every draw/hit-test through it) shrinks the arrange band to match.
    if (rightColumnShown()) {
        auto colArea = area.removeFromRight(static_cast<int>(Layout::kRightColumnW));
        if (mMixerVisible && mMixerPanel) {
            if (mLoopBrowserPanel) mLoopBrowserPanel->setVisible(false);
            mMixerPanel->setBounds(colArea);
            mMixerPanel->setVisible(true);
            layoutMixerPanelPerTrack();
        } else if (mLoopBrowserVisible && mLoopBrowserPanel) {
            if (mMixerPanel) mMixerPanel->setVisible(false);
            mLoopBrowserPanel->setBounds(colArea);
            mLoopBrowserPanel->setVisible(true);
        }
    } else {
        if (mLoopBrowserPanel) mLoopBrowserPanel->setVisible(false);
        if (mMixerPanel) mMixerPanel->setVisible(false);
    }

    // F32c s2: the tempo lane sits in the arrange band, under the ruler and above
    // the first track row. arrangeRowsTopY() already accounts for its height, so
    // the rows below start where the lane ends rather than behind it.
    if (mTempoLane) {
        if (mTempoLaneVisible) {
            int bandTop = static_cast<int>(getTopBarHeight() + 30.0f + kSectionLaneHeight);
            int laneLeft = static_cast<int>(arrangeLeftX());
            int laneWidth = std::max(0, static_cast<int>(arrangeRightX()) - laneLeft);
            int stripH = static_cast<int>(kTimeSigStripHeight);

            // The signature strip on top, the tempo curve below it, both on the
            // arrangement's own transform so a change sits over its own bar.
            if (mTimeSigStrip) {
                mTimeSigStrip->setBounds(laneLeft, bandTop, laneWidth, stripH);
                mTimeSigStrip->setVisible(true);
                mTimeSigStrip->toFront(false);
            }
            if (mTranspositionLane) {
                mTranspositionLane->setBounds(laneLeft, bandTop + stripH, laneWidth, 24);
                mTranspositionLane->setVisible(true);
                mTranspositionLane->toFront(false);
            }
            mTempoLane->setBounds(laneLeft, bandTop + stripH + 24, laneWidth, 72);
            mTempoLane->setVisible(true);
            mTempoLane->toFront(false);
        } else {
            mTempoLane->setVisible(false);
            if (mTimeSigStrip) mTimeSigStrip->setVisible(false);
            if (mTranspositionLane) mTranspositionLane->setVisible(false);
        }
    }

    layoutCenter(area);
    layoutTrackHeaderWidgets();
}

void MainComponent::layoutSidebar(juce::Rectangle<int> r) {
    // The left column is three bands (M2.5 Task 3):
    //   TOP    -- +MIDI / +Audio, pinned, in the 30px band that lines up with
    //             the arrange ruler so the tile viewport can start exactly at
    //             the arrange-rows origin (topBar + 30) and stay pixel-aligned.
    //   MIDDLE -- the scrolling tile viewport (fills whatever is left).
    //   BOTTOM -- import/export/settings/calibrate + tempo/playhead, pinned.
    const int inset = 8;
    auto col = r.reduced(inset, 0);

    // TOP pinned row: two buttons side-by-side inside the 30px ruler band. Kept
    // to 30px so `col`'s top stays at the arrange-rows origin (no gap below).
    auto topBand = col.removeFromTop(30).reduced(0, 2);
    // F32c s2: whatever the tempo lane takes out of the arrange band it takes out
    // of this column too, or the tiles stop lining up with the rows they name.
    col.removeFromTop(static_cast<int>(kSectionLaneHeight + tempoLaneHeight()));
    int half = (topBand.getWidth() - 6) / 2;
    mAddTrackButton.setBounds(topBand.removeFromLeft(half));
    topBand.removeFromLeft(6);
    mAddAudioTrackButton.setBounds(topBand);

    // Toggle controls button is always visible at the bottom of the column.
    mToggleControlsButton.setBounds(col.removeFromBottom(24));
    col.removeFromBottom(4);

    // 2026-09-17: the tempo bar, the driver-trim bar, their captions and the big
    // "0.00 Beats" readout left this column (Sowily: "too much real estate for too
    // little benefit"). Tempo is dragged on the LCD's BPM digits, the position is
    // already in the LCD, and driver trim is under Options. The ~100 px they took
    // goes back to the track tiles. The group below now needs 242 px.
    bool showBottom = mBottomControlsVisible && col.getHeight() >= 242;
    if (showBottom) {
        // BOTTOM pinned group, laid out from the column bottom upward so the middle
        // band (the viewport) simply takes what remains without a precomputed height.
        mArmedTrackLabel.setBounds(col.removeFromBottom(18));
        col.removeFromBottom(6);
        mCalibrateButton.setBounds(col.removeFromBottom(30));
        col.removeFromBottom(4);
        mAudioSettingsButton.setBounds(col.removeFromBottom(30));
        col.removeFromBottom(4);
        mExportButton.setBounds(col.removeFromBottom(30));
        col.removeFromBottom(4);
        mImportButton.setBounds(col.removeFromBottom(30));
        col.removeFromBottom(4);
        mVoiceLabel.setBounds(col.removeFromBottom(16));
        mVoiceCombo.setBounds(col.removeFromBottom(24));
        col.removeFromBottom(4);
        mGenerateButton.setBounds(col.removeFromBottom(30));
        col.removeFromBottom(8);

        for (auto* c : { (juce::Component*)&mArmedTrackLabel,
                         (juce::Component*)&mCalibrateButton, (juce::Component*)&mAudioSettingsButton,
                         (juce::Component*)&mExportButton, (juce::Component*)&mImportButton,
                         (juce::Component*)&mVoiceLabel, (juce::Component*)&mVoiceCombo,
                         (juce::Component*)&mGenerateButton }) {
            c->setVisible(true);
        }
    } else {
        for (auto* c : { (juce::Component*)&mArmedTrackLabel,
                         (juce::Component*)&mCalibrateButton, (juce::Component*)&mAudioSettingsButton,
                         (juce::Component*)&mExportButton, (juce::Component*)&mImportButton,
                         (juce::Component*)&mVoiceLabel, (juce::Component*)&mVoiceCombo,
                         (juce::Component*)&mGenerateButton }) {
            c->setVisible(false);
        }
    }

    // MIDDLE: the tile viewport fills the rest. Its top edge is unchanged by the
    // bottom removals, so it stays at the arrange-rows origin for lockstep.
    mHeaderViewport.setBounds(col);
    syncTrackHeaders();
}

void MainComponent::triggerAnalyzeSongCommand() {
    if (gIsHeadlessTesting) {
        mUndoStack.executeCommand(std::make_unique<AnalyzeImportedSongCommand>("assets/fixtures/test_song.wav"), mProject);
        return;
    }
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Select Audio File to Analyze...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.wav;*.mp3;*.flac;*.ogg;*.aif;*.aiff"
    );
    auto chooserFlags = juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles;
    mFileChooser->launchAsync(chooserFlags, [this](const juce::FileChooser& fc) {
        auto file = fc.getResult();
        if (file.existsAsFile()) {
            std::string filePath = file.getFullPathName().toStdString();
            struct CompletedAnalysis {
                std::string referencePath;
                SongAnalysisData analysis;
            };
            auto completed = std::make_shared<CompletedAnalysis>();
            ProjectState source = mProject;
            const auto context = makeProjectJobContext({ "song_analysis" });
            std::weak_ptr<int> alive = mAliveToken;
            MainComponent* component = this;
            getJobQueue().enqueue(
                "song_analysis",
                "Analyze Imported Song",
                5,
                [filePath, source, completed](std::function<bool()> isCancelled, std::function<void(float)> updateProgress, std::string& outError, std::string& outResultRef) mutable -> bool {
                    AnalyzeImportedSongCommand command(filePath, 120.0, "C", isCancelled, updateProgress);
                    if (!command.execute(source)) {
                        outError = command.getErrorMessage();
                        return false;
                    }
                    completed->referencePath = source.referenceTrackPath;
                    completed->analysis = source.songAnalysis;
                    outResultRef = SongAnalyzer::toJson(completed->analysis);
                    return completed->analysis.hasAnalysis;
                },
                [alive, component, completed, context](const Job& job) {
                    if (job.status != JobStatus::Done || !completed->analysis.hasAnalysis) return;
                    if (alive.expired() || !component->claimProjectJobCompletion(job, context, "Analysis")) return;
                    component->mUndoStack.executeCommand(
                        std::make_unique<AnalyzeImportedSongCommand>(
                            completed->referencePath, completed->analysis, true), component->mProject);
                }, "", nullptr, context
            );
        }
    });
}

void MainComponent::triggerSeparateStemsCommand() {
    if (gIsHeadlessTesting) {
        mUndoStack.executeCommand(std::make_unique<SeparateStemsCommand>(), mProject);
        return;
    }
    auto completed = std::make_shared<StemSeparationResult>();
    ProjectState source = mProject;
    std::vector<std::string> affectedIds;
    for (const auto& track : mProject.tracks) affectedIds.push_back(track.id);
    const auto context = makeProjectJobContext(std::move(affectedIds));
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* component = this;
    const auto jobId = getJobQueue().enqueue(
        "source_separation", "Separate Into Stems", 300,
        [source, completed](std::function<bool()> isCancelled,
                            std::function<void(float)> progress,
                            std::string& error, std::string& resultRef) mutable {
            progress(0.05f);
            SeparateStemsCommand command("", "", isCancelled);
            command.setProgressReporter(progress);
            if (!command.execute(source)) {
                error = command.getErrorMessage();
                return false;
            }
            *completed = command.getResult();
            progress(1.0f);
            resultRef = completed->displayLabel;
            return true;
        },
        [alive, component, completed, context](const Job& job) {
            if (job.status != JobStatus::Done || !completed->success) return;
            if (alive.expired() || !component->claimProjectJobCompletion(job, context, "Separation")) return;
            component->mUndoStack.executeCommand(
                std::make_unique<SeparateStemsCommand>(*completed), component->mProject);
            component->mStatusBar.setStatus(completed->displayLabel,
                                            MetalStatusBar::Severity::Ok);
        }, "", nullptr, context);
    mStatusBar.setStatus(jobId.empty() ? "Could not queue stem separation."
                                        : "Stem separation queued. Cancel it in Jobs.",
                         jobId.empty() ? MetalStatusBar::Severity::Warn : MetalStatusBar::Severity::Ok);
}

/**
 * R38 N41: a recording came in and nobody knows its tempo, so it plays at its own speed. Measure it
 * from its sound in a job (the window never waits) and, when the answer is steady, ask whether the
 * song should use it. The status bar says it is measuring, so the person knows something is happening.
 */
void MainComponent::offerMeasuredTempo(const std::string& regionId) {
    if (gIsHeadlessTesting) return;
    std::string error;
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* component = this;
    const auto job = enqueueTempoMeasurement(mProject, regionId,
        [alive, component, regionId](const Job& done) {
            if (alive.expired() || done.status != JobStatus::Done) return;
            component->answerMeasuredTempo(regionId, juce::JSON::parse(juce::String(done.resultRef)));
        }, error);
    if (!job.empty())
        mStatusBar.setStatus("Measuring the recording's tempo from its sound...", MetalStatusBar::Severity::Ok);
}

/** The measured tempo, told: a question when it is steady, otherwise one line in the status bar. */
void MainComponent::answerMeasuredTempo(const std::string& regionId, const juce::var& reading) {
    auto [track, region] = findRegion(mProject, regionId);
    if (!track || !region || region->loopOriginalBpm > 0) return;   // changed meanwhile: nothing to offer
    const auto sentence = reading["sentence"].toString();
    if (!static_cast<bool>(reading["known"]) || !static_cast<bool>(reading["steady"])) {
        // A one-shot or a short sample has no tempo to tell; a warning for each would only be noise.
        if (sentence.contains("shorter than 8 seconds")) return;
        mStatusBar.setStatus(sentence, MetalStatusBar::Severity::Warn);
        return;
    }
    const double bpm = reading["bpm"], firstBeat = reading["first_beat_sec"];
    const auto bpmText = juce::String(bpm, 1);
    juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon, "This recording's tempo",
        sentence + "\n\nSet the song to " + bpmText + " BPM so its bar lines follow this recording? The recording "
        "keeps its own speed, and moves less than a beat so its beats sit on the grid. Undo puts it all back.",
        "Set the song to " + bpmText + " BPM", "Leave it as it is", this,
        juce::ModalCallbackFunction::create([this, regionId, bpm, firstBeat](int choice) {
            if (choice != 1) return;
            if (executeCommandWithGUIFeedback(std::make_unique<AdoptRecordingTempoCommand>(mEngine, regionId, bpm, firstBeat, true)))
                mStatusBar.setStatus(mUndoStack.getLastResultMessage(), MetalStatusBar::Severity::Ok);
            resized();
            repaint();
        }));
}

void MainComponent::triggerFreezeTrackCommand(const std::string& trackId) {
    if (gIsHeadlessTesting) {
        executeCommandWithGUIFeedback(std::make_unique<FreezeTrackCommand>(mEngine, trackId));
        return;
    }
    ProjectState source = mProject;
    const auto* sourceTrack = findTrack(source, trackId);
    const std::string trackName = sourceTrack ? sourceTrack->name : trackId;
    auto completed = std::make_shared<FreezeRenderResult>();
    const auto context = makeProjectJobContext({trackId});
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* component = this;
    const auto jobId = getJobQueue().enqueue(
        "freeze_track", "Freeze Track", 60,
        [source, trackId, completed](std::function<bool()> cancelled,
                                     std::function<void(float)> progress,
                                     std::string& error, std::string& resultRef) {
            *completed = OfflineRenderService::renderFreezeGeneration(
                source, trackId, std::move(cancelled), std::move(progress));
            if (!completed->success) {
                error = completed->errorMessage;
                return false;
            }
            resultRef = completed->filePath;
            return true;
        },
        [alive, component, completed, context, trackId, trackName](const Job& job) {
            if (alive.expired()) return;
            if (job.status == JobStatus::Failed) {
                component->setHeaderFreezeJob(trackId, TrackHeaderComponent::FreezeJob::Failed, juce::String(job.error));
                component->mStatusBar.setStatus(
                    "Freeze failed for '" + juce::String(trackName) + "': " + juce::String(job.error),
                    MetalStatusBar::Severity::Error);
                return;
            }
            component->setHeaderFreezeJob(trackId, TrackHeaderComponent::FreezeJob::None);
            if (job.status != JobStatus::Done || !completed->success) return;
            if (alive.expired() || !component->claimProjectJobCompletion(job, context, "Freeze")) {
                juce::File(completed->filePath).deleteFile();
                return;
            }
            const bool installed = component->mUndoStack.executeCommand(
                std::make_unique<FreezeTrackCommand>(component->mEngine, trackId, *completed),
                component->mProject);
            if (!installed)
                component->setHeaderFreezeJob(trackId, TrackHeaderComponent::FreezeJob::Failed,
                                              juce::String(component->mUndoStack.getLastErrorMsg()));
            component->mStatusBar.setStatus(
                installed ? "'" + juce::String(trackName) + "' frozen. Volume, pan and mute remain editable."
                          : "Freeze could not be installed for '" + juce::String(trackName) + "': "
                            + juce::String(component->mUndoStack.getLastErrorMsg()),
                installed ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
        }, "", [alive, component, trackName, trackId](const Job&) {
            if (alive.expired()) return;
            component->setHeaderFreezeJob(trackId, TrackHeaderComponent::FreezeJob::None);
            component->mStatusBar.setStatus(
                "Freeze cancelled for '" + juce::String(trackName) + "'. The track was not changed.",
                MetalStatusBar::Severity::Warn);
        }, context);
    setHeaderFreezeJob(trackId, jobId.empty() ? TrackHeaderComponent::FreezeJob::Failed : TrackHeaderComponent::FreezeJob::Running,
                       jobId.empty() ? juce::String("the job could not be queued.") : juce::String());
    mStatusBar.setStatus(jobId.empty() ? "Could not queue track freeze."
                                       : "Track freeze queued. Cancel it in Jobs.",
                         jobId.empty() ? MetalStatusBar::Severity::Warn
                                       : MetalStatusBar::Severity::Ok);
}

/** F68 s3: tells the track's freeze button what its job is doing. */
void MainComponent::setHeaderFreezeJob(const std::string& trackId, TrackHeaderComponent::FreezeJob state,
                                       const juce::String& why) {
    for (const auto& header : mTrackHeaders)
        if (header && header->trackId() == trackId) header->setFreezeJob(state, why);
}

void MainComponent::ensureProjectJobIdentity() {
    if (mProject.projectId.empty())
        mProject.projectId = juce::Uuid().toString().toStdString();
}

ProjectJobContext MainComponent::makeProjectJobContext(std::vector<std::string> affectedIds) {
    ensureProjectJobIdentity();
    ProjectJobContext context;
    context.projectId = mProject.projectId;
    context.sessionGeneration = currentSongSession();
    context.sourceRevision = mUndoStack.getVersion();
    context.affectedIds = std::move(affectedIds);
    context.outputGeneration = juce::Uuid().toString().toStdString();
    return context;
}

void MainComponent::invalidateCurrentProjectJobs(const std::string& reason) {
    if (!mProject.projectId.empty())
        getJobQueue().invalidateProjectJobs(mProject.projectId, currentSongSession(), reason);
    if (auto* client = GuestServiceClient::getActiveInstance()) {
        for (const auto& job : client->getJobs())
            if (job.projectId == mProject.projectId && job.sessionGeneration == currentSongSession()
                && (job.status == "queued" || job.status == "running"))
                client->cancelJob(job.jobId);
    }
}

bool MainComponent::claimProjectJobCompletion(const Job& job, const ProjectJobContext& context,
                                              const char* operationName) {
    std::string reason;
    if (mProject.projectId == context.projectId
        && currentSongSession() == context.sessionGeneration
        && mUndoStack.getVersion() == context.sourceRevision
        && getJobQueue().claimProjectCompletion(job.jobId, mProject.projectId,
            currentSongSession(), mUndoStack.getVersion(), context.affectedIds, reason))
        return true;
    if (reason.empty()) reason = "the song changed while work was running";
    mStatusBar.setStatus(juce::String(operationName) + " result is stale and was not applied: " + reason,
                         MetalStatusBar::Severity::Warn);
    return false;
}

void MainComponent::triggerProposeArrangementCommand() {
    // In-flight feedback: this is a menu item with no dialog, so without a
    // status line nothing on screen would change and it would read as broken.
    bool ok = mUndoStack.executeCommand(std::make_unique<ProposeArrangementCommand>(), mProject);
    mStatusBar.setStatus(
        ok ? "Arrangement proposed. See the arrangement panel."
           : "Could not propose an arrangement: " + juce::String(mUndoStack.getLastErrorMsg()),
        ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
}

void MainComponent::triggerGenerateVariationCommand() {
    ProjectState source = mProject;
    LastVariation::clear();
    const auto jobId = getJobQueue().enqueue(
        "generate_variation", juce::String::fromUTF8("Generate Variation — estimated cost 0.10").toStdString(), 1,
        [source](std::function<bool()> isCancelled, std::function<void(float)> progress,
                 std::string& error, std::string& resultRef) mutable {
            progress(0.05f);
            GenerateVariationCommand command("whole_arrangement", 0.50, "", false, isCancelled);
            if (!command.execute(source)) {
                error = command.getErrorMessage();
                return false;
            }
            if (isCancelled()) { error = "Variation generation was cancelled"; return false; }
            progress(1.0f);
            resultRef = command.getResult().variationId;
            return true;
        });
    mStatusBar.setStatus(jobId.empty() ? "Could not queue variation generation."
                                        : "Variation queued (estimated cost 0.10). Cancel it in Jobs.",
                         jobId.empty() ? MetalStatusBar::Severity::Warn : MetalStatusBar::Severity::Ok);
}

bool MainComponent::setVariationAuditionSource(bool hearVariation) {
    const auto variation = LastVariation::get();
    if (hearVariation && !variation.success) {
        mStatusBar.setStatus("No variation is ready to compare.", MetalStatusBar::Severity::Warn);
        return false;
    }
    const ProjectState& audible = hearVariation ? variation.variationProject : mProject;
    std::string error;
    mEngine.syncProjectGlobalState(audible);
    if (!syncEngineTracks(audible, mEngine, &error)) {
        mStatusBar.setStatus("Could not switch the comparison: " + juce::String(error),
                             MetalStatusBar::Severity::Error);
        return false;
    }
    syncEngineMidiNotes(audible, mEngine);
    mVariationAuditionActive = hearVariation;
    mStatusBar.setStatus(hearVariation ? juce::String::fromUTF8("Compare Variation — hearing NEW")
                                        : juce::String::fromUTF8("Compare Variation — hearing ORIGINAL"),
                         MetalStatusBar::Severity::Ok);
    return true;
}

void MainComponent::discardVariation() {
    if (mVariationAuditionActive) setVariationAuditionSource(false);
    LastVariation::clear();
    mVariationAuditionActive = false;
    mStatusBar.setStatus("Variation discarded. The original song was not changed.",
                         MetalStatusBar::Severity::Ok);
}

void MainComponent::toggleTempoLane() {
    mTempoLaneVisible = !mTempoLaneVisible;
    // The rows below move by the lane's height, so the whole arrange band and the
    // left column both have to be laid out again -- not just the lane.
    resized();
    repaint();
}

void MainComponent::layoutCenter(juce::Rectangle<int> r) {
    // No-op: prevents playhead and tempo widgets from floating on top of tracks list
}

// Task 6: place the selected track's pan/insert/input routing controls inside
// the docked Mixer panel and hide every other track's per-track controls. The
// per-track volume/mute/solo/arm are owned by the left-column tile now (T2), so
// they stay hidden here permanently -- only routing surfaces in the panel. The
// MIDI input-routing combo (parked in the old mixer strip by T3) lands here.
void MainComponent::layoutMixerPanelPerTrack() {
    if (!mMixerPanel) return;
    juce::Slider* pan = nullptr;
    InsertSlotListComponent* insertList = nullptr;
    juce::ComboBox* input = nullptr;
    for (auto& ctrl : mTrackMixerControls) {
        bool selected = (ctrl.trackId == mActiveTrackId);
        if (selected) {
            pan = ctrl.panSlider.get();
            insertList = ctrl.insertList.get();
            input = ctrl.inputCombo.get();
        } else {
            if (ctrl.panSlider) ctrl.panSlider->setVisible(false);
            if (ctrl.insertList) ctrl.insertList->setVisible(false);
            if (ctrl.inputCombo) ctrl.inputCombo->setVisible(false);
        }
    }
    if (pan) mMixerPanel->addAndMakeVisible(*pan);
    if (insertList) mMixerPanel->addAndMakeVisible(*insertList);
    if (input) mMixerPanel->addAndMakeVisible(*input);
    mMixerPanel->setPerTrackControls(pan, insertList, input);
}

void MainComponent::mouseDoubleClick(const juce::MouseEvent& event) {
    auto pos = event.position;
    if (mAutomationMode) {
        handleAutomationDoubleClick(pos);   // F68: add (snapped) or delete, on any row
        return;
    }

    for (int i = 0; i < static_cast<int>(mProject.tracks.size()); ++i) {
        auto& track = mProject.tracks[static_cast<size_t>(i)];
        float yPos = yPosForTrackIndex(i);
        if (pos.y >= yPos && pos.y <= yPos + track.rowHeight - 5.0f) {
            for (const auto& r : track.regions) {
                float rx = mTimelineTransform.getXForBeat(r.startBeat);
                float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
                if (pos.x >= rx && pos.x <= rx + rw && r.type == RegionType::Midi) {
                    setActiveTrack(track.id);
                    mActiveRegionId = r.id;
                    mPianoRollEditor->setRegion(track.id, r.id);
                    showPianoRoll(true);
                    return;
                }
                if (pos.x >= rx && pos.x <= rx + rw && r.type == RegionType::Audio) {
                    // F48 s2: a recording opens where its timing can be seen and moved.
                    const std::string regionId = r.id;
                    setActiveTrack(track.id);
                    openTimingEditorForRegion(regionId);
                    return;
                }
            }
        }
    }
}


void MainComponent::paint(juce::Graphics& g) {
    MusiqueBox::ScopedSlowSection slowPaint("window paint");   // F73 diagnostic, off by default
    int topBarHeight = static_cast<int>(getTopBarHeight());
    if ((mPianoRollEditor && mPianoRollEditor->isVisible()) || (mScoreView && mScoreView->isVisible())) {
        g.fillAll(juce::Colour(0xff12131c));
        mMetalLnf.paintCachedPanel(g, { 0, 0, getWidth(), topBarHeight }, false, 0.0f);
        return;
    }

    clampVerticalScroll();
    g.fillAll(kArrangeBg); // README: the arrange area is a uniform dark well (#17191C).

    // Draw background grid lines behind the tracks
    drawGridLines(g);

    // The left control sidebar and the right parameter column are brushed metal
    // (README "track sidebar"). Cached because paint() runs at 60fps during
    // playback and re-striping grain every frame would waste UI-thread time
    // (skin rule S4). Grain runs horizontally here — the metal's long axis is
    // vertical, and the README says the grain follows the panel's long axis.
    mMetalLnf.paintCachedPanel(g, { 0, topBarHeight, static_cast<int>(arrangeLeftX()), getHeight() - topBarHeight }, true, 0.0f);
    // Task 6: the right side is now a real docked column component (LoopBrowser
    // or MixerPanel) that paints its own metal, so there is no separate right
    // metal band to draw here. When no column is docked, arrangeRightX() ==
    // getWidth() and the arrange well simply extends to the window edge.

    // (The old "Tracks Count" debug readout is gone: it collided with the
    // sidebar buttons under the taller metal toolbar, and the tracks are
    // visible directly — the design has no such label.)
    
    // Draw tracks (clipped to arrange lane below top bar and ruler)
    {
        juce::Graphics::ScopedSaveState save(g);
        int arrangeTop = topBarHeight + 30; // 30px ruler height
        int arrangeHeight = std::max(0, getHeight() - arrangeTop);
        int arrangeLeft = static_cast<int>(arrangeLeftX());
        int arrangeWidth = std::max(0, static_cast<int>(arrangeRightX() - arrangeLeftX()));
        g.reduceClipRegion(arrangeLeft, arrangeTop, arrangeWidth, arrangeHeight);

        // F73: only the rows that are on screen (and inside what is being repainted). Every
        // track was drawn before -- clipped, but still laid out region by region -- so with
        // 255 tracks one paint took ~270 ms and every edit froze the window that long.
        // Each row draws only inside its own band (drawTrack, drawDragPreview), so a row
        // wholly outside the clip has nothing to show.
        const auto clip = g.getClipBounds();
        const int trackCount = static_cast<int>(mProject.tracks.size());
        float top = yPosForTrackIndex(0);   // then each row's own height, as yPosForTrackIndex adds them
        for (int i = 0; i < trackCount; ++i) {
            const auto& track = mProject.tracks[static_cast<size_t>(i)];
            const float bottom = top + track.rowHeight;
            if (bottom >= static_cast<float>(clip.getY()) && top <= static_cast<float>(clip.getBottom()))
                drawTrack(g, i, track);
            top = bottom;
        }
        if (mAutomationMode && masterLaneSelected()) paintMasterLaneRow(g);   // F68
    }

    if (mProject.tracks.empty()) {
        g.setColour(juce::Colour(0xff94a3b8));
        g.setFont(juce::Font(15.0f, juce::Font::italic));
        juce::Rectangle<int> arrangeArea(
            static_cast<int>(arrangeLeftX()),
            topBarHeight + 30,
            static_cast<int>(arrangeRightX() - arrangeLeftX()),
            getHeight() - topBarHeight - 30 - 26
        );
        g.drawText("No tracks in project. Press '+' or Import to start.", arrangeArea, juce::Justification::centred);
    }
    
    // Draw Ruler (draws on top of grid lines and tracks)
    drawRuler(g);
    drawSectionLane(g);
    drawRubberBandSelection(g);
    
    // Draw Mode Banner (on top of tracks/ruler)
    drawModeBanner(g);
    
    // The brushed-metal toolbar band (design card 1a). Painted after tracks
    // so scrolled content can never bleed over it; cached because redrawing
    // grain stripes at 60fps would waste UI-thread time.
    if (mIsDraggingTrackHeader && mDragTrackTargetIndex >= 0 && mDragTrackTargetIndex < static_cast<int>(mProject.tracks.size())) {
        float lineY = yPosForTrackIndex(mDragTrackTargetIndex);
        g.setColour(juce::Colour(0xff00e5ff));
        g.fillRect(0.0f, lineY - 2.0f, static_cast<float>(getWidth()), 4.0f);
    }

    drawVerticalScrollbar(g);
}

// Thin custom-drawn scrollbar (not a juce::ScrollBar component, to avoid
// stealing timeline mouse events) shown only when the track list overflows
// the visible area, so it never adds visual noise to a small project.
void MainComponent::drawVerticalScrollbar(juce::Graphics& g) {
    float maxScroll = maxVerticalScroll();
    if (maxScroll <= 0.0f) return;

    // Task 6: no bottom mixer strip any more, so the track area runs to the
    // status bar. The scrollbar sits just inside the arrange band's right edge
    // (which arrangeRightX() shrinks when a right column is docked).
    float trackAreaTop = arrangeRowsTopY();
    float trackAreaHeight = static_cast<float>(getHeight()) - trackAreaTop;
    float contentHeight = totalTracksContentHeight();

    float thumbHeight = std::max(20.0f, trackAreaHeight * (trackAreaHeight / contentHeight));
    float thumbY = trackAreaTop + (mVerticalScrollY / maxScroll) * (trackAreaHeight - thumbHeight);

    // Right Scrollbar
    float barRightX = arrangeRightX() - 6.0f;
    g.setColour(juce::Colour(0xff2a2d3d));
    g.fillRoundedRectangle(barRightX, trackAreaTop, 4.0f, trackAreaHeight, 2.0f);
    g.setColour(juce::Colour(0xff5a5f78));
    g.fillRoundedRectangle(barRightX, thumbY, 4.0f, thumbHeight, 2.0f);

    // Left Scrollbar (to scroll tracks list manually)
    // Sits in the gap between the left header column and the timeline/arrange grid
    float barLeftX = arrangeLeftX() - 7.0f;
    g.setColour(juce::Colour(0xff2a2d3d));
    g.fillRoundedRectangle(barLeftX, trackAreaTop, 4.0f, trackAreaHeight, 2.0f);
    g.setColour(juce::Colour(0xff5a5f78));
    g.fillRoundedRectangle(barLeftX, thumbY, 4.0f, thumbHeight, 2.0f);
}

void MainComponent::drawPlayhead(juce::Graphics& g) {
    float timelineStartX = mTimelineTransform.timelineStartX;
    float playheadX = mTimelineTransform.getXForBeat(mEngine.getPlayheadBeats());
    float maxTimelineWidth = arrangeRightX();
    if (playheadX >= timelineStartX && playheadX <= maxTimelineWidth) {
        const Finish& f = mMetalLnf.finish();
        float top = getTopBarHeight();
        float bottom = static_cast<float>(getHeight());
        // README playhead: a 1px line in the finish Glow with a soft glow halo
        // and a triangle marker at the top. The halo is a wider translucent band.
        g.setColour(f.glow.withAlpha(0.25f));
        g.fillRect(playheadX - 1.5f, top, 3.0f, bottom - top);
        g.setColour(f.glow);
        g.drawVerticalLine(static_cast<int>(playheadX), top, bottom);
        juce::Path tri;
        tri.addTriangle(playheadX - 5.0f, top, playheadX + 5.0f, top, playheadX, top + 7.0f);
        g.fillPath(tri);
    }
}

// Parses the user-chosen hex string ("#rrggbb" or "rrggbb") into an opaque
// Colour. juce::Colour::fromString expects a full ARGB hex payload; without
// prepending "FF" a bare 6-digit RGB string parses with a zero alpha byte
// and paints invisibly, so the alpha prefix is added unconditionally here.
juce::Colour MainComponent::trackBaseColor(const Track& track) const {
    if (track.colorHex.empty()) return juce::Colour(0xff1e1f2a);
    return juce::Colour::fromString("FF" + juce::String(track.colorHex));
}

// Small fixed swatch palette rather than a full ColourSelector dialog -
// enough to tell tracks apart at a glance without adding a modal picker to
// a real-time app whose whole point is staying in a fast edit/audition loop.
void MainComponent::showTrackColorPicker(const std::string& trackId) {
    static const std::vector<std::pair<std::string, std::string>> palette = {
        {"Default", ""},
        {"Red", "#ef4444"},
        {"Orange", "#f59e0b"},
        {"Yellow", "#eab308"},
        {"Green", "#10b981"},
        {"Cyan", "#00e5ff"},
        {"Blue", "#3b82f6"},
        {"Purple", "#b388ff"},
        {"Pink", "#ec4899"},
    };

    juce::PopupMenu menu;
    for (size_t i = 0; i < palette.size(); ++i) {
        juce::PopupMenu::Item item(palette[i].first);
        item.itemID = static_cast<int>(i) + 1;
        if (!palette[i].second.empty()) {
            item.colour = juce::Colour::fromString("FF" + juce::String(palette[i].second));
        }
        menu.addItem(item);
    }

    menu.showMenuAsync(juce::PopupMenu::Options(), [this, trackId](int result) {
        if (result <= 0) return;
        std::string hex = palette[static_cast<size_t>(result - 1)].second;
        mUndoStack.executeCommand(std::make_unique<SetTrackColorCommand>(trackId, hex), mProject);
        repaint();
    });
}

void MainComponent::drawTrack(juce::Graphics& g, int index, const Track& track) {
    float yPos = yPosForTrackIndex(index);
    float rowBodyHeight = track.rowHeight - 5.0f;
    juce::Colour trackTint = trackBaseColor(track);
    const Finish& f = mMetalLnf.finish();

    // The track header now lives in the left-column tile viewport (M2.5 Task 3):
    // this arrange row draws ONLY the lane. The hue strip, name text, painted
    // arm dot, color swatch, input level meter and active-header glow that used
    // to be painted here are gone -- the TrackHeaderComponent tile owns them and
    // its own hit-testing now (rule G1). We keep just the lane cues: a faint row
    // separator, and a whisper of finish glow on the active row so the eye finds
    // it. (KEPT deliberately; do NOT re-add header painting here.)
    float laneLeft = arrangeLeftX();
    float laneRight = arrangeRightX();
    g.setColour(f.line.withAlpha(0.18f));
    g.drawHorizontalLine(static_cast<int>(yPos + rowBodyHeight), laneLeft, laneRight);
    if (track.id == mActiveTrackId) {
        g.setColour(f.glow.withAlpha(0.05f));
        g.fillRect(laneLeft, yPos, laneRight - laneLeft, rowBodyHeight);
    }

    if (track.regions.empty()) {
        g.setColour(f.line);
        g.drawText("Arm, set Cycle in the ruler, then Record a take.",
            juce::Rectangle<float>(laneLeft + 12, yPos + 4, laneRight - laneLeft - 24, rowBodyHeight - 8),
            juce::Justification::centredLeft, true);
    }

    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxWidth = arrangeRightX() - timelineStartX;
    for (const auto& r : track.regions) {
        float rx = mTimelineTransform.getXForBeat(r.startBeat);
        float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
        
        // Clip region drawing to the timeline viewable area
        if (rx + rw > timelineStartX && rx < timelineStartX + maxWidth) {
            float drawX = std::max(rx, timelineStartX);
            float drawW = rw;
            if (rx < timelineStartX) {
                drawW -= (timelineStartX - rx);
            }
            if (drawX + drawW > timelineStartX + maxWidth) {
                drawW = timelineStartX + maxWidth - drawX;
            }
            
            if (drawW > 0.0f) {
                // Clip hue: the track's own colour when set, else the README
                // type defaults (audio cyan, MIDI violet). Clips render as
                // rounded 6px two-stop dark gradients of that hue with a 1px
                // lighter border — "tinted glass" over the dark arrange well.
                juce::Colour hue = !track.colorHex.empty()
                    ? trackTint
                    : (r.type == RegionType::Audio ? juce::Colour(0xff00e5ff) : juce::Colour(0xffb388ff));
                juce::Rectangle<float> rect(drawX, yPos + 4.0f, drawW, track.rowHeight - 13.0f);
                float dim = mAutomationMode ? 0.25f : 1.0f;
                juce::ColourGradient clipGrad(hue.withMultipliedAlpha(dim), rect.getX(), rect.getY(),
                                              hue.darker(0.45f).withMultipliedAlpha(dim), rect.getX(), rect.getBottom(), false);
                g.setGradientFill(clipGrad);
                g.fillRoundedRectangle(rect, 6.0f);
                g.setColour(hue.brighter(0.35f).withMultipliedAlpha(dim));
                g.drawRoundedRectangle(rect.reduced(0.5f), 6.0f, 1.0f);

                const bool selected = std::find(mProject.selection.selectedRegionIds.begin(),
                    mProject.selection.selectedRegionIds.end(), r.id) != mProject.selection.selectedRegionIds.end();
                if (r.id == mActiveRegionId || selected) {
                    g.setColour(f.glow.withAlpha(mAutomationMode ? 0.4f : 1.0f));
                    g.drawRoundedRectangle(rect.reduced(0.5f), 6.0f, selected ? 3.0f : 2.0f);
                }
                
                if (r.type == RegionType::Audio) {
                    // R22 s1 rule 3: the engine keys its buffers by the RESOLVED
                    // path, so the waveform has to ask with the same key the
                    // engine was given, not with the relative stored reference.
                    std::string enginePath = resolveAssetPath(r.fileReference, mProject).getFullPathName().toStdString();
                    auto audioBuffer = mEngine.getAudioBuffer(enginePath);
                    // F53 s2: a long file is streamed, not held -- its picture comes
                    // from a small min/max summary made when it was loaded.
                    auto overview = audioBuffer == nullptr ? mEngine.getWaveformOverview(enginePath) : nullptr;
                    const int64_t sourceFrames = audioBuffer != nullptr ? audioBuffer->getNumSamples()
                        : (overview != nullptr ? overview->numFrames : 0);
                    if (sourceFrames > 0) {
                        int w = static_cast<int>(rect.getWidth());
                        int h = static_cast<int>(rect.getHeight());
                        if (w > 0 && h > 0) {
                            int numSamples = static_cast<int>(sourceFrames);
                            
                            double fileSR = mEngine.getFileSampleRate(enginePath);
                            double sr = mEngine.getSampleRate();
                            // F32c s1: an unstamped file is assumed to have been
                            // played at the song's tempo -- and under a tempo map
                            // "the song's tempo" is whatever is in force where the
                            // region sits, not the tempo of bar 1. The arithmetic
                            // below stays scalar because a file HAS one tempo of
                            // its own; the map only decides which one that is.
                            double currentBpm = mProject.tempoMap.getBpmAtBeat(r.startBeat, mProject.bpm);
                            double fileBpm = (r.loopOriginalBpm > 0.0) ? r.loopOriginalBpm : currentBpm;
                            const bool nativeClock = hasNativeCapturedTake(r);
                            
                            double loopLengthBeats = r.loopLengthBeats;
                            if (r.loopEnabled && loopLengthBeats <= 0.0) {
                                if (fileSR > 0.0 && fileBpm > 0.0) {
                                    loopLengthBeats = (static_cast<double>(numSamples) / fileSR) * fileBpm / 60.0;
                                } else {
                                    loopLengthBeats = r.lengthBeats;
                                }
                            }
                            
                            WaveformCacheKey key{ r.id, w, h, mAutomationMode, currentBpm, r.clipStartBeat, r.loopEnabled, loopLengthBeats, r.loopOriginalBpm };
                            auto cacheIt = mWaveformCache.find(key);
                            if (cacheIt == mWaveformCache.end()) {
                                if (mWaveformCache.size() > 100) {
                                    mWaveformCache.clear();
                                }
                                juce::Image img(juce::Image::ARGB, w, h, true);
                                juce::Graphics ig(img);
                                ig.setColour(juce::Colour(0x70ffffff).withAlpha(mAutomationMode ? 0.15f : 0.44f));
                                
                                const float* samples = audioBuffer != nullptr ? audioBuffer->getReadPointer(0) : nullptr;
                                float midY = static_cast<float>(h) / 2.0f;
                                
                                for (int x = 0; x < w; x += 2) {
                                    double drawBeat = mTimelineTransform.getBeatForX(rect.getX() + x);
                                    double relBeat = drawBeat - r.startBeat;
                                    
                                    if (r.loopEnabled && loopLengthBeats > 0.0) {
                                        relBeat = std::fmod(relBeat, loopLengthBeats);
                                        if (relBeat < 0.0) relBeat += loopLengthBeats;
                                    }
                                    
                                    double fileBeat = relBeat + r.clipStartBeat;
                                    double fileIdx = 0.0;
                                    if (fileBpm > 0.0 && fileSR > 0.0) {
                                        fileIdx = fileBeat * 60.0 * fileSR / fileBpm;
                                    }
                                    if (nativeClock) fileIdx = nativeSourceFrameAtBeat(mProject, r, drawBeat, fileSR, fileBpm);
                                    
                                    int sampleStart = static_cast<int>(std::floor(fileIdx));
                                    
                                    double drawNextBeat = mTimelineTransform.getBeatForX(rect.getX() + x + 2);
                                    double relNextBeat = drawNextBeat - r.startBeat;
                                    if (r.loopEnabled && loopLengthBeats > 0.0) {
                                        relNextBeat = std::fmod(relNextBeat, loopLengthBeats);
                                        if (relNextBeat < 0.0) relNextBeat += loopLengthBeats;
                                    }
                                    double fileNextBeat = relNextBeat + r.clipStartBeat;
                                    double fileNextIdx = 0.0;
                                    if (fileBpm > 0.0 && fileSR > 0.0) {
                                        fileNextIdx = fileNextBeat * 60.0 * fileSR / fileBpm;
                                    }
                                    if (nativeClock) fileNextIdx = nativeSourceFrameAtBeat(mProject, r, drawNextBeat, fileSR, fileBpm);
                                    int sampleEnd = static_cast<int>(std::floor(fileNextIdx));
                                    
                                    sampleStart = std::clamp(sampleStart, 0, numSamples - 1);
                                    sampleEnd = std::clamp(sampleEnd, sampleStart + 1, numSamples);
                                    
                                    float maxVal = 0.0f;
                                    float minVal = 0.0f;
                                    if (samples == nullptr) {
                                        overview->minMax(sampleStart, sampleEnd, minVal, maxVal);
                                    } else {
                                        for (int s = sampleStart; s < sampleEnd; ++s) {
                                            float val = samples[s];
                                            if (val > maxVal) maxVal = val;
                                            if (val < minVal) minVal = val;
                                        }
                                    }
                                    
                                    float yMin = midY + minVal * (static_cast<float>(h) / 2.0f) * 0.9f;
                                    float yMax = midY + maxVal * (static_cast<float>(h) / 2.0f) * 0.9f;
                                    ig.drawVerticalLine(x, yMin, yMax);
                                }
                                cacheIt = mWaveformCache.emplace(key, std::move(img)).first;
                            }
                            g.drawImageAt(cacheIt->second, static_cast<int>(rect.getX()), static_cast<int>(rect.getY()));
                        }
                    }
                } else if (r.type == RegionType::Midi && !r.midiNotes.empty()) {
                    int minP = 127, maxP = 0;
                    for (const auto& note : r.midiNotes) {
                        if (note.pitch < minP) minP = note.pitch;
                        if (note.pitch > maxP) maxP = note.pitch;
                    }
                    if (maxP < minP) { minP = 48; maxP = 72; }
                    else if (maxP == minP) { minP -= 6; maxP += 6; }
                    else { minP -= 2; maxP += 2; }
                    
                    juce::Colour noteColor = (track.type == TrackType::Drummer) 
                        ? juce::Colour(0xff00ff88)   // Neon green/mint for drum hits
                        : juce::Colour(0xffffffff);  // Clean bright white for melodic notes
                    
                    for (const auto& note : r.midiNotes) {
                        float nx = mTimelineTransform.getXForBeat(r.startBeat + note.startBeat);
                        float nw = std::max(3.0f, mTimelineTransform.getWidthForBeats(note.lengthBeats));
                        
                        float pct = 1.0f - static_cast<float>(note.pitch - minP) / (maxP - minP);
                        float ny = rect.getY() + 3.0f + pct * (rect.getHeight() - 10.0f);
                        float nh = 4.0f;
                        
                        juce::Rectangle<float> noteRect(nx, ny, nw, nh);
                        if (noteRect.intersects(rect)) {
                            auto intersected = noteRect.getIntersection(rect);
                            g.setColour(juce::Colours::black.withAlpha(0.5f));
                            g.drawRect(intersected, 1.0f);
                            g.setColour(noteColor.withAlpha(mAutomationMode ? 0.25f : 0.85f));
                            g.fillRoundedRectangle(intersected.reduced(0.5f), 1.0f);
                        }
                    }
                }
                
                g.setColour(juce::Colours::black.withAlpha(mAutomationMode ? 0.3f : 1.0f));
                g.setFont(juce::Font(11.0f));
                juce::File rFile(r.fileReference);
                juce::String nameText = r.name.empty() ? (r.type == RegionType::Audio ? rFile.getFileName() : juce::String("MIDI Region")) : juce::String(r.name);
                if (!r.voiceId.empty() && r.voiceId != track.voiceId) {
                    nameText += "  [" + juce::String(r.voiceId) + "]";
                }
                if (r.type == RegionType::Midi) {
                    std::string progression = getRegionChordProgression(r);
                    if (!progression.empty()) {
                        nameText += " [" + juce::String(progression) + "]";
                    }
                }
                if (r.takes.size() > 1) {
                    int activeIdx = 1;
                    for (size_t ti = 0; ti < r.takes.size(); ++ti) {
                        if (r.takes[ti].takeId == r.activeTakeId) {
                            activeIdx = static_cast<int>(ti + 1);
                            break;
                        }
                    }
                    nameText += " [T " + juce::String(activeIdx) + "/" + juce::String(r.takes.size()) + "]";
                }
                if (const int stretched = regionStretchPercent(r); stretched != 0) {
                    nameText += "  [stretched " + juce::String(stretched) + "%]"; // F59: a stretch is visible
                }
                // F48 s1: a take playing with timing edits says so on the region itself
                // (a feature a person cannot see is a defect). Wording from one place.
                for (const auto& tk : r.takes) {
                    if (tk.takeId != r.activeTakeId || !tk.timingMap.isActive()) continue;
                    nameText += " " + juce::String(timingBadgeText(true, mEngine.getRegionTimingStatus(r.id)));
                }
                
                // Milestone F2: Stale Badge Rendering
                if (r.type == RegionType::Audio && r.isGenerated) {
                    uint64_t curUndoVer = mUndoStack.getVersion();
                    auto cacheIt = mStalenessCache.find(r.id);
                    if (cacheIt == mStalenessCache.end() || cacheIt->second.undoVersion != curUndoVer) {
                        state::StalenessResult res = state::evaluateStaleness(mProject, r);
                        mStalenessCache[r.id] = StalenessCacheEntry{ curUndoVer, res };
                    }
                    const auto& stRes = mStalenessCache[r.id].result;
                    if (stRes.isStale) {
                        float badgeX = rect.getRight() - 18.0f;
                        float badgeY = rect.getY() + 3.0f;
                        juce::Rectangle<float> badgeRect(badgeX, badgeY, 14.0f, 14.0f);
                        g.setColour(juce::Colour(0xfff59e0b)); // Amber badge background
                        g.fillEllipse(badgeRect);
                        g.setColour(juce::Colours::black);
                        g.setFont(juce::Font(10.0f, juce::Font::bold));
                        g.drawText("!", badgeRect, juce::Justification::centred, false);
                    }
                }

                if (r.takesExpanded && !r.takes.empty()) {
                    float laneH = rect.getHeight() / static_cast<float>(r.takes.size());
                    g.setFont(juce::Font(10.0f));
                    for (size_t ti = 0; ti < r.takes.size(); ++ti) {
                        const auto& tk = r.takes[ti];
                        bool isActive = (tk.takeId == r.activeTakeId);
                        juce::Rectangle<float> laneRect = rect.withY(rect.getY() + static_cast<float>(ti) * laneH).withHeight(laneH);
                        
                        g.setColour(isActive ? juce::Colour(0x4000e5ff) : juce::Colour(0x20152028));
                        g.fillRect(laneRect);
                        g.setColour(isActive ? juce::Colour(0xff00e5ff) : juce::Colours::grey.withAlpha(0.4f));
                        g.drawRect(laneRect, 1.0f);
                        
                        juce::String laneText = "Take " + juce::String(ti + 1) + (tk.label.empty() ? "" : ": " + juce::String(tk.label));
                        if (isActive) laneText += " (Active)";
                        g.setColour(isActive ? juce::Colours::white : juce::Colours::lightgrey);
                        g.drawText(laneText, laneRect.reduced(4.0f, 1.0f), juce::Justification::centredLeft, true);
                    }
                } else {
                    g.drawText(r.takes.empty() ? nameText + " - Arm, Cycle, Record a pass" : nameText, rect.reduced(3.0f).withTrimmedRight(r.isGenerated ? 20.0f : 0.0f), juce::Justification::centredLeft, true);
                }

                if (!mAutomationMode) {
                    drawAudioRegionEditHandles(g, r, rx, rw, yPos, track.rowHeight);
                }
            }
        }
    }

    // F68: the lane is drawn by the same code for a track row and the master row.
    if (mAutomationMode && !masterLaneSelected())
        paintAutomationLane(g, track.automationLanes, yPos, track.volumeDb, track.pan, track.id);

    drawDragPreview(g, track, yPos, timelineStartX, maxWidth);
}

// Fade wedges draw unconditionally (a fade set via MCP must stay visible even
// when the region is too narrow for the handle itself to be grabbable).
void MainComponent::drawFadeWedges(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom) {
    if (r.fadeInBeats > 0.0) {
        float fadeInW = std::min(mTimelineTransform.getWidthForBeats(r.fadeInBeats), rw);
        juce::Path wedge;
        wedge.startNewSubPath(rx, rectY);
        wedge.lineTo(rx + fadeInW, rectY);
        wedge.lineTo(rx, rectBottom);
        wedge.closeSubPath();
        g.setColour(juce::Colours::black.withAlpha(0.45f));
        g.fillPath(wedge);
    }
    if (r.fadeOutBeats > 0.0) {
        float fadeOutW = std::min(mTimelineTransform.getWidthForBeats(r.fadeOutBeats), rw);
        juce::Path wedge;
        wedge.startNewSubPath(rx + rw, rectY);
        wedge.lineTo(rx + rw - fadeOutW, rectY);
        wedge.lineTo(rx + rw, rectBottom);
        wedge.closeSubPath();
        g.setColour(juce::Colours::black.withAlpha(0.45f));
        g.fillPath(wedge);
    }
}

void MainComponent::drawGainLine(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom) {
    g.setColour(juce::Colours::white.withAlpha(0.8f));
    g.fillEllipse(rx + 2.0f, rectY + 2.0f, 6.0f, 6.0f);
    g.fillEllipse(rx + rw - 8.0f, rectY + 2.0f, 6.0f, 6.0f);
    float gainY = rectBottom - (std::clamp(r.gain, 0.0f, 2.0f) / 2.0f) * (rectBottom - rectY);
    g.setColour(juce::Colour(0xfffff176).withAlpha(0.85f));
    g.drawHorizontalLine(static_cast<int>(gainY), rx + 10.0f, rx + rw - 10.0f);
}

void MainComponent::drawLoopHandle(juce::Graphics& g, const Region& r, float rx, float rw, float rectY, float rectBottom) {
    if (r.loopEnabled && r.loopLengthBeats > 0.05) {
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        for (double b = r.loopLengthBeats; b < r.lengthBeats; b += r.loopLengthBeats) {
            float tickX = rx + mTimelineTransform.getWidthForBeats(b);
            g.drawVerticalLine(static_cast<int>(tickX), rectY, rectBottom);
        }
    }
    g.setColour(r.loopEnabled ? juce::Colour(0xff69f0ae) : juce::Colours::white.withAlpha(0.5f));
    g.fillRect(rx + rw - 9.0f, rectBottom - 9.0f, 8.0f, 8.0f);
}

// Orchestrates the region-editing-depth overlays: fade wedges always, gain
// line and loop handle only once the region is wide enough to grab (matches
// the hit-test threshold in startRegionEditHandleDrag).
void MainComponent::drawAudioRegionEditHandles(juce::Graphics& g, const Region& r, float rx, float rw, float yPos, float rowHeight) {
    float rectY = yPos + 4.0f;
    float rectBottom = rectY + rowHeight - 13.0f;
    if (r.type == RegionType::Audio) {
        drawFadeWedges(g, r, rx, rw, rectY, rectBottom);
    }
    if (rw < 40.0f) return;
    if (r.type == RegionType::Audio) {
        drawGainLine(g, r, rx, rw, rectY, rectBottom);
    }
    drawLoopHandle(g, r, rx, rw, rectY, rectBottom);
}

void MainComponent::drawDragPreview(juce::Graphics& g, const Track& track, float yPos, float timelineStartX, float maxWidth) {
    if (mShowDragPreview && track.id == mPreviewTrackId) {
        float prx = mTimelineTransform.getXForBeat(mPreviewStartBeat);
        float prw = mTimelineTransform.getWidthForBeats(mPreviewLengthBeats);
        if (prx + prw > timelineStartX && prx < timelineStartX + maxWidth) {
            float pdrawX = std::max(prx, timelineStartX);
            float pdrawW = prw;
            if (prx < timelineStartX) pdrawW -= (timelineStartX - prx);
            if (pdrawX + pdrawW > timelineStartX + maxWidth) pdrawW = timelineStartX + maxWidth - pdrawX;
            if (pdrawW > 0.0f) {
                g.setColour(mPreviewType == RegionType::Audio ? juce::Colour(0xff00e5ff).withAlpha(0.4f) : juce::Colour(0xffb388ff).withAlpha(0.4f));
                juce::Rectangle<float> prect(pdrawX, yPos + 4.0f, pdrawW, track.rowHeight - 13.0f);
                g.fillRoundedRectangle(prect, 3.0f);
                g.setColour(juce::Colours::white.withAlpha(0.6f));
                g.drawRoundedRectangle(prect, 3.0f, 1.5f);
            }
        }
    }
}

std::map<std::string, juce::Component*> MainComponent::collectPublishedControlComponents() {
    std::map<std::string, juce::Component*> controls;
    auto isLocalVisible = [this](const juce::Component& comp) {
        if (!comp.isVisible()) return false;
        for (auto* p = comp.getParentComponent(); p != nullptr && p != this; p = p->getParentComponent()) {
            if (!p->isVisible()) return false;
        }
        return true;
    };
    auto addControl = [&](const std::string& key, const juce::Component& c) {
        if (isLocalVisible(c)) controls[key] = const_cast<juce::Component*>(&c);
    };

    addControl("play_btn", mPlayButton);
    addControl("stop_btn", mStopButton);
    addControl("record_btn", mRecordButton);
    addControl("punch_btn", mPunchButton);
    addControl("metronome_btn", mMetronomeButton);
    addControl("count_in_btn", mCountInButton);
    addControl("scissors_btn", mScissorsButton);
    addControl("automation_btn", mAutomationButton);
    addControl("automation_param_combo", mAutomationParamCombo);
    addControl("snap_combo", mSnapCombo);
    addControl("sound_controls_btn", mSoundControlsButton);   // F67: opens patch controls + arpeggiator
    addControl("rig_btn", mRigButton);                        // F70: opens the guitar/bass rig window
    addControl("loop_browser_btn", mLoopBrowserButton);
    if (mLoopBrowserVisible && mLoopBrowserPanel) {
        addControl("loop_browser_panel", *mLoopBrowserPanel);
    }
    addControl("undo_btn", mUndoButton);
    addControl("redo_btn", mRedoButton);
    addControl("mixer_toggle_btn", mMixerToggleButton);
    addControl("tempo_slider", mTempoSlider);
    addControl("volume_slider", mVolumeSlider);
    addControl("master_gain", mMasterVolumeSlider);
    addControl("master_mute", mMasterMuteButton);
    if (auto* collaboration = dynamic_cast<CollaborationPanel*>(mCollaborationPanel.getComponent())) {
        addControl("collaboration_options", collaboration->optionsCombo());
        addControl("collaboration_refresh", collaboration->refreshButton());
        addControl("collaboration_prepare", collaboration->prepareButton());
        addControl("collaboration_original", collaboration->originalButton());
        addControl("collaboration_candidate", collaboration->candidateButton());
        addControl("collaboration_stop", collaboration->stopButton());
        addControl("collaboration_keep", collaboration->keepButton());
        addControl("collaboration_reject", collaboration->rejectButton());
        addControl("collaboration_concern", collaboration->concernEditor());
        addControl("collaboration_remember", collaboration->rememberButton());
        addControl("collaboration_archive_concern", collaboration->archiveButton());
        addControl("collaboration_history", collaboration->historyButton());
        addControl("collaboration_export_history", collaboration->exportHistoryButton());
        addControl("collaboration_defer", collaboration->deferButton());
    }
    if (auto* explore = dynamic_cast<ExploreOptionsPanel*>(mExplorePanel.getComponent())) {
        addControl("explore_family", explore->familyCombo());
        addControl("explore_choice_1", explore->choice(0));
        addControl("explore_choice_2", explore->choice(1));
        addControl("explore_find", explore->findButton());
        addControl("explore_options", explore->optionCombo());
        addControl("explore_send", explore->sendButton());
    }
    if (mMasterInsertList)
        addControl("master_insert_chain", *mMasterInsertList);
    for (const auto& header : mTrackHeaders) {
        if (!header) continue;
        const auto prefix = "track." + header->trackId() + ".";
        addControl(prefix + "mute", header->mMuteChipForTest());
        addControl(prefix + "solo", header->mSoloChipForTest());
        addControl(prefix + "gain", header->mFaderForTest());
    }
    return controls;
}

std::map<std::string, std::vector<float>> MainComponent::collectGeometries() {
    std::map<std::string, std::vector<float>> geom;
    for (const auto& [key, component] : collectPublishedControlComponents()) {
        const auto b = component->getBounds();
        geom[key] = {static_cast<float>(b.getX()), static_cast<float>(b.getY()),
                     static_cast<float>(b.getWidth()), static_cast<float>(b.getHeight())};
    }
    
    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxWidth = arrangeRightX() - timelineStartX;
    for (const auto& section : mProject.sections) {
        const float left = std::max(mTimelineTransform.getXForBeat(section.startBeat), timelineStartX);
        const float right = std::min(mTimelineTransform.getXForBeat(section.startBeat + section.lengthBeats), arrangeRightX());
        if (right > left) geom[section.id] = {left, getTopBarHeight() + 33.0f,
                                             right - left, kSectionLaneHeight - 6.0f};
    }
    
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        const auto& track = mProject.tracks[i];
        float yPos = yPosForTrackIndex(static_cast<int>(i));

        // Per-track lane rect now spans the arrange band (the header moved to
        // the left-column tile viewport, M2.5 Task 3), derived from the shared
        // arrange origins instead of the old 160/270 header-inclusive literals.
        geom[track.id] = { arrangeLeftX(), yPos, arrangeRightX() - arrangeLeftX(), track.rowHeight - 5.0f };
        
        for (const auto& r : track.regions) {
            float rx = mTimelineTransform.getXForBeat(r.startBeat);
            float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
            
            if (rx + rw > timelineStartX && rx < timelineStartX + maxWidth) {
                float drawX = std::max(rx, timelineStartX);
                float drawW = rw;
                if (rx < timelineStartX) {
                    drawW -= (timelineStartX - rx);
                }
                if (drawX + drawW > timelineStartX + maxWidth) {
                    drawW = timelineStartX + maxWidth - drawX;
                }
                if (drawW > 0.0f) {
                    geom[r.id] = { drawX, yPos + 4.0f, drawW, track.rowHeight - 13.0f };
                }
            }
        }

        if (mAutomationMode && !masterLaneSelected()) {
            std::string activeParamId = getActiveAutomationParamId();
            for (const auto& lane : track.automationLanes) {
                if (lane.parameterId == activeParamId) {
                    for (const auto& pt : lane.points) {
                        float px = mTimelineTransform.getXForBeat(pt.beat);
                        float py = getYForValue(pt.value, yPos, activeParamId);
                        if (px >= timelineStartX && px <= arrangeRightX()) {
                            geom[pt.id] = { px - 4.0f, py - 4.0f, 8.0f, 8.0f };
                        }
                    }
                }
            }
        }
    }
    
    return geom;
}

void MainComponent::dispatchHarnessClick(juce::Component& target) {
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto centre = target.getLocalBounds().getCentre().toFloat();
    const auto now = juce::Time::getCurrentTime();
    juce::MouseEvent down(source, centre, juce::ModifierKeys::leftButtonModifier,
        1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &target, &target, now, centre, now, 1, false);
    target.mouseDown(down);
    juce::MouseEvent up(source, centre, juce::ModifierKeys::noModifiers,
        1.0f, 0.0f, 0.0f, 0.0f, 0.0f, &target, &target, now, centre, now, 1, false);
    target.mouseUp(up);
}

void MainComponent::dispatchHarnessDrag(juce::Component& target,
                                        juce::Point<float> fromFraction,
                                        juce::Point<float> toFraction) {
    const auto bounds = target.getLocalBounds().toFloat();
    const auto point = [bounds](juce::Point<float> f) {
        return juce::Point<float>(bounds.getWidth() * juce::jlimit(0.0f, 1.0f, f.x),
                                  bounds.getHeight() * juce::jlimit(0.0f, 1.0f, f.y));
    };
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto start = point(fromFraction), finish = point(toFraction);
    const auto now = juce::Time::getCurrentTime();
    juce::MouseEvent down(source, start, juce::ModifierKeys::leftButtonModifier,
        1.0f, 0, 0, 0, 0, &target, &target, now, start, now, 1, false);
    target.mouseDown(down);
    juce::MouseEvent drag(source, finish, juce::ModifierKeys::leftButtonModifier,
        1.0f, 0, 0, 0, 0, &target, &target, now, start, now, 1, true);
    target.mouseDrag(drag);
    juce::MouseEvent up(source, finish, juce::ModifierKeys::noModifiers,
        1.0f, 0, 0, 0, 0, &target, &target, now, start, now, 1, true);
    target.mouseUp(up);
}

ControlPressResult MainComponent::resolveHarnessControl(
    const std::string& controlKey, juce::Component*& target, bool explicitlyRequested) {
    target = nullptr;
    if (!gIsHeadlessTesting && !explicitlyRequested)
        return {ControlPressStatus::refused, controlKey, "control harness was not explicitly requested"};
    const auto controls = collectPublishedControlComponents();
    const auto found = controls.find(controlKey);
    if (found == controls.end())
        return {ControlPressStatus::unreachable, controlKey, "unreachable by name: " + controlKey};
    target = found->second;
    if (!target->isEnabled() || target->getBounds().isEmpty()) {
        target = nullptr;
        return {ControlPressStatus::disabled, controlKey, "control is disabled or has no on-screen bounds: " + controlKey};
    }
    return {ControlPressStatus::passed, controlKey, {}};
}

ControlPressResult MainComponent::pressControlByName(
    const std::string& controlKey, const std::function<bool()>& expectedEffect,
    bool explicitlyRequested) {
    juce::Component* target = nullptr;
    auto result = resolveHarnessControl(controlKey, target, explicitlyRequested);
    if (target == nullptr) return result;
    dispatchHarnessClick(*target);
    if (!expectedEffect || !expectedEffect())
        return {ControlPressStatus::noEffect, controlKey, "control pressed, but had no effect: " + controlKey};
    return {ControlPressStatus::passed, controlKey, "control pressed and expected effect observed: " + controlKey};
}

ControlPressResult MainComponent::dragControlByName(
    const std::string& controlKey, juce::Point<float> fromFraction,
    juce::Point<float> toFraction, const std::function<bool()>& expectedEffect,
    bool explicitlyRequested) {
    juce::Component* target = nullptr;
    auto result = resolveHarnessControl(controlKey, target, explicitlyRequested);
    if (target == nullptr) return result;
    dispatchHarnessDrag(*target, fromFraction, toFraction);
    if (!expectedEffect || !expectedEffect())
        return {ControlPressStatus::noEffect, controlKey, "control dragged, but had no effect: " + controlKey};
    return {ControlPressStatus::passed, controlKey, "control dragged and expected effect observed: " + controlKey};
}

ControlPressResult MainComponent::dragSliderToValueByName(
    const std::string& controlKey, double targetValue,
    const std::function<bool()>& expectedEffect, bool explicitlyRequested) {
    juce::Component* target = nullptr;
    auto result = resolveHarnessControl(controlKey, target, explicitlyRequested);
    if (target == nullptr) return result;
    auto* slider = dynamic_cast<juce::Slider*>(target);
    if (slider == nullptr)
        return {ControlPressStatus::unreachable, controlKey, "named control is not a slider: " + controlKey};
    if (slider->getSliderStyle() == juce::Slider::RotaryHorizontalVerticalDrag) {
        // A drag-anywhere control (the tempo on the LCD digits) has no "position of a
        // value": moving right by getMouseDragSensitivity() pixels sweeps the whole
        // range. Drag from the centre by exactly the distance the target needs, which
        // may reach past the control's own bounds, as a real drag does.
        const double proportion = slider->valueToProportionOfLength(targetValue)
                                - slider->valueToProportionOfLength(slider->getValue());
        const auto start = slider->getLocalBounds().getCentre().toFloat();
        const auto finish = start.translated(static_cast<float>(proportion * slider->getMouseDragSensitivity()), 0.0f);
        const auto source = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        slider->mouseDown({source, start, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0,
                           slider, slider, now, start, now, 1, false});
        slider->mouseDrag({source, finish, juce::ModifierKeys::leftButtonModifier, 1.0f, 0, 0, 0, 0,
                           slider, slider, now, start, now, 1, true});
        slider->mouseUp({source, finish, juce::ModifierKeys::noModifiers, 1.0f, 0, 0, 0, 0,
                         slider, slider, now, start, now, 1, true});
        if (!expectedEffect || !expectedEffect())
            return {ControlPressStatus::noEffect, controlKey, "slider state changed, but had no effect: " + controlKey};
        return {ControlPressStatus::passed, controlKey, "slider reached its expected value: " + controlKey};
    }
    const auto pointFor = [slider](double value) {
        const bool vertical = slider->getSliderStyle() == juce::Slider::LinearVertical
                           || slider->getSliderStyle() == juce::Slider::LinearBarVertical;
        const float length = static_cast<float>(vertical ? slider->getHeight() : slider->getWidth());
        const float p = length > 0.0f ? slider->getPositionOfValue(value) / length : 0.5f;
        return vertical ? juce::Point<float>{0.5f, p} : juce::Point<float>{p, 0.5f};
    };
    dispatchHarnessDrag(*slider, pointFor(slider->getValue()), pointFor(targetValue));
    if (!expectedEffect || !expectedEffect())
        return {ControlPressStatus::noEffect, controlKey, "slider state changed, but had no effect: " + controlKey};
    return {ControlPressStatus::passed, controlKey, "slider reached its expected value: " + controlKey};
}

ControlPressResult MainComponent::sendKeyToControlByName(
    const std::string& controlKey, const juce::KeyPress& key,
    const std::function<bool()>& expectedEffect, bool explicitlyRequested) {
    juce::Component* target = nullptr;
    auto result = resolveHarnessControl(controlKey, target, explicitlyRequested);
    if (target == nullptr) return result;
    const bool handled = target->keyPressed(key);
    if (!handled || !expectedEffect || !expectedEffect())
        return {ControlPressStatus::noEffect, controlKey, "keystroke had no effect: " + controlKey};
    return {ControlPressStatus::passed, controlKey, "keystroke produced the expected effect: " + controlKey};
}

bool MainComponent::menuContainsCommandWithLabel(int commandId, const juce::String& label) const {
    if (!mMenuBarModel) return false;
    for (int menuIndex = 0; menuIndex < mMenuBarModel->getMenuBarNames().size(); ++menuIndex) {
        auto menu = mMenuBarModel->getMenuForIndex(menuIndex, {});
        juce::PopupMenu::MenuItemIterator item(menu, true);
        while (item.next())
            if (item.getItem().itemID == commandId && item.getItem().text == label && item.getItem().isEnabled)
                return true;
    }
    return false;
}

ControlPressResult MainComponent::selectMenuItemByCommand(
    int commandId, const juce::String& label,
    const std::function<bool()>& expectedEffect, bool explicitlyRequested) {
    const std::string key = label.toStdString() + "#" + std::to_string(commandId);
    if (!gIsHeadlessTesting && !explicitlyRequested)
        return {ControlPressStatus::refused, key, "control harness was not explicitly requested"};
    if (!menuContainsCommandWithLabel(commandId, label))
        return {ControlPressStatus::unreachable, key, "menu command id and label are not both reachable: " + key};
    mMenuBarModel->menuItemSelected(commandId, 0);
    if (!expectedEffect || !expectedEffect())
        return {ControlPressStatus::noEffect, key, "menu command was selected, but its callback had no effect: " + key};
    return {ControlPressStatus::passed, key, "menu command produced the expected effect: " + key};
}

namespace {
std::string levelText(const AudioMeasurements& measurement)
{
    std::ostringstream out;
    out << "Peak: " << measurement.peakDbFS << " dBFS; RMS: " << measurement.rmsDbFS
        << " dBFS; Status: " << (measurement.silent ? "Silent" : "Audible");
    return out.str();
}

ControlHarnessReportEntry audibleEntry(const std::string& name, const std::string& interaction,
                                       const ControlAudibleResult& result,
                                       const ControlAudibleExpectation& expected)
{
    return {name, interaction, levelText(result.before), levelText(result.after),
            expected.describe(), true, result.passed, result.failure};
}

ControlHarnessReportEntry observableEntry(const std::string& name, const std::string& interaction,
                                          const std::string& before, const std::string& after,
                                          const std::string& expected, const ControlPressResult& result)
{
    return {name, interaction, before, after, expected, false,
            result.status == ControlPressStatus::passed, result.detail};
}
}

ControlHarnessReport MainComponent::exerciseControl(const std::string& key, bool explicitRequest)
{
    if (key == "master_gain") return exerciseMasterGain(explicitRequest);
    if (key.ends_with(".mute")) return exerciseTrackMute(key, explicitRequest);
    if (key.ends_with(".gain")) return exerciseTrackGain(key, explicitRequest);
    if (key == "tempo_slider") return exerciseTempo(explicitRequest);
    if (key.ends_with(".solo")) return exerciseTrackSolo(key, explicitRequest);
    if (key == "master_insert_chain") return exerciseMasterInsertChain();
    if (key == "punch_btn") return exercisePunch(explicitRequest);
    return exerciseSimpleControl(key, explicitRequest);
}

ControlHarnessReport MainComponent::exerciseMasterGain(bool explicitRequest)
{
    const float before = mProject.masterVolumeDb;
    const float target = before >= -54.0f ? before - 6.0f : before + 6.0f;
    const auto expected = ControlAudibleExpectation::peakDeltaDb(target - before, 0.25f);
    const auto result = ControlHarness::measureActMeasure(mProject, {0.0, 4.0, 44100}, [&] {
        return dragSliderToValueByName("master_gain", target,
            [&] { return std::abs(mProject.masterVolumeDb - target) < 0.11f; }, explicitRequest);
    }, expected);
    dragSliderToValueByName("master_gain", before,
        [&] { return std::abs(mProject.masterVolumeDb - before) < 0.11f; }, explicitRequest);
    return ControlHarness::makeReport({audibleEntry(
        "Master gain", "Dragged master gain by 6 dB", result, expected)});
}

ControlHarnessReport MainComponent::exerciseTrackMute(const std::string& key, bool explicitRequest)
{
    auto* track = findTrack(mProject, key.substr(6, key.size() - 11));
    const bool original = track && track->isMuted;
    if (original) pressControlByName(key, [&] { return !track->isMuted; }, explicitRequest);
    const auto expected = ControlAudibleExpectation::silent();
    const auto result = ControlHarness::measureActMeasure(
        mProject, {0.0, 4.0, 44100, track ? track->id : ""},
        [&] { return pressControlByName(key, [&] { return track && track->isMuted; }, explicitRequest); },
        expected);
    if (track && track->isMuted != original)
        pressControlByName(key, [&] { return track->isMuted == original; }, explicitRequest);
    return ControlHarness::makeReport({audibleEntry(
        "Track mute", "Clicked the track mute chip", result, expected)});
}

ControlHarnessReport MainComponent::exerciseTrackGain(const std::string& key, bool explicitRequest)
{
    auto* track = findTrack(mProject, key.substr(6, key.size() - 11));
    const float before = track ? track->volumeDb : 0.0f;
    const float target = before >= -54.0f ? before - 6.0f : before + 6.0f;
    const auto expected = ControlAudibleExpectation::peakDeltaDb(target - before, 0.25f);
    const auto result = ControlHarness::measureActMeasure(
        mProject, {0.0, 4.0, 44100, track ? track->id : ""}, [&] {
            return dragSliderToValueByName(key, target,
                [&] { return track && std::abs(track->volumeDb - target) < 0.11f; }, explicitRequest);
        }, expected);
    dragSliderToValueByName(key, before,
        [&] { return track && std::abs(track->volumeDb - before) < 0.11f; }, explicitRequest);
    return ControlHarness::makeReport({audibleEntry(
        "Mixer fader", "Dragged the track fader by 6 dB", result, expected)});
}

ControlHarnessReport MainComponent::exerciseTempo(bool explicitRequest)
{
    const double before = mProject.bpm;
    const double target = juce::jlimit(20.0, 300.0, before * 0.75);
    const auto expected = ControlAudibleExpectation::durationRatio(
        static_cast<float>(before / target), 0.02f);
    const auto result = ControlHarness::measureActMeasure(mProject, {0.0, 16.0, 44100}, [&] {
        return dragSliderToValueByName("tempo_slider", target,
            [&] { return std::abs(mProject.bpm - target) < 0.11; }, explicitRequest);
    }, expected);
    dragSliderToValueByName("tempo_slider", before,
        [&] { return std::abs(mProject.bpm - before) < 0.11; }, explicitRequest);
    const auto action = "Dragged tempo from " + std::to_string(before)
        + " to " + std::to_string(target) + " BPM";
    return ControlHarness::makeReport({audibleEntry("Tempo", action, result, expected)});
}

ControlHarnessReport MainComponent::exerciseTrackSolo(const std::string& key, bool explicitRequest)
{
    auto* track = findTrack(mProject, key.substr(6, key.size() - 11));
    const bool before = track && track->isSoloed;
    const auto result = pressControlByName(
        key, [&] { return track && track->isSoloed != before; }, explicitRequest);
    const auto after = track && track->isSoloed;
    if (after != before)
        pressControlByName(key, [&] { return track->isSoloed == before; }, explicitRequest);
    return ControlHarness::makeReport({observableEntry(
        "Track solo", "Clicked the track solo chip", before ? "Solo on" : "Solo off",
        after ? "Solo on" : "Solo off", "The named track changes solo state", result)});
}

ControlHarnessReport MainComponent::exerciseMasterInsertChain()
{
    const bool reachable = collectGeometries().contains("master_insert_chain");
    ControlPressResult result{reachable ? ControlPressStatus::passed : ControlPressStatus::unreachable,
        "master_insert_chain", reachable ? "master insert chain is published and visible"
                                         : "unreachable by name: master_insert_chain"};
    return ControlHarness::makeReport({observableEntry(
        "Master insert chain", "Resolved its published on-screen bounds",
        reachable ? "Visible" : "Missing", reachable ? "Visible" : "Missing",
        "The container is reachable; its modal choices remain an honest limit", result)});
}

ControlHarnessReport MainComponent::exercisePunch(bool explicitRequest)
{
    const bool before = mProject.punchEnabled;
    const auto result = selectMenuItemByCommand(
        AppMenuBarModel::kPlaybackTogglePunch, "Toggle Punch In/Out",
        [&] { return mProject.punchEnabled != before; }, explicitRequest);
    const bool after = mProject.punchEnabled;
    if (after != before)
        selectMenuItemByCommand(AppMenuBarModel::kPlaybackTogglePunch, "Toggle Punch In/Out",
            [&] { return mProject.punchEnabled == before; }, explicitRequest);
    return ControlHarness::makeReport({observableEntry(
        "Punch", "Selected Toggle Punch In/Out from Playback", before ? "Punch on" : "Punch off",
        after ? "Punch on" : "Punch off", "Punch changes through its real menu command", result)});
}

ControlHarnessReport MainComponent::exerciseSimpleControl(const std::string& controlKey, bool explicitlyRequested)
{
    std::vector<ControlHarnessReportEntry> rows;
    const auto before = collectGeometries().contains(controlKey);
    const bool metronomeBefore = mProject.metronomeEnabled;
    const bool automationBefore = mAutomationMode;
    bool observed = false;
    const auto result = pressControlByName(controlKey, [&] {
        if (controlKey == "play_btn") observed = mEngine.isPlaying();
        else if (controlKey == "metronome_btn") observed = mProject.metronomeEnabled != metronomeBefore;
        else if (controlKey == "automation_btn") observed = mAutomationMode != automationBefore;
        else observed = collectGeometries().contains(controlKey);
        return observed;
    }, explicitlyRequested);
    rows.push_back(observableEntry(controlKey, "Clicked the named control",
        before ? "Reachable" : "Unreachable", observed ? "Changed" : "Unchanged",
        "The stated non-audio observable changes", result));
    if (result.status == ControlPressStatus::passed) {
        if (controlKey == "play_btn")
            pressControlByName("stop_btn", [&] { return !mEngine.isPlaying(); }, explicitlyRequested);
        else if (controlKey == "metronome_btn")
            pressControlByName(controlKey, [&] { return mProject.metronomeEnabled == metronomeBefore; }, explicitlyRequested);
        else if (controlKey == "automation_btn")
            pressControlByName(controlKey, [&] { return mAutomationMode == automationBefore; }, explicitlyRequested);
    }
    return ControlHarness::makeReport(std::move(rows));
}

ControlHarnessReport MainComponent::runControlHarness(bool explicitlyRequested)
{
    if (!gIsHeadlessTesting) {
        // F51 s2: the checks press real controls, so they run in a separate
        // Tocco process on its own test song (ControlCheckProcess.h). This
        // window's song is never passed to it and cannot be changed by it.
        juce::Component::SafePointer<MainComponent> safeThis(this);
        RunControlHarnessCommand command([safeThis](const ControlHarnessReport& finished) {
            if (auto* self = safeThis.getComponent()) {
                self->mStatusBar.setStatus("Check My Controls: " + finished.headline(),
                    finished.passed() ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
                self->showControlHarnessReport();
            }
        });
        return command.execute();
    }
    std::vector<ControlHarnessReportEntry> rows;
    auto append = [&](const std::string& key) {
        auto one = exerciseControl(key, explicitlyRequested);
        rows.insert(rows.end(), one.entries.begin(), one.entries.end());
    };
    const bool mixerWasVisible = mMixerPanel && mMixerPanel->isVisible();
    if (!mixerWasVisible)
        pressControlByName("mixer_toggle_btn", [&] { return mMixerPanel && mMixerPanel->isVisible(); }, explicitlyRequested);
    append("play_btn");
    append("master_gain");
    if (!mProject.tracks.empty()) {
        const auto prefix = "track." + mProject.tracks.front().id;
        append(prefix + ".mute");
        append(prefix + ".solo");
        append(prefix + ".gain");
    }
    append("tempo_slider");
    append("punch_btn");
    append("metronome_btn");
    append("master_insert_chain");
    append("automation_btn");
    if (!mixerWasVisible && mMixerPanel && mMixerPanel->isVisible())
        pressControlByName("mixer_toggle_btn", [&] { return !mMixerPanel->isVisible(); }, explicitlyRequested);
    auto report = ControlHarness::makeReport(std::move(rows));
    ControlHarness::storeReport(report);
    return report;
}

void MainComponent::showControlHarnessReport()
{
    ShowHarnessReportCommand command;
    auto report = command.execute();
    if (report.catalogueKnown == 0 && gIsHeadlessTesting) {
        report = runControlHarness(true);
    } else if (report.catalogueKnown == 0) {
        // Opening the report must not quietly start a check.
        report = ControlHarness::makeReport({{"Check My Controls", "Not run yet", "", "",
            "Choose Options > Check My Controls to run it", false, false, "No check has run in this session.",
            ControlEvidenceDisposition::PendingManual}});
    }
    auto editor = std::make_unique<juce::TextEditor>();
    const Finish& finish = MetalLookAndFeel::activeFinish(*this);
    editor->setMultiLine(true);
    editor->setReadOnly(true);
    editor->setFont(juce::Font(16.0f));
    editor->setScrollbarsShown(true);
    editor->setColour(juce::TextEditor::backgroundColourId, finish.b);
    editor->setColour(juce::TextEditor::textColourId, finish.ink);
    editor->setColour(juce::TextEditor::outlineColourId, finish.line);
    editor->setText(juce::String(report.plainText()), false);
    editor->setSize(860, 640);
    juce::DialogWindow::LaunchOptions options;
    // Pending rows (a file picker only a person can use) are not failures, so
    // the title follows what was actually checked.
    options.dialogTitle = report.exercised() == 0 ? "Control Report"
        : report.failed == 0 ? "Control Report - All checks passed" : "Control Report - Something failed";
    options.content.set(editor.release(), true);
    options.componentToCentreAround = this;
    options.dialogBackgroundColour = finish.b;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::buttonClicked(juce::Button* button) {
    if (button == &mMasterMuteButton) {
        bool nextMute = mMasterMuteButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetMasterMuteCommand>(mEngine, nextMute), mProject);
    } else if (button == &mMasterDimButton) {
        bool nextDim = mMasterDimButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetMasterDimCommand>(mEngine, nextDim), mProject);
    } else if (button == &mMasterMonoButton) {
        bool nextMono = mMasterMonoButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetMonitorMonoCommand>(mEngine, nextMono), mProject);
    } else if (button == &mMasterResetClipButton) {
        mUndoStack.executeDirect(std::make_unique<ResetMasterClipCommand>(mEngine), mProject);
    } else if (button == &mReferenceLoadButton) {
        triggerLoadReferenceSongDialog();
    } else if (button == &mReferenceActiveButton) {
        bool nextActive = mReferenceActiveButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetReferenceTrackActiveCommand>(mEngine, nextActive), mProject);
        // SAY WHICH ONE YOU ARE HEARING. Sowily, having got A/B working: "I don't
        // intuitively know what I am accomplishing. It's not clear anything has
        // happened." Two takes of the same song sound alike enough that a toggle
        // with no label leaves you unsure whether you pressed it. The lit button
        // is not enough -- it says which way the switch is, not what is coming
        // out of the speakers.
        if (nextActive) {
            juce::String name = juce::File(juce::String(mProject.referenceTrackPath)).getFileNameWithoutExtension();
            if (name.isEmpty()) name = "the reference";
            mFlashMessage = "Now hearing: THE REFERENCE (" + name + ")";
        } else {
            mFlashMessage = "Now hearing: YOUR MIX";
        }
        mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
        mFlashMessageTicks = 40;
    } else if (button == &mReferenceMatchButton) {
        // F33c s3: through the feedback door, so the match says the number it
        // applied and a refusal says why. Pressing this used to produce no
        // visible change of any kind, whether it worked or not.
        executeCommandWithGUIFeedback(std::make_unique<MatchReferenceLoudnessCommand>(mEngine, 0.0, 16.0));
    } else if (button == &mPlayButton) {
        // R30 s2: no panel is reached into here. Starting the song ends any audition inside
        // AudioEngine::setPlaying, the one door the agent's play tool goes through as well.
        bool wasRecording = mEngine.isRecording();
        mUndoStack.executeDirect(std::make_unique<TransportPlayCommand>(mEngine), mProject);
        if (wasRecording) {
            mEngine.setRecording(false);
            stopRecordingAndCommit();
        }
    } else if (button == &mStopButton) {
        // F51: Stop means silence. R30 s2: TransportStopCommand -> setPlaying(false) ends every
        // audition (loop, voice, version, comparison), so nothing here needs to know which panel.
        bool wasRecording = mEngine.isRecording();
        mUndoStack.executeDirect(std::make_unique<TransportStopCommand>(mEngine), mProject);
        if (wasRecording) {
            mEngine.setRecording(false);
            stopRecordingAndCommit();
        }
    } else if (button == &mRecordButton) {
        toggleRecording();
    } else if (button == &mPunchButton) {
        executeCommandWithGUIFeedback(std::make_unique<TogglePunchCommand>(mEngine, !mProject.punchEnabled));
    } else if (button == &mUndoButton) {
        // F33c s3: undo restores a JSON snapshot and runs no command's undo(), so
        // the engine is told here -- one function, shared with the agent's door.
        const auto revision = mUndoStack.getVersion();
        if (undoAndSync(mUndoStack, mProject, mEngine)) {
            getJobQueue().invalidateProjectJobs(mProject.projectId, currentSongSession(),
                "Pending result cancelled because Undo changed revision " + std::to_string(revision));
        }
    } else if (button == &mRedoButton) {
        redoAndSync(mUndoStack, mProject, mEngine);
    } else if (button == &mAddTrackButton) {
        triggerAddTrackCommand();
    } else if (button == &mAddAudioTrackButton) {
        triggerAddAudioTrackCommand();
    } else if (button == &mImportButton) {
        triggerImportFileDialog();
    } else if (button == &mToggleControlsButton) {
        toggleBottomControls();
    } else if (button == &mGenerateButton) {
        auto* client = GuestServiceClient::getActiveInstance();
        if (!client) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon,
                "SVS Guest Error",
                "GuestServiceClient is not instantiated.",
                "OK"
            );
            return;
        }

        if (!client->isGuestAlive()) {
            if (!client->startGuest()) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    "SVS Guest Error",
                    "The guest helper process could not be started.",
                    "OK"
                );
                return;
            }
        }

        showToolbarGenerateDialog();
    } else if (button == &mExportButton) {
        triggerExportCommand();
    } else if (button == &mMetronomeButton) {
        toggleMetronome();
    } else if (button == &mCountInButton) {
        // The ordinary action is a switch. Previously it walked 1 -> 2 -> 4 ->
        // off, so a user trying to disable a one-bar count-in made the rewind
        // longer twice before reaching off. Keep length selection available as
        // a modified action without making it part of the on/off path.
        if (juce::ModifierKeys::getCurrentModifiersRealtime().isShiftDown()) {
            int currentBars = std::max(1, mProject.countInBars);
            int nextBars = !mProject.countInEnabled ? currentBars
                         : currentBars == 1 ? 2
                         : currentBars == 2 ? 4
                                            : 1;
            mUndoStack.executeCommand(std::make_unique<SetCountInBarsCommand>(mEngine, nextBars), mProject);
        } else {
            mUndoStack.executeCommand(
                std::make_unique<SetCountInCommand>(mEngine, !mProject.countInEnabled), mProject);
        }
        updateMetronomeButtonsState();
        mFlashMessage = mProject.countInEnabled
            ? "Count-in ON: " + juce::String(mProject.countInBars)
                + (mProject.countInBars == 1 ? " bar" : " bars")
            : juce::String("Count-in OFF: recording begins at the playhead");
        mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
        mFlashMessageTicks = 50;
    } else if (button == &mAudioSettingsButton) {
        showAudioSettings();
    } else if (button == &mCalibrateButton) {
        mEngine.startLatencyCalibration();
    } else if (button == &mScissorsButton) {
        mScissorsMode = mScissorsButton.getToggleState();
        mScissorsButton.setColour(juce::TextButton::buttonColourId, 
            mScissorsMode ? juce::Colour(0xffef4444).withAlpha(0.6f) : juce::Colour(0xff1f212a));
    } else if (button == &mAutomationButton) {
        toggleAutomationMode(mAutomationButton.getToggleState());
    } else if (button == &mLoopBrowserButton) {
        // Task 6: Loops and Mixer are mutually-exclusive selectors for the ONE
        // docked right column. Clicking Loops shows Loops (hiding Mixer); if
        // Loops is already the column, click again to hide the column entirely.
        if (mLoopBrowserVisible) {
            mLoopBrowserVisible = false;
        } else {
            mLoopBrowserVisible = true;
            mMixerVisible = false;
        }
        mLoopBrowserButton.setColour(juce::TextButton::buttonColourId,
            mLoopBrowserVisible ? juce::Colour(0xff00e5ff).withAlpha(0.6f) : juce::Colour(0xff1f212a));
        resized();
        repaint();
    } else if (button == &mEditRegionButton) {
        if (!mActiveRegionId.empty()) {
            auto [track, region] = findRegion(mProject, mActiveRegionId);
            if (region && region->type == RegionType::Midi) {
                mPianoRollEditor->setRegion(track->id, region->id);
                showPianoRoll(true);
            }
        }
    } else if (button == &mMusicalTypingButton) {
        mMusicalTypingActive = !mMusicalTypingActive;
        mMusicalTypingButton.setColour(juce::TextButton::buttonColourId,
            mMusicalTypingActive ? juce::Colour(0xff00e5ff).withAlpha(0.6f) : juce::Colour(0xff1f212a));
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) {
            mKeyboardComponent->setVisible(mMusicalTypingActive);
            mKeyboardComponent->setOctave(mBaseOctave);
        }
        resized();
        repaint();
    } else if (button == &mHelpButton) {
        showHelpWindow();
    } else {
        handleMixerButtonClicked(button);
    }
}

void MainComponent::triggerAddTrackCommand() {
    mUndoStack.executeCommand(std::make_unique<AddTrackCommand>("", "", TrackType::Midi), mProject);
}

void MainComponent::triggerAddAudioTrackCommand() {
    mUndoStack.executeCommand(std::make_unique<AddTrackCommand>("", "", TrackType::Audio), mProject);
}

void MainComponent::triggerAddDrummerTrackCommand() {
    // R39, Sowily: "it is safe to ask if it unable to determine." A drummer starts in the song's walk, so when the
    // drums cannot say and the song already holds something to walk with, ask first. An empty song is not asked.
    const auto addIt = [this] {
        executeCommandWithGUIFeedback(std::make_unique<AddTrackCommand>("", "", TrackType::Drummer), nullptr);
    };
    const bool songHasParts = std::any_of(mProject.tracks.begin(), mProject.tracks.end(),
                                          [](const Track& t) { return !t.regions.empty(); });
    if (songHasParts && song_feel::effectiveFeel(mProject).feel.empty()) {
        askSongFeel("Before the drummer starts: Tocco could not tell from the drums how this song walks.", addIt);
        return;
    }
    addIt();
}

void MainComponent::askSongFeel(const juce::String& why, std::function<void()> then) {
    const juce::String message = why + "\n\n"
        "Normal: the backbeat lands on beats 2 and 4.\n"
        "Half-time: one big backbeat each bar, on beat 3. It feels half as fast as the tempo.\n\n"
        "This changes no tempo and no notes. You can change it any time in File > Song Feel...";
    juce::AlertWindow::showYesNoCancelBox(juce::AlertWindow::QuestionIcon, "How does this song walk?", message,
        "Normal", "Half-time", "Not sure", this,
        juce::ModalCallbackFunction::create([this, then](int result) {
            // JUCE: 1 = the first button, 2 = the second, 0 = "Not sure" (or the window closed).
            if (result == 1 || result == 2)
                executeCommandWithGUIFeedback(std::make_unique<SetSongFeelCommand>(result == 1 ? song_feel::kNormal : song_feel::kHalfTime), nullptr);
            else if (!mProject.songFeel.empty())   // R39 review: "Not sure" takes back an earlier answer, so the drums decide again
                executeCommandWithGUIFeedback(std::make_unique<SetSongFeelCommand>("not_known"), nullptr);
            if (then) then();
        }));
}

void MainComponent::showSongFeelQuestion() {
    askSongFeel(juce::String::fromUTF8(song_feel::feelLine(mProject).c_str()), nullptr);
}

// F34c s2: `getLastRegionEnd` moved to `state/CommandVocabulary.h`. The punch
// refusals had to ask the same question -- where does this song end -- from
// inside a command, and a second copy here is how two surfaces start
// disagreeing about it (Rule 21). The two callers below are unchanged.

class ExportDialog : public juce::Component {
public:
    ExportDialog(double lastRegionEnd, std::function<void(double, double, int, int, std::string, int)> onExport)
        : mOnExport(onExport), mDefaultEndBeat(lastRegionEnd + 2.0) {
        
        mFormatLabel.setText("Format:", juce::dontSendNotification);
        addAndMakeVisible(mFormatLabel);
        mFormatCombo.addItem("MP3 Audio (.mp3)", 1);
        mFormatCombo.addItem("WAV Audio (.wav)", 2);
        mFormatCombo.addItem("AAC / M4A Audio (.m4a)", 3);
        mFormatCombo.addItem("AIFF Audio (.aiff)", 4);
        // F72: MP3 / AAC are offered only if Windows has their encoder on this computer.
        mFormatCombo.setItemEnabled(1, exportEncoderAvailable("mp3"));
        mFormatCombo.setItemEnabled(3, exportEncoderAvailable("m4a"));
        mFormatCombo.setSelectedId(exportEncoderAvailable("mp3") ? 1 : 2);
        mFormatCombo.onChange = [this]() { updateEnabledStates(); };
        addAndMakeVisible(mFormatCombo);

        mBitrateLabel.setText("Bitrate:", juce::dontSendNotification);
        addAndMakeVisible(mBitrateLabel);
        mBitrateCombo.addItem("128 kbps", 1);
        mBitrateCombo.addItem("192 kbps", 2);
        mBitrateCombo.addItem("256 kbps (Default)", 3);
        mBitrateCombo.addItem("320 kbps (High Quality)", 4);
        mBitrateCombo.setSelectedId(3);
        addAndMakeVisible(mBitrateCombo);

        mRangeLabel.setText("Range:", juce::dontSendNotification);
        addAndMakeVisible(mRangeLabel);
        
        mRangeCombo.addItem("Whole Project", 1);
        mRangeCombo.addItem("Custom Range", 2);
        mRangeCombo.setSelectedId(1);
        mRangeCombo.onChange = [this]() { updateEnabledStates(); };
        addAndMakeVisible(mRangeCombo);
        
        mStartLabel.setText("Start Beat:", juce::dontSendNotification);
        addAndMakeVisible(mStartLabel);
        mStartEditor.setText("0.0");
        addAndMakeVisible(mStartEditor);
        
        mEndLabel.setText("End Beat:", juce::dontSendNotification);
        addAndMakeVisible(mEndLabel);
        if (mDefaultEndBeat < 4.0) mDefaultEndBeat = 8.0;
        mEndEditor.setText(juce::String(mDefaultEndBeat));
        addAndMakeVisible(mEndEditor);
        
        mSampleRateLabel.setText("Sample Rate:", juce::dontSendNotification);
        addAndMakeVisible(mSampleRateLabel);
        mSampleRateCombo.addItem("44.1 kHz", 1);
        mSampleRateCombo.addItem("48.0 kHz", 2);
        mSampleRateCombo.addItem("88.2 kHz", 3);
        mSampleRateCombo.addItem("96.0 kHz", 4);
        mSampleRateCombo.setSelectedId(1);
        addAndMakeVisible(mSampleRateCombo);
        
        mBitDepthLabel.setText("Bit Depth:", juce::dontSendNotification);
        addAndMakeVisible(mBitDepthLabel);
        mBitDepthCombo.addItem("16-bit", 1);
        mBitDepthCombo.addItem("24-bit", 2);
        mBitDepthCombo.addItem("32-bit float", 3);
        mBitDepthCombo.setSelectedId(1);
        addAndMakeVisible(mBitDepthCombo);
        
        mExportButton.setButtonText("Select File & Export");
        mExportButton.onClick = [this]() { triggerExport(); };
        addAndMakeVisible(mExportButton);
        
        mCancelButton.setButtonText("Cancel");
        mCancelButton.onClick = [this]() {
            if (auto* dw = findParentComponentOfClass<juce::DialogWindow>()) {
                dw->exitModalState(0);
            }
        };
        addAndMakeVisible(mCancelButton);
        
        updateEnabledStates();
        setSize(340, 320);
    }
    
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff12131c));
    }
    
    void resized() override {
        auto area = getLocalBounds().reduced(15);
        
        auto rowArea = area.removeFromTop(30);
        mFormatLabel.setBounds(rowArea.removeFromLeft(100));
        mFormatCombo.setBounds(rowArea);

        area.removeFromTop(8);
        rowArea = area.removeFromTop(30);
        mBitrateLabel.setBounds(rowArea.removeFromLeft(100));
        mBitrateCombo.setBounds(rowArea);

        area.removeFromTop(8);
        rowArea = area.removeFromTop(30);
        mRangeLabel.setBounds(rowArea.removeFromLeft(100));
        mRangeCombo.setBounds(rowArea);
        
        area.removeFromTop(8);
        rowArea = area.removeFromTop(30);
        mStartLabel.setBounds(rowArea.removeFromLeft(90));
        mStartEditor.setBounds(rowArea.removeFromLeft(50));
        rowArea.removeFromLeft(15);
        mEndLabel.setBounds(rowArea.removeFromLeft(70));
        mEndEditor.setBounds(rowArea);
        
        area.removeFromTop(8);
        rowArea = area.removeFromTop(30);
        mSampleRateLabel.setBounds(rowArea.removeFromLeft(100));
        mSampleRateCombo.setBounds(rowArea);
        
        area.removeFromTop(8);
        rowArea = area.removeFromTop(30);
        mBitDepthLabel.setBounds(rowArea.removeFromLeft(100));
        mBitDepthCombo.setBounds(rowArea);
        
        area.removeFromTop(15);
        auto buttonRow = area.removeFromTop(30);
        mCancelButton.setBounds(buttonRow.removeFromLeft(100));
        mExportButton.setBounds(buttonRow.removeFromRight(170));
    }
    
private:
    void updateEnabledStates() {
        bool isCustom = (mRangeCombo.getSelectedId() == 2);
        mStartEditor.setEnabled(isCustom);
        mEndEditor.setEnabled(isCustom);
        if (!isCustom) {
            mStartEditor.setText("0.0");
            mEndEditor.setText(juce::String(mDefaultEndBeat));
        }

        // F72: every choice comes from the one format table (engine/ExportFormats.h), so the
        // window never offers something the export would refuse.
        const auto* format = findExportFormat(selectedFormat());
        mBitrateCombo.setEnabled(format->compressed);
        mBitDepthCombo.setEnabled(!format->compressed);
        offerOnly(mSampleRateCombo, {44100, 48000, 88200, 96000}, format->sampleRates, 1);
        offerOnly(mBitrateCombo, {128, 192, 256, 320}, format->bitratesKbps, 2);
        if (!format->compressed) offerOnly(mBitDepthCombo, {16, 24, 32}, format->bitDepths, 1);
    }

    /** Enables item i+1 only when `values[i]` is listed; moves a selection that is not to `fallbackId`. */
    static void offerOnly(juce::ComboBox& box, const std::vector<int>& values, const std::vector<int>& allowed, int fallbackId) {
        for (size_t i = 0; i < values.size(); ++i) box.setItemEnabled(static_cast<int>(i) + 1, listed(allowed, values[i]));
        const int selected = box.getSelectedId();
        if (selected >= 1 && selected <= static_cast<int>(values.size())
            && !listed(allowed, values[static_cast<size_t>(selected - 1)])) box.setSelectedId(fallbackId);
    }

    std::string selectedFormat() const {
        switch (mFormatCombo.getSelectedId()) {
            case 1: return "mp3";
            case 3: return "m4a";
            case 4: return "aiff";
            default: return "wav";
        }
    }
    
    void triggerExport() {
        double start = mStartEditor.getText().getDoubleValue();
        double end = mEndEditor.getText().getDoubleValue();
        // F72: a range that ends before it starts is refused by the export with its reason,
        // not quietly turned into one beat here.
        
        int sr = 44100;
        switch (mSampleRateCombo.getSelectedId()) {
            case 2: sr = 48000; break;
            case 3: sr = 88200; break;
            case 4: sr = 96000; break;
        }
        
        int bd = 16;
        switch (mBitDepthCombo.getSelectedId()) {
            case 2: bd = 24; break;
            case 3: bd = 32; break;
        }

        std::string format = selectedFormat();

        int bitrate = 192;
        switch (mBitrateCombo.getSelectedId()) {
            case 1: bitrate = 128; break;
            case 2: bitrate = 192; break;
            case 3: bitrate = 256; break;
            case 4: bitrate = 320; break;
        }
        
        mOnExport(start, end, sr, bd, format, bitrate);
        
        if (auto* dw = findParentComponentOfClass<juce::DialogWindow>()) {
            dw->exitModalState(1);
        }
    }
    
    juce::Label mFormatLabel, mBitrateLabel, mRangeLabel, mStartLabel, mEndLabel, mSampleRateLabel, mBitDepthLabel;
    juce::ComboBox mFormatCombo, mBitrateCombo, mRangeCombo, mSampleRateCombo, mBitDepthCombo;
    juce::TextEditor mStartEditor, mEndEditor;
    juce::TextButton mExportButton, mCancelButton;
    std::function<void(double, double, int, int, std::string, int)> mOnExport;
    double mDefaultEndBeat;
};

void MainComponent::triggerExportCommand() {
    double lastEnd = getLastRegionEnd(mProject);
    
    auto* dialog = new ExportDialog(lastEnd, [this](double start, double end, int sr, int bd, std::string format, int bitrate) {
        const auto* chosen = findExportFormat(format);
        std::string filePattern = "*" + chosen->extension;
        std::string dialogTitle = "Export " + chosen->description + "...";

        mFileChooser = std::make_unique<juce::FileChooser>(
            dialogTitle,
            juce::File::getSpecialLocation(juce::File::userHomeDirectory),
            juce::String(filePattern)
        );
        mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
            [this, start, end, sr, bd, format, bitrate](const juce::FileChooser& fc) {
                juce::File file = fc.getResult();
                if (file.getFullPathName().isNotEmpty())
                    startExportAudioTo(file, start, end, sr, bd, format, bitrate);
            });
    });
    
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(dialog);
    options.dialogTitle = "Export Settings";
    options.dialogBackgroundColour = juce::Colour(0xff12131c);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

namespace {
/** Queues one export on the shared worker. The song is COPIED into the job, so
    edits made while it waits in line do not change what gets written; a
    failure is put on the status line because the person is not watching the job. */
std::string enqueueExportJob(MainComponent& ui, MetalStatusBar& statusBar, const ProjectState& song,
                             const std::string& type, const std::string& title,
                             std::function<bool(ProjectState&, std::function<bool()>, std::function<void(float)>, std::string&)> run) {
    juce::Component::SafePointer<MainComponent> safeThis(&ui);
    auto* bar = &statusBar;
    return JobQueue::getSharedJobQueue().enqueue(type, title, 5,
        [run, proj = song](std::function<bool()> isCancelled, std::function<void(float)> onProgress,
                           std::string& outError, std::string&) mutable {
            return run(proj, isCancelled, onProgress, outError);
        },
        [safeThis, bar](const Job& job) {
            if (job.status != JobStatus::Failed || safeThis == nullptr) return;
            juce::MessageManager::callAsync([safeThis, bar, err = job.error]() {
                if (safeThis != nullptr) bar->setStatus("ERROR: " + err, MetalStatusBar::Severity::Error);
            });
        });
}
} // namespace

std::string MainComponent::startExportAudioTo(const juce::File& file, double startBeat, double endBeat,
                                              int sampleRate, int bitDepth, const std::string& format, int bitrateKbps) {
    auto cmd = std::make_shared<RenderToFileCommand>(file.getFullPathName().toStdString(), startBeat, endBeat,
                                                     sampleRate, bitDepth, format, bitrateKbps);
    return enqueueExportJob(*this, mStatusBar, mProject, "export_audio", "Export Audio",
        [cmd](ProjectState& proj, std::function<bool()> cancelled, std::function<void(float)> progress, std::string& error) {
            const bool ok = cmd->execute(proj, cancelled, progress);
            if (!ok) error = cmd->getErrorMessage();
            return ok;
        });
}

std::string MainComponent::startExportStemsTo(const juce::File& folder, double startBeat, double endBeat,
                                              int sampleRate, int bitDepth, const std::string& format, int bitrateKbps) {
    auto cmd = std::make_shared<ExportStemsCommand>(folder.getFullPathName().toStdString(), startBeat, endBeat,
                                                    sampleRate, bitDepth, format, bitrateKbps, false);
    return enqueueExportJob(*this, mStatusBar, mProject, "export_stems", "Export Stems",
        [cmd](ProjectState& proj, std::function<bool()> cancelled, std::function<void(float)> progress, std::string& error) {
            const bool ok = cmd->execute(proj, cancelled, progress);
            if (!ok) error = cmd->getErrorMessage();
            return ok;
        });
}

/**
 * Where a "choose a folder" dialog for an export should open.
 *
 * WHY (R21 s1): an export may only be written into the project root, the sandbox
 * root, or Documents. Opening the dialog in the home folder invited Sowily to pick
 * Desktop and then read a refusal. Opening it somewhere the answer is allowed
 * makes the permitted choice the obvious one.
 */
juce::File MainComponent::exportDialogStartFolder() const {
    juce::File projectRoot = projectRootDir(mProject);
    if (projectRoot.isDirectory()) {
        return projectRoot;
    }
    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory);
}

void MainComponent::triggerExportForOstinatiCommand() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Select Target Folder for Ostinati Handoff...",
        exportDialogStartFolder()
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            juce::File dir = fc.getResult();
            if (dir.getFullPathName().isNotEmpty()) {
                OstinatiExportParams p;
                p.destinationFolder = dir.getFullPathName().toStdString();
                p.format = "wav";
                p.bitDepth = 24;
                
                // An export changes nothing in the song, so it takes no Undo step
                // (same as the agent route), and a failure is said, not hidden.
                const OstinatiExportResult result = PublishService::exportForOstinati(mProject, p);
                if (result.success) {
                    mStatusBar.setStatus("Exported project for Ostinati handoff", MetalStatusBar::Severity::Ok);
                } else {
                    mStatusBar.setStatus("Export for Ostinati failed: " + juce::String(result.errorMessage),
                                         MetalStatusBar::Severity::Error);
                }
            }
        });
}

void MainComponent::triggerExportStemsCommand() {
    double lastEnd = getLastRegionEnd(mProject);
    
    auto* dialog = new ExportDialog(lastEnd, [this](double start, double end, int sr, int bd, std::string format, int bitrate) {
        mFileChooser = std::make_unique<juce::FileChooser>(
            "Select Destination Folder for Stems...",
            exportDialogStartFolder()
        );
        mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories,
            [this, start, end, sr, bd, format, bitrate](const juce::FileChooser& fc) {
                juce::File dir = fc.getResult();
                if (dir.getFullPathName().isNotEmpty())
                    startExportStemsTo(dir, start, end, sr, bd, format, bitrate);
            });
    });
    
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(dialog);
    options.dialogTitle = "Export Stems Settings";
    options.dialogBackgroundColour = juce::Colour(0xff12131c);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::triggerExportMidiCommand() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Export MIDI File...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.mid"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = fc.getResult();
            if (file.getFullPathName().isNotEmpty()) {
                ExportMidiFileCommand cmd(file.getFullPathName().toStdString());
                const bool ok = cmd.execute(mProject);
                // F54: a failure, or notes written at the nearest key, is told -- never silent.
                const auto said = ok ? cmd.getResultMessage() : cmd.getErrorMessage();
                if (!said.empty() || ok)
                    mStatusBar.setStatus(juce::String(said.empty() ? "MIDI file exported." : said),
                        ok && said.empty() ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
            }
        });
}

void MainComponent::triggerExportMusicXmlCommand() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Export MusicXML File...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.musicxml"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = fc.getResult();
            if (file.getFullPathName().isNotEmpty()) {
                mUndoStack.executeDirect(std::make_unique<ExportMusicXmlCommand>(file.getFullPathName().toStdString()), mProject);
            }
        });
}

void MainComponent::sliderValueChanged(juce::Slider* slider) {
    auto* track = findTrack(mProject, mActiveTrackId);
    if (slider == &mMasterVolumeSlider) {
        float val = static_cast<float>(slider->getValue());
        if (mActiveDraggingSlider == slider) {
            mProject.masterVolumeDb = val;
            mEngine.setMasterVolumeDb(val);
        } else {
            mUndoStack.executeCommand(std::make_unique<SetMasterVolumeCommand>(mEngine, val), mProject);
        }
    } else if (slider == &mVolumeSlider && track != nullptr) {
        if (mActiveDraggingSlider == slider) {
            track->volumeDb = static_cast<float>(slider->getValue());
            syncEngineTracks(mProject, mEngine);
        } else {
            mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(track->id, static_cast<float>(slider->getValue())), mProject);
        }
    } else if (slider == &mTempoSlider) {
        if (mActiveDraggingSlider == slider) {
            mProject.bpm = mTempoSlider.getValue();
            mEngine.setBpm(mProject.bpm);
        } else {
            mUndoStack.executeCommand(std::make_unique<SetTempoCommand>(mEngine, mTempoSlider.getValue()), mProject);
        }
    } else if (track != nullptr && track->type == TrackType::Midi &&
               (slider == &mAttackSlider || slider == &mDecaySlider || slider == &mSustainSlider || slider == &mReleaseSlider)) {
        float val = static_cast<float>(slider->getValue());
        if (mActiveDraggingSlider == slider) {
            if (slider == &mAttackSlider) track->synthAttack = val;
            else if (slider == &mDecaySlider) track->synthDecay = val;
            else if (slider == &mSustainSlider) track->synthSustain = val;
            else if (slider == &mReleaseSlider) track->synthRelease = val;
            syncEngineTracks(mProject, mEngine);
        } else {
            float a = (slider == &mAttackSlider) ? val : track->synthAttack;
            float d = (slider == &mDecaySlider) ? val : track->synthDecay;
            float s = (slider == &mSustainSlider) ? val : track->synthSustain;
            float r = (slider == &mReleaseSlider) ? val : track->synthRelease;
            mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                &mEngine, track->id, a, d, s, r, track->synthWaveShape
            ), mProject);
        }
    } else if (slider == &mManualLatencySlider) {
        mEngine.setManualLatencyOffsetMs(mManualLatencySlider.getValue());
    } else {
        handleMixerSliderChanged(slider);
    }
}

void MainComponent::comboBoxChanged(juce::ComboBox* comboBox) {
    if (comboBox == &mMasterOutputCombo) {
        int pairIdx = mMasterOutputCombo.getSelectedId() - 1;
        if (pairIdx >= 0) {
            mUndoStack.executeCommand(std::make_unique<SetMasterOutputPairCommand>(mEngine, pairIdx), mProject);
        }
    } else if (comboBox == &mWaveShapeCombo) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (track != nullptr && track->type == TrackType::Midi) {
            int newShape = mWaveShapeCombo.getSelectedId() - 1;
            mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                &mEngine, track->id, track->synthAttack, track->synthDecay, track->synthSustain, track->synthRelease, newShape
            ), mProject);
        }
    } else if (comboBox == &mInstrumentPickerCombo) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (track != nullptr && track->type == TrackType::Midi) {
            int selectedId = mInstrumentPickerCombo.getSelectedId();
            if (selectedId == 1) {
                mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                    &mEngine, track->id, 0.1f, 0.1f, 0.8f, 0.3f, 0
                ), mProject);
            } else if (selectedId >= 2) {
                auto scannedPlugins = mEngine.getScannedPluginsVar();
                int targetIdx = selectedId - 2;
                int currentIdx = 0;
                for (const auto& var : scannedPlugins) {
                    if (auto* obj = var.getDynamicObject()) {
                        bool isInst = static_cast<bool>(obj->getProperty("is_instrument"));
                        if (isInst) {
                            if (!shouldShowPlugin(var)) continue;
                            if (currentIdx == targetIdx) {
                                std::string name = obj->getProperty("name").toString().toStdString();
                                std::string path = obj->getProperty("path").toString().toStdString();
                                mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                                    &mEngine, track->id, name, path
                                ), mProject);
                                break;
                            }
                            currentIdx++;
                        }
                    }
                }
            }
        }
    } else if (comboBox == &mPresetPickerCombo) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (track != nullptr && track->type == TrackType::Midi) {
            int selectedId = mPresetPickerCombo.getSelectedId();
            if (selectedId >= 2) {
                juce::File presetDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("presets");
                if (!presetDir.exists()) {
                    presetDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("presets");
                }
                juce::Array<juce::File> allPresetFiles;
                presetDir.findChildFiles(allPresetFiles, juce::File::TypesOfFileToFind::findFiles, false, "*.json");
                juce::Array<juce::File> presetFiles;
                for (const auto& file : allPresetFiles) {
                    if (!file.getFileName().startsWithIgnoreCase("mock_")) {
                        presetFiles.add(file);
                    }
                }
                
                struct FileSorter {
                    static int compareElements(const juce::File& first, const juce::File& second) {
                        return first.getFileName().compareIgnoreCase(second.getFileName());
                    }
                };
                FileSorter sorter;
                presetFiles.sort(sorter);

                int targetIdx = selectedId - 2;
                if (targetIdx >= 0 && targetIdx < presetFiles.size()) {
                    juce::File file = presetFiles[targetIdx];
                    std::string presetName = file.getFileNameWithoutExtension().toStdString();
                    if (!mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                        &mEngine, track->id, presetName
                    ), mProject)) {
                        juce::AlertWindow::showMessageBoxAsync(
                            juce::AlertWindow::WarningIcon,
                            "Instrument Load Error",
                            juce::String(mUndoStack.getLastErrorMsg())
                        );
                    }
                }
            }
        }
    } else if (comboBox == &mAutomationParamCombo) {
        mMasterLaneWasSelected = masterLaneSelected();   // F68: survives the menu being rebuilt
        mSelectedAutomationPoints.clear();               // a selection belongs to one lane
        repaint();
    } else if (comboBox == &mVoiceCombo) {
        int selectedId = mVoiceCombo.getSelectedId();
        if (selectedId > 0) {
            std::string voiceId = mVoiceCombo.getItemText(mVoiceCombo.indexOfItemId(selectedId)).toStdString();
            if (!voiceId.empty()) {
                if (voiceId == "Start voice service" || voiceId == "Start Voice Service...") {
                    if (auto* client = GuestServiceClient::getActiveInstance()) {
                        client->startGuest();
                    }
                } else {
                    executeCommandWithGUIFeedback(std::make_unique<SetProjectDefaultVoiceCommand>(voiceId));
                }
            }
        }
    } else {
        handleMixerComboChanged(comboBox);
    }
}

void MainComponent::resetViewForReplacedSong() {
    // F53 parity: the agent replaced the song. Its door already retired the old one
    // (SongSwitch); what is left is the window's own view of it -- the same steps
    // New/Open take, so the window never shows or edits a song that has gone.
    mSeenSongSession = currentSongSession();
    mRangeEditMode = RangeEditMode::None;
    mRangeDrag = {};
    closeAllPluginEditors();
    mEngine.clearVoices();
    mWaveformCache.clear();
    mActiveRegionId.clear();
    mActiveTrackId.clear();
    if (mPianoRollEditor) mPianoRollEditor->setVisible(false);
    mCurrentProjectPath = mProject.projectFilePath;
    updateWindowTitle();
    resized();
    repaint();
}

/** F73: everything the shadow state file holds that can change without the song being
    re-serialised to find out: the Undo version (every edit through the history), the
    selection, the plugin scan, latencies, the mirror check, and the window layout. */
std::string MainComponent::shadowStateKey(const std::map<std::string, std::vector<float>>& geometries) const {
    size_t layout = geometries.size();
    for (const auto& [id, values] : geometries) {
        layout = layout * 31u + std::hash<std::string>{}(id);
        for (float v : values) layout = layout * 31u + std::hash<float>{}(v);
    }
    std::ostringstream key;
    key << mUndoStack.getVersion() << '|' << mActiveTrackId << '|' << mActiveRegionId << '|'
        << mEngine.getPluginScanStatus() << '|' << mEngine.getManualLatencyOffsetMs() << '|'
        << mEngine.getInputLatency() << '|' << mEngine.getOutputLatency() << '|'
        << mEngine.getMirrorDesyncCount() << '|' << layout;
    return key.str();
}

void MainComponent::timerCallback() {
    if (mMovieWindow) {
        auto movie = mProject.movie;
        if (!movie.path.empty()) movie.path = resolveAssetPath(movie.path, mProject).getFullPathName().toStdString();
        if (auto* panel = dynamic_cast<MoviePanel*>(mMovieWindow->getContentComponent())) panel->setMovie(movie);
    }
    // F73: a tick later than this timer's own interval = the window was busy that long.
    MusiqueBox::messageThreadWatch().tick(juce::Time::getMillisecondCounterHiRes(), 1000.0 / std::max(1, mCurrentTimerHz));
    MusiqueBox::ScopedSlowSection slowTick("timer tick (whole)");
    tickDragAutoscroll();
    tickControlGesture();   // F67: a dragged control's glide finishes after the hand stops
    if (currentSongSession() != mSeenSongSession) resetViewForReplacedSong();
    mEngine.previews().sweepFinished();   // R30 s2: an audition that played to its end leaves the output
    // Sync active selection (A6-5)
    if (!mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (r == nullptr) {
            mActiveRegionId = "";
            mActiveTrackId = "";
            repaint();
        }
    } else if (!mActiveTrackId.empty()) {
        bool trackExists = false;
        for (const auto& track : mProject.tracks) {
            if (track.id == mActiveTrackId) {
                trackExists = true;
                break;
            }
        }
        if (!trackExists) {
            mActiveTrackId = "";
            repaint();
        }
    }

    double beats = mEngine.getPlayheadBeats();
    mEngine.updatePluginAutomationParametersMessageThread(beats);
    mPlayheadLabel.setText(juce::String(beats, 2) + " Beats", juce::dontSendNotification);
    updateLcdFromEngine();
    mUndoButton.setEnabled(mUndoStack.canUndo());
    mRedoButton.setEnabled(mUndoStack.canRedo());
    mTempoSlider.setValue(mProject.bpm, juce::dontSendNotification);
    mMetronomeButton.setToggleState(mProject.metronomeEnabled, juce::dontSendNotification);
    mCountInButton.setToggleState(mProject.countInEnabled, juce::dontSendNotification);
    updateMetronomeButtonsState();
    
    // F34c s2: BOTH of these are the audio thread telling the message thread it
    // has already stopped the transport, so neither may ask `isRecording()`
    // first -- that flag is the thing the audio thread just cleared. The
    // pass-limit line did ask, which is why hitting the 256-pass limit stopped
    // the recording and then never committed a second of it. The flags are
    // popped unconditionally so a stop that arrives while the app is busy is
    // not left latched for the next take to trip over.
    bool limitHit = mEngine.popRecordingLimitHit();
    bool punchDone = mEngine.popPunchPostRollComplete();
    if (limitHit || punchDone) {
        stopRecordingAndCommit();
    }
    // F57 s3: the audio device stopped mid-take. The engine already switched
    // recording off; stop the transport too (there is no device to play on) and
    // complete the take, which the commit labels as cut short.
    if (mEngine.popTakeCutByDevice()) {
        mUndoStack.executeDirect(std::make_unique<TransportStopCommand>(mEngine), mProject);
        stopRecordingAndCommit();
    }
    // F57 s3: a song just became current (opened, created, replaced by the agent,
    // or Tocco just started) -- look once for takes it left recording.
    if (!mEngine.isRecording() && mProject.projectFilePath != mInterruptedTakesCheckedFor) {
        mInterruptedTakesCheckedFor = mProject.projectFilePath;
        offerInterruptedTakes();
    }

    // State drives the metal styling: the record dot gets its red halo from
    // toggle state, and panel toggles fill with accent while their panel is
    // open — same visual whether the GUI or the AI flipped them (rule S7).
    mRecordButton.setToggleState(mEngine.isRecording(), juce::dontSendNotification);
    mPunchButton.setToggleState(mProject.punchEnabled, juce::dontSendNotification);
    mLoopBrowserButton.setToggleState(mLoopBrowserVisible, juce::dontSendNotification);
    mMixerToggleButton.setToggleState(mMixerVisible, juce::dontSendNotification);

    if (mMixerPanel && mMixerPanel->isVisible()) {
        mMixerPanel->updateMasterMeter(mEngine.getMasterOutputPeakL(), mEngine.getMasterOutputPeakR(), static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes()));
        mMixerPanel->updateCpuMeter(mEngine.getCpuLoad());
        // R23 sitting 1: give the master loudness label its text. Until this
        // milestone `mMasterLoudnessLabel` was constructed with a single-argument
        // juce::Label constructor, which sets the component's NAME, not its text
        // — so the readout was blank for its entire life and the string that
        // looked like a placeholder value was never visible to anyone.
        updateMasterLoudnessReadout();
    }

    juce::StringArray armedNames;
    for (const auto& track : mProject.tracks) {
        if (track.isArmed) {
            armedNames.add(track.name);
        }
    }
    if (mEngine.isRecording() && !armedNames.isEmpty()) {
        mArmedTrackLabel.setText("Recording pass " + juce::String(mEngine.recordingPassIndex() + 1) + ": " + armedNames.joinIntoString(", "), juce::dontSendNotification);
        mArmedTrackLabel.setColour(juce::Label::textColourId, juce::Colour(0xffef4444));
    } else if (!armedNames.isEmpty()) {
        mArmedTrackLabel.setText("Armed: " + armedNames.joinIntoString(", "), juce::dontSendNotification);
        mArmedTrackLabel.setColour(juce::Label::textColourId, mMetalLnf.finish().ink);
    } else {
        mArmedTrackLabel.setText("", juce::dontSendNotification);
    }
    
    bool tracksDirty = false;
    if (mUndoStack.isDirty()) {
        MusiqueBox::ScopedSlowSection slowDirty("timer: dirty song (sync, refresh)");
        if (mUndoStack.isMidiNotesDirty()) {
            syncEngineMidiNotes(mProject, mEngine);
            mUndoStack.clearMidiNotesDirty();
        }
        if (mUndoStack.isTracksDirty()) {
            std::string syncError;
            if (!syncEngineTracks(mProject, mEngine, &syncError)) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    "Sync Error",
                    "Failed to synchronize engine tracks: " + juce::String(syncError),
                    "OK"
                );
            }
            mUndoStack.clearTracksDirty();
            tracksDirty = true;
            mWaveformCache.clear(); // Invalidate waveform cache on tracks edit!
        }
        if (mScoreView && mScoreView->isVisible()) {
            mScoreView->refreshScore();
        }
        // R20 s4: same treatment for the pitch editor, so undoing a pitch edit
        // is visible on screen and not only in the state.
        if (mPitchEditor && mPitchEditor->isVisible()) {
            mPitchEditor->refreshFromProject();
        }
        // F48 s2: an undo, or an agent's timing edit, shows in the open Timing editor.
        if (mTimingEditor && mTimingEditor->isVisible()) {
            mTimingEditor->refreshFromProject();
        }
        mUndoStack.clearDirty();
        repaint();
    }
    mEngine.reclaimSnapshots();
    bool pianoRollOpen = mPianoRollEditor && mPianoRollEditor->isVisible();
    if (!pianoRollOpen) {
        updateParamsPanel();
        
        std::string currentScanStatus = mEngine.getPluginScanStatus();
        if (currentScanStatus == "completed" && mLastScanStatus == "scanning") {
            updateParamsPanel(true);
            
            int totalPlugins = mEngine.getKnownPluginList().getNumTypes();
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::InfoIcon,
                "Plugin Scan Complete",
                "Plugin scan completed successfully!\nFound " + juce::String(totalPlugins) + " VST3 plugins on this computer.",
                "OK"
            );
        }
        mLastScanStatus = currentScanStatus;
        
        // Plugin Window Reconciliation: whenever project state changes (undo version tick),
        // close any window whose (trackId, pluginId) no longer resolves to an active instance.
        uint64_t currentUndoVer = mUndoStack.getVersion();
        if (currentUndoVer != mLastReconcileUndoVer) {
            mLastReconcileUndoVer = currentUndoVer;
            for (auto it = mPluginWindows.begin(); it != mPluginWindows.end(); ) {
                std::string key = it->first;
                auto colonPos = key.find(':');
                if (colonPos != std::string::npos) {
                    std::string trackId = key.substr(0, colonPos);
                    std::string pluginId = key.substr(colonPos + 1);
                    bool isStillValid = false;
                    Track* trk = findTrack(mProject, trackId);
                    if (trk != nullptr) {
                        for (const auto& fx : trk->inserts) {
                            if (fx.id == pluginId) {
                                isStillValid = true;
                                break;
                            }
                        }
                    }
                    if (!isStillValid && mEngine.getPluginInstance(trackId, pluginId) != nullptr) {
                        isStillValid = true;
                    }
                    if (auto* panel = dynamic_cast<PluginDependenciesPanel*>(it->second->getContentComponent()))
                        isStillValid = isStillValid && panel->editedProcessor() == mEngine.getPluginInstance(trackId, pluginId);
                    if (!isStillValid) {
                        if (it->second != nullptr) {
                            if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*>(it->second->getContentComponent())) {
                                if (auto* proc = &editor->processor) {
                                    proc->editorBeingDeleted(editor);
                                }
                            }
                            it->second->clearContentComponent();
                        }
                        it = mPluginWindows.erase(it);
                        continue;
                    }
                }
                ++it;
            }
        }

        // Dirty-gating the rebuild and sync calls to prevent massive CPU churn (E12 / E13-UI)
        bool pluginFailedStatusChanged = false;
        for (const auto& track : mProject.tracks) {
            bool currentlyFailed = mEngine.isPluginFailedForTrack(track.id);
            if (mTrackPluginFailedCache[track.id] != currentlyFailed) {
                mTrackPluginFailedCache[track.id] = currentlyFailed;
                pluginFailedStatusChanged = true;
                if (currentlyFailed) {
                    closePluginEditorsForTrack(track.id);
                }
            }
        }

        
        // R32: the window keeps its own record of the last track change it drew. The
        // one-time tracksDirty signal is also consumed by the agent route, which made the
        // window miss AI-added tracks (no header) and AI-deleted ones (a ghost header).
        const uint64_t tracksVersion = mUndoStack.getTracksVersion();
        const bool tracksChangedSinceDrawn = tracksVersion != mWindowTracksVersion;
        mWindowTracksVersion = tracksVersion;
        bool needsSync = tracksDirty || tracksChangedSinceDrawn || pluginFailedStatusChanged || mTrackHeaders.empty() || mTrackMixerControls.empty() || mForceMixerRebuild;
        if (needsSync) {
            MusiqueBox::ScopedSlowSection slowRebuild("timer: mixer controls + track headers");
            mForceMixerRebuild = false;
            rebuildMixerControls();
            syncTrackHeaders();
            if (mMixerVisible) {
                syncMixerUiToState();
            }
        }
    } else {
        mLastScanStatus = mEngine.getPluginScanStatus();
    }
    
    handleLatencyCalibrationCheck();
    
    // Level Meters Timer Update (§2.1)
    MusiqueBox::ScopedSlowSection slowMeters("timer: meters onward");
    int64_t nowMs = juce::Time::getMillisecondCounter();
    for (auto& header : mTrackHeaders) {
        if (header != nullptr) {
            int meterIdx = mEngine.getMeterIndexForTrack(header->trackId());
            if (meterIdx >= 0) {
                float peak = mEngine.getTrackInputPeak(meterIdx);
                header->setIsRecording((mEngine.isRecording() && header->isArmed()) || (mActiveGesture.active && mActiveGesture.trackId == header->trackId()));
                header->updateMeter(peak, nowMs);
            }
        }
    }
    if (mMixerPanel != nullptr) {
        auto& console = mMixerPanel->console();
        for (int i = 0; i < console.numStrips(); ++i) {
            auto* strip = console.stripAt(i);
            if (strip != nullptr) {
                int meterIdx = mEngine.getMeterIndexForTrack(strip->trackId());
                if (meterIdx >= 0) {
                    float peak = mEngine.getTrackInputPeak(meterIdx);
                    strip->updateMeter(peak, nowMs);
                }
            }
        }
    }

    if (mMidiFlashTicks > 0) {
        mMidiFlashTicks--;
    }

    updateStatusBarFromDevices();
    if (mCurrentProjectPath != mProject.projectFilePath) {
        mCurrentProjectPath = mProject.projectFilePath;
        if (!mCurrentProjectPath.empty()) {
            updateRecentFiles(mCurrentProjectPath);
        }
        mActiveRegionId = "";
        mActiveTrackId = "";
        mWaveformCache.clear();
        if (mPianoRollEditor) {
            mPianoRollEditor->setVisible(false);
        }
        mForceMixerRebuild = true;
        resized();
        repaint();
    }
    updateWindowTitle();

    // Update playhead component
    double playheadBeats = mEngine.getPlayheadBeats();
    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxTimelineWidth = arrangeRightX();
    float playheadX = mTimelineTransform.getXForBeat(playheadBeats);
    
    if (playheadX >= timelineStartX && playheadX <= maxTimelineWidth && !pianoRollOpen) {
        mPlayhead.setVisible(true);
        int w = 11;
        int x = static_cast<int>(playheadX) - 5;
        int y = static_cast<int>(getTopBarHeight());
        int h = getHeight() - y;
        mPlayhead.setBounds(x, y, w, h);
    } else {
        mPlayhead.setVisible(false);
    }
    
    if (mEngine.isPlaying()) {
        double currentBeat = mEngine.getPlayheadBeats();

        tickStripGesture(currentBeat);
        showAutomatedStripValues(currentBeat);
    } else if (mActiveGesture.active) {
        finishStripGesture();   // Stop ends a Latch pass (and any Touch pass still held)
    }

    if (pianoRollOpen) {
        mPianoRollEditor->updatePlayheadPosition();
    }
    
    // Dynamic UI timer throttling (Rule 11)
    bool isPlaying = mEngine.isPlaying() || mEngine.isRecording();
    bool isDragging = juce::Desktop::getInstance().getNumDraggingMouseSources() > 0;
    int targetHz = (isPlaying || isDragging) ? 60 : 10;
    if (mCurrentTimerHz != targetHz) {
        mCurrentTimerHz = targetHz;
        startTimerHz(targetHz);
        MusiqueBox::messageThreadWatch().restart();   // F73: a new rate is not a stall
    }

    mShadowWriteTickCount++;
    if (mShadowWriteTickCount >= 6) {
        MusiqueBox::ScopedSlowSection slowShadow("timer: autosave + shadow state");
        mShadowWriteTickCount = 0;
        
        auto now = std::chrono::steady_clock::now();
        if (mLastAutosaveTime.time_since_epoch().count() == 0) {
            mLastAutosaveTime = now;
        } else {
            auto elapsedSec = std::chrono::duration_cast<std::chrono::seconds>(now - mLastAutosaveTime).count();
            if (elapsedSec >= kAutosaveIntervalSeconds) {
                MusiqueBox::ScopedSlowSection slowAutosave("shadow: autosave");
                mLastAutosaveTime = now;
                performAutosave();
            }
        }

        std::map<std::string, std::vector<float>> geometries;
        {
            MusiqueBox::ScopedSlowSection slowGeometries("shadow: geometries");
            geometries = collectGeometries();
        }

        // F73: serialising the whole song to see whether the shadow file changed cost ~110 ms
        // for a 255-track song -- every sixth tick, i.e. every 0.1 s while playing, which kept
        // the window thread nearly always busy. Now it is serialised when something it holds
        // could have changed (shadowStateKey) -- within a second of the change -- and at least
        // every 5 s regardless, so a change made outside the Undo history still reaches the
        // file within 5 s.
        std::string shadowKey;
        {
            MusiqueBox::ScopedSlowSection slowKey("shadow: key");
            shadowKey = shadowStateKey(geometries);
        }
        const juce::int64 shadowNowMs = juce::Time::currentTimeMillis();
        // At most once a second while edits keep coming (each one ~70 ms on that song, which
        // otherwise followed every agent edit -- probe 6), and every 5 s whatever happens.
        const juce::int64 sinceLast = shadowNowMs - mLastShadowFullMs;
        const bool shadowDue = (shadowKey != mLastShadowKey && sinceLast >= 1000) || sinceLast >= 5000;
        juce::File projectFolder;
        if (!mProject.projectFilePath.empty()) {
            projectFolder = juce::File(mProject.projectFilePath).getParentDirectory();
        } else {
            projectFolder = juce::File::getCurrentWorkingDirectory();
        }
        
        juce::File liveDir = projectFolder.getChildFile(".live");
        if (liveDir.isSymbolicLink()) {
            std::ostringstream oss; oss <<  "Security Violation (SEC4): .live directory is a symbolic link. Skipping shadow state write.\n"; writeGlobalAppLog("App", oss.str());
            return;
        }
        if (!liveDir.exists()) {
            liveDir.createDirectory();
        }

        // The main shadow state: copied here, turned into text and written on its own thread
        // (ShadowStateWriter.h says why -- ~150 ms of text-making on a 64-track song used to
        // hold up the next mute). It leaves out playhead and play status so the file does not
        // churn while playing (E13); those go in the small sidecar below.
        if (shadowDue) {
            MusiqueBox::ScopedSlowSection slowCopy("shadow: copy for the writer");
            mLastShadowKey = shadowKey;
            mLastShadowFullMs = shadowNowMs;
            ShadowStateInputs inputs;
            inputs.project = mProject;
            inputs.manualLatencyMs = mEngine.getManualLatencyOffsetMs();
            inputs.inputLatency = mEngine.getInputLatency();
            inputs.outputLatency = mEngine.getOutputLatency();
            inputs.activeTrackId = mActiveTrackId;
            inputs.activeRegionId = mActiveRegionId;
            inputs.geometries = std::move(geometries);
            inputs.scanStatus = mEngine.getPluginScanStatus();
            inputs.scannedPlugins = mEngine.getScannedPluginsVar();
            inputs.mirrorDesyncCount = mEngine.getMirrorDesyncCount();
            inputs.liveDir = liveDir;
            if (!mShadowWriter) mShadowWriter = std::make_unique<ShadowStateWriter>();
            mShadowWriter->submit(std::move(inputs));
        }

        // Write lightweight playhead sidecar state JSON if changed
        juce::DynamicObject::Ptr playheadObj = new juce::DynamicObject();
        playheadObj->setProperty("playhead_beats", mEngine.getPlayheadBeats());
        playheadObj->setProperty("is_playing", mEngine.isPlaying());
        playheadObj->setProperty("is_recording", mEngine.isRecording());
        std::string playheadJson = juce::JSON::toString(juce::var(playheadObj.get())).toStdString();
        
        if (playheadJson != mLastWrittenPlayheadState) {
            juce::File destFile = liveDir.getChildFile("playhead_state.json");
            juce::File tempFile = liveDir.getChildFile("playhead_state.tmp");
            
            if (destFile.isSymbolicLink() || tempFile.isSymbolicLink()) {
                std::ostringstream oss; oss <<  "Security Violation (SEC4): playhead_state files are symbolic links. Skipping playhead state write.\n"; writeGlobalAppLog("App", oss.str());
                return;
            }
            
            if (tempFile.existsAsFile()) {
                tempFile.deleteFile();
            }
            
            std::unique_ptr<juce::FileOutputStream> out(tempFile.createOutputStream());
            if (out && out->openedOk()) {
                bool writeOk = out->write(playheadJson.data(), playheadJson.size());
                out->flush();
                out.reset();
                if (writeOk && tempFile.moveFileTo(destFile)) {
                    mLastWrittenPlayheadState = playheadJson;
                } else {
                    static int64_t lastPlayheadErrLog = 0;
                    int64_t nowMs = juce::Time::currentTimeMillis();
                    if (nowMs - lastPlayheadErrLog > 5000) {
                        lastPlayheadErrLog = nowMs;
                        writeGlobalAppLog("writeShadowState", "Failed to write or move playhead_state.json");
                    }
                }
            }
        }
    }

    uint32_t currentMs = juce::Time::getMillisecondCounter();
    if (currentMs - mLastSweepTimeMs >= 15 * 60 * 1000) {
        mLastSweepTimeMs = currentMs;
        if (!mEngine.isPlaying() && !mEngine.isRecording()) {
            ProjectState projectCopy = mProject;
            juce::Thread::launch([projectCopy]() mutable {
                SweepGeneratedAudioCommand cmd;
                cmd.execute(projectCopy);
            });
        }
    }
}

void MainComponent::handleLatencyCalibrationCheck() {
    if (mEngine.isCalibrating()) {
        mWasCalibrating = true;
    } else if (mWasCalibrating) {
        mWasCalibrating = false;
        processCalibrationFinished();
    }
}

void MainComponent::processCalibrationFinished() {
    int result = mEngine.getCalibResultSamples();
    if (result > 0) {
        double sr = mEngine.getSampleRate();
        double totalLatencyMs = (static_cast<double>(result) / sr) * 1000.0;
        double reportedLatencyMs = (static_cast<double>(mEngine.getInputLatency() + mEngine.getOutputLatency()) / sr) * 1000.0;
        double offset = totalLatencyMs - reportedLatencyMs;
        mEngine.setManualLatencyOffsetMs(offset);
        mManualLatencySlider.setValue(offset, juce::dontSendNotification);
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon, "Calibration Completed",
            "Roundtrip: " + juce::String(totalLatencyMs, 1) + " ms\n" +
            "Reported: " + juce::String(reportedLatencyMs, 1) + " ms\n" +
            "New manual offset: " + juce::String(offset, 1) + " ms", "OK");
    } else {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon, "Calibration Failed",
            "Timed out waiting for loopback click. Please ensure your mic can hear speakers or loopback is connected.", "OK");
    }
}

void MainComponent::syncMixerUiToState() {
    mMasterVolumeSlider.setValue(mProject.masterVolumeDb, juce::dontSendNotification);
    mMasterMuteButton.setToggleState(mProject.masterMuted, juce::dontSendNotification);
    mMasterDimButton.setToggleState(mProject.masterDimmed, juce::dontSendNotification);
    mMasterMonoButton.setToggleState(mProject.masterMono, juce::dontSendNotification);
    mReferenceActiveButton.setToggleState(mProject.referenceTrackActive, juce::dontSendNotification);
    if (mMixerPanel != nullptr) {
        mMixerPanel->masterEqCurve().setMasterInserts(mProject.masterInserts);
    }
    if (mMasterInsertList != nullptr) {
        mMasterInsertList->setInserts(mProject.masterInserts);
        // The list's height depends on how many effects are in it, so the panel
        // has to re-measure or a newly added slot lands outside its own bounds.
        if (mMixerPanel != nullptr) mMixerPanel->resized();
    }
    mMasterOutputCombo.setSelectedId(mProject.masterOutputPair + 1, juce::dontSendNotification);

    for (auto& ctrl : mTrackMixerControls) {
        if (auto* track = findTrack(mProject, ctrl.trackId)) {
            if (ctrl.panSlider) ctrl.panSlider->setValue(track->pan, juce::dontSendNotification);
            if (ctrl.insertList) {
                ctrl.insertList->setInserts(track->inserts);
            }
        }
    }
}

void MainComponent::publishDeviceNames(juce::AudioIODevice* device) {
    // F57 s1: the engine keeps the names so the agent's get_record_setup can
    // read them too; Windows often opens input and output as different devices.
    AudioEngine::DeviceNames names;
    names.open = device != nullptr;
    if (device != nullptr && mDeviceManager != nullptr) {
        juce::AudioDeviceManager::AudioDeviceSetup setup;
        mDeviceManager->getAudioDeviceSetup(setup);
        names.inputDeviceName = (setup.inputDeviceName.isNotEmpty() ? setup.inputDeviceName : device->getName()).toStdString();
        names.outputDeviceName = (setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : device->getName()).toStdString();
    }
    mEngine.setDeviceNames(names);
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device) {
    publishDeviceNames(device);
    // F73: whatever started the device (Audio Settings, the agent, a launch), keep the
    // choice for the next launch. Saved from the message thread, after this returns.
    juce::MessageManager::callAsync([safe = juce::Component::SafePointer<MainComponent>(this)]() {
        if (safe != nullptr && safe->mDeviceManager != nullptr && !MusiqueBox::gIsHeadlessTesting)
            if (auto why = MusiqueBox::saveAudioDeviceState(*safe->mDeviceManager); !why.empty())
                writeGlobalAppLog("MainComp", why);
    });
    mEngine.prepareToPlay(device->getCurrentSampleRate(), device->getCurrentBufferSizeSamples());
    mEngine.setDeviceLatency(device->getInputLatencyInSamples(), device->getOutputLatencyInSamples());
    mMidiCollector.reset(device->getCurrentSampleRate());
    // Preallocate the callback MIDI buffer once, off the audio thread. 8 bytes
    // per sample is a generous budget (far more MIDI than any real block).
    mCallbackMidiBuffer.ensureSize(static_cast<size_t>(device->getCurrentBufferSizeSamples()) * 8 + 128);
    mForceMixerRebuild = true;
}

void MainComponent::audioDeviceIOCallbackWithContext(const float* const* inputChannelData, int numInputChannels,
                                                    float* const* outputChannelData, int numOutputChannels,
                                                    int numSamples, const juce::AudioIODeviceCallbackContext& /*context*/) {
    ScopedRealTimeTripwire tripwire;
    juce::ScopedNoDenormals nd;
    juce::AudioBuffer<float> inputBuffer;
    if (inputChannelData != nullptr && numInputChannels > 0) {
        inputBuffer.setDataToReferTo(const_cast<float**>(inputChannelData), numInputChannels, numSamples);
    }
    juce::AudioBuffer<float> outputBuffer(outputChannelData, numOutputChannels, numSamples);
    // Reuse the preallocated member buffer; clear() keeps its capacity so no
    // allocation happens here on the audio thread (defect R1).
    mCallbackMidiBuffer.clear();
    mMidiCollector.removeNextBlockOfMessages(mCallbackMidiBuffer, numSamples);
    mEngine.processBlock(inputBuffer, outputBuffer, mCallbackMidiBuffer);
}

void MainComponent::audioDeviceStopped() {
    publishDeviceNames(nullptr);
    mEngine.releaseResources();
}

void MainComponent::updateMidiDevices() {
    if (MusiqueBox::gIsHeadlessTesting) return;
    try {
        auto currentDevices = juce::MidiInput::getAvailableDevices();
        
        juce::Array<juce::MidiDeviceInfo> oldDevices;
        {
            const juce::ScopedLock sl (mMidiDeviceLock);
            oldDevices = mActiveMidiDevices;
        }
        
        // Remove callbacks for devices that are no longer available
        for (auto& oldDev : oldDevices) {
            bool stillAvailable = false;
            for (auto& curDev : currentDevices) {
                if (curDev.identifier == oldDev.identifier) {
                    stillAvailable = true;
                    break;
                }
            }
            if (!stillAvailable && mDeviceManager != nullptr) {
                mDeviceManager->removeMidiInputDeviceCallback(oldDev.identifier, this);
            }
            // F67: its key-up messages will never come now. Every live arpeggio lets go,
            // so a chord held on the unplugged keyboard cannot keep playing.
            if (!stillAvailable) mEngine.releaseLiveArpeggios();
        }
        
        // Add callbacks for newly connected devices
        for (auto& curDev : currentDevices) {
            bool alreadyActive = false;
            for (auto& oldDev : oldDevices) {
                if (oldDev.identifier == curDev.identifier) {
                    alreadyActive = true;
                    break;
                }
            }
            if (!alreadyActive && mDeviceManager != nullptr) {
                mDeviceManager->setMidiInputDeviceEnabled(curDev.identifier, true);
                mDeviceManager->addMidiInputDeviceCallback(curDev.identifier, this);
            }
        }
        
        {
            const juce::ScopedLock sl (mMidiDeviceLock);
            mActiveMidiDevices = currentDevices;
        }
        mForceMixerRebuild = true;
    } catch (...) {
        std::ostringstream oss; oss <<  "[MainComp] updateMidiDevices exception intercepted safely." << std::endl; writeGlobalAppLog("App", oss.str());
    }
}

inline bool isCompatible(TrackType trackType, RegionType regionType) {
    return (trackType == TrackType::Midi && regionType == RegionType::Midi) ||
           (trackType == TrackType::Audio && regionType == RegionType::Audio);
}

inline int getPitchForKey(int keyCode, int baseOctave) {
    int noteOffset = -1;
    char c = std::tolower(static_cast<char>(keyCode));
    if (c == 'a') noteOffset = 0;
    else if (c == 'w') noteOffset = 1;
    else if (c == 's') noteOffset = 2;
    else if (c == 'e') noteOffset = 3;
    else if (c == 'd') noteOffset = 4;
    else if (c == 'f') noteOffset = 5;
    else if (c == 't') noteOffset = 6;
    else if (c == 'g') noteOffset = 7;
    else if (c == 'y') noteOffset = 8;
    else if (c == 'h') noteOffset = 9;
    else if (c == 'u') noteOffset = 10;
    else if (c == 'j') noteOffset = 11;
    else if (c == 'k') noteOffset = 12;
    else if (c == 'o') noteOffset = 13;
    else if (c == 'l') noteOffset = 14;
    else if (c == 'p') noteOffset = 15;
    else if (c == ';') noteOffset = 16;
    else if (c == '\'') noteOffset = 17;
    return noteOffset != -1 ? baseOctave * 12 + noteOffset : -1;
}

bool MainComponent::handleUndoRedoShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown()) return false;
    if (keyCode == 'z' || keyCode == 'Z') {
        if (key.getModifiers().isShiftDown()) {
            redoAndSync(mUndoStack, mProject, mEngine);
        } else {
            const auto revision = mUndoStack.getVersion();
            if (undoAndSync(mUndoStack, mProject, mEngine))
                getJobQueue().invalidateProjectJobs(mProject.projectId, currentSongSession(),
                    "Pending result cancelled because Undo changed revision " + std::to_string(revision));
        }
        repaint();
        return true;
    }
    if (keyCode == 'y' || keyCode == 'Y') {
        redoAndSync(mUndoStack, mProject, mEngine);
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleTransportShortcuts(int keyCode, const juce::KeyPress& key) {
    if (keyCode == juce::KeyPress::spaceKey) {
        if (mEngine.isPlaying()) {
            bool rec = mEngine.isRecording();
            mUndoStack.executeDirect(std::make_unique<TransportStopCommand>(mEngine), mProject);
            if (rec) { mEngine.setRecording(false); stopRecordingAndCommit(); }
        } else {
            mUndoStack.executeDirect(std::make_unique<TransportPlayCommand>(mEngine), mProject);
        }
        repaint();
        return true;
    }
    if (keyCode == 'r' || keyCode == 'R') {
        toggleRecording();
        repaint();
        return true;
    }
    if (handleRecordingAidShortcuts(keyCode, key)) return true;
    if ((keyCode == 'c' || keyCode == 'C') && !key.getModifiers().isCommandDown() && !key.getModifiers().isCtrlDown()) {
        // Through the feedback path so "there is no cycle range" reaches the
        // screen after Clear Cycle instead of C silently doing nothing.
        executeCommandWithGUIFeedback(std::make_unique<SetCycleEnabledCommand>(!mProject.loopActive, &mEngine));
        repaint();
        return true;
    }
    if (keyCode == juce::KeyPress::returnKey || keyCode == juce::KeyPress::backspaceKey) {
        mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, 0.0), mProject);
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleRecordingAidShortcuts(int keyCode, const juce::KeyPress& key) {
    const auto mods = key.getModifiers();
    if ((keyCode == 'u' || keyCode == 'U') && mods.isCtrlDown()) {
        showRecordSetupWindow();
        return true;
    }
    // F57 s1. K is a note in Musical Typing; there it stays a note (the menu
    // still reaches both). Ctrl/Alt+K are left for whatever owns them.
    if ((keyCode == 'k' || keyCode == 'K') && !mMusicalTypingActive && !mods.isCtrlDown() && !mods.isAltDown()) {
        if (mods.isShiftDown()) toggleCountIn(); else toggleMetronome();
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleEditingShortcuts(int keyCode, const juce::KeyPress& key) {
    if (key.getModifiers().isAltDown()) {
        if (keyCode == juce::KeyPress::upKey && !mActiveTrackId.empty()) {
            mUndoStack.executeCommand(std::make_unique<MoveTrackCommand>(mActiveTrackId, true), mProject);
            syncTrackHeaders();
            repaint();
            return true;
        }
        if (keyCode == juce::KeyPress::downKey && !mActiveTrackId.empty()) {
            mUndoStack.executeCommand(std::make_unique<MoveTrackCommand>(mActiveTrackId, false), mProject);
            syncTrackHeaders();
            repaint();
            return true;
        }
    }
    if (handleAutomationShortcuts(keyCode, key)) return true;   // F68: before the region clipboard
    if (handleClipboardShortcuts(keyCode, key)) return true;
    if (handleZoomShortcuts(keyCode, key)) return true;
    if (handleNudgeShortcuts(keyCode, key)) return true;
    if (handleTrackMuteSoloShortcuts(keyCode, key)) return true;
    return handleSplitDeleteShortcuts(keyCode, key);
}

bool MainComponent::handleClipboardShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown() || key.getModifiers().isShiftDown()) return false;
    char c = std::tolower(static_cast<char>(keyCode));
    const auto ids = regionIdsForAction();
    if (c == 'c' && !ids.empty()) {
        executeCommandWithGUIFeedback(std::make_unique<CopyRegionsCommand>("", ids));
        return true;
    }
    if (c == 'x' && !ids.empty()) {
        if (executeCommandWithGUIFeedback(std::make_unique<CopyRegionsCommand>("", ids)))
            executeCommandWithGUIFeedback(std::make_unique<DeleteRegionsCommand>(ids));
        mActiveRegionId = ""; repaint();
        return true;
    }
    if (c == 'v' && ClipboardManager::getInstance().hasRegions() && !mActiveTrackId.empty()) {
        executeCommandWithGUIFeedback(std::make_unique<PasteRegionsCommand>(mActiveTrackId, mEngine.getPlayheadBeats()));
        repaint();
        return true;
    }
    if (c == 'd' && !ids.empty()) {
        double first = std::numeric_limits<double>::max(), end = 0.0;
        for (const auto& id : ids) if (auto [track, region] = findRegion(mProject, id); region) {
            first = std::min(first, region->startBeat); end = std::max(end, region->startBeat + region->lengthBeats);
        }
        executeCommandWithGUIFeedback(std::make_unique<DuplicateRegionsCommand>(ids, std::max(0.25, end - first)));
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleZoomShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown()) return false;
    if (keyCode == '=' || keyCode == '+') {
        mTimelineTransform.pixelsPerBeat = std::clamp(mTimelineTransform.pixelsPerBeat * 1.2f, 2.0f, 200.0f);
        repaint();
        return true;
    }
    if (keyCode == '-') {
        mTimelineTransform.pixelsPerBeat = std::clamp(mTimelineTransform.pixelsPerBeat / 1.2f, 2.0f, 200.0f);
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleNudgeShortcuts(int keyCode, const juce::KeyPress& key) {
    if ((keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey) && !regionIdsForAction().empty()) {
        // F59 s1: one grid step of the Snap menu; Snap Off nudges 1/16 beat.
        // Measured where the selection is: a bar there may not be a bar at the playhead.
        const auto [anchorTrack, anchor] = findRegion(mProject, regionIdsForAction().front());
        const double nudge = nudgeStepBeats(snapChoiceFromId(mSnapCombo.getSelectedId()), anchor ? anchor->startBeat : 0.0,
            mProject.timeSignatureMap, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);
        moveSelectedRegions(keyCode == juce::KeyPress::leftKey ? -nudge : nudge);
        repaint();
        return true;
    }
    if ((keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey) && !mProject.tracks.empty()) {
        int idx = getTrackIndex(mActiveTrackId);
        int nextIdx = (keyCode == juce::KeyPress::upKey) ? (idx <= 0 ? (int)mProject.tracks.size() - 1 : idx - 1)
                                                         : (idx == -1 || idx >= (int)mProject.tracks.size() - 1 ? 0 : idx + 1);
        mActiveTrackId = mProject.tracks[nextIdx].id;
        syncTrackHeaders();
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::handleTrackMuteSoloShortcuts(int keyCode, const juce::KeyPress& key) {
    if (key.getModifiers().isCtrlDown() || key.getModifiers().isShiftDown() || key.getModifiers().isAltDown() || mMusicalTypingActive) return false;
    char c = std::tolower(static_cast<char>(keyCode));
    if (c == 'm' && !mActiveTrackId.empty()) {
        mUndoStack.executeCommand(std::make_unique<ToggleMuteCommand>(mActiveTrackId), mProject);
        repaint(); return true;
    }
    if (c == 's') {
        if (!mActiveTrackId.empty()) {
            mUndoStack.executeCommand(std::make_unique<ToggleSoloCommand>(mActiveTrackId), mProject);
            repaint();
            return true;
        }
    }
    return false;
}

bool MainComponent::handleSplitDeleteShortcuts(int keyCode, const juce::KeyPress& key) {
    if (keyCode == juce::KeyPress::deleteKey) {
        const auto ids = regionIdsForAction();
        if (!ids.empty()) {
            executeCommandWithGUIFeedback(std::make_unique<DeleteRegionsCommand>(ids));
            mActiveRegionId = ""; mActiveTrackId = ""; repaint();
            return true;
        }
        // Nothing selected: never delete the track. A plain click on empty lane
        // makes a track active, so this used to turn one stray click into a
        // lost track (F51 s2 notes §4.1). Say where the deliberate route is.
        if (!mActiveTrackId.empty()) {
            mFlashMessage = "Nothing selected to delete. To delete a track, right-click its name and choose Delete Track.";
            mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
            mFlashMessageTicks = 80;
            return true;
        }
    }
    if ((key.getModifiers().isCtrlDown() && (keyCode == 't' || keyCode == 'T')) || keyCode == '\\') {
        if (mActiveRegionId.empty()) flashWarning("Split needs a selected region. Select it, then put the playhead inside it.");
        else executeCommandWithGUIFeedback(std::make_unique<SplitRegionCommand>(mActiveRegionId, mEngine.getPlayheadBeats(), ""));
        repaint();
        return true;
    }
    return false;
}

bool MainComponent::checkAndExitModes(int keyCode) {
    if (keyCode == juce::KeyPress::escapeKey) {
        // F59 s1: Escape first ends a gesture in progress, and does nothing else.
        if (cancelArrangeGesture()) return true;
        if (cancelControlGesture()) return true;   // F67: a patch control being dragged
        bool handled = false;
        if (mHelpWindow != nullptr) { mHelpWindow.reset(); handled = true; }
        if (mPianoRollEditor && mPianoRollEditor->isVisible()) { showPianoRoll(false); handled = true; }
        if (mTimingEditor && mTimingEditor->isVisible()) {
            // Its own Escape rule: cancel a drag if one is under way, otherwise close.
            mTimingEditor->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey));
            handled = true;
        }
        if (mScissorsMode) {
            mScissorsMode = false;
            mScissorsButton.setToggleState(false, juce::dontSendNotification);
            mScissorsButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1f212a));
            handled = true;
        }
        if (mAutomationMode) { toggleAutomationMode(false); handled = true; }
        // R30 s1: Escape mid-drag puts the range back; Escape otherwise leaves
        // Edit Cycle/Punch Range so the ruler goes back to only seeking.
        if (mRangeDrag.press != RulerPress::Seek) {
            cancelRulerRangeDrag();
            handled = true;
        } else if (mRangeEditMode != RangeEditMode::None) {
            setRangeEditMode(mRangeEditMode);
            handled = true;
        }
        if (handled) { repaint(); return true; }
    }
    return false;
}

bool MainComponent::handleMusicalTyping(int keyCode) {
    if (!mMusicalTypingActive) return false;
    if (keyCode == 'z' || keyCode == 'Z') {
        mBaseOctave = std::max(1, mBaseOctave - 1);
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) mKeyboardComponent->setOctave(mBaseOctave);
        return true;
    }
    if (keyCode == 'x' || keyCode == 'X') {
        mBaseOctave = std::min(9, mBaseOctave + 1);
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) mKeyboardComponent->setOctave(mBaseOctave);
        return true;
    }
    int pitch = getPitchForKey(keyCode, mBaseOctave);
    if (pitch != -1 && mActiveKeys.find(keyCode) == mActiveKeys.end()) {
        mActiveKeys[keyCode] = pitch;
        mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOn(1, pitch, 0.8f));
        handleRecordNoteOn(pitch, 0.8f);
        mKeyboardState.noteOn(1, pitch, 0.8f);
        return true;
    }
    return false;
}

bool MainComponent::keyPressed(const juce::KeyPress& key) {
    int keyCode = key.getKeyCode();
    auto* focused = juce::Component::getCurrentlyFocusedComponent();
    if (mHelpWindow && (keyCode == juce::KeyPress::escapeKey || keyCode == juce::KeyPress::F1Key)
        && (focused == nullptr || focused == mHelpWindow.get() || mHelpWindow->isParentOf(focused))) {
        mHelpWindow.reset();
        if (isShowing()) grabKeyboardFocus();
        return true;
    }
    // R30 s1: a key a text box let through is still typing, never a shortcut.
    if (keystrokesBelongToText(focused, this)) return false;
    if (checkAndExitModes(keyCode)) return true;
    if (keyCode == juce::KeyPress::F1Key || key.getTextCharacter() == '?') {
        showHelpWindow();
        return true;
    }
    if (handleFileShortcuts(keyCode, key)) return true;
    if (handleUndoRedoShortcuts(keyCode, key)) return true;
    if (handleTransportShortcuts(keyCode, key)) return true;
    if (handleEditingShortcuts(keyCode, key)) return true;
    return handleMusicalTyping(keyCode);
}

bool MainComponent::keyStateChanged(bool isKeyDown) {
    if (!mMusicalTypingActive) return false;
    
    // Only handle key releases (isKeyDown is false). When a key goes down,
    // isKeyCurrentlyDown() might temporarily return false due to OS message dispatch latency,
    // which would cause notes to instantly cut off (clicking) and visual keys to not stay blue.
    if (isKeyDown) return false;

    std::vector<int> keysToRemove;
    for (auto const& [keyCode, pitch] : mActiveKeys) {
        if (!juce::KeyPress::isKeyCurrentlyDown(keyCode)) {
            mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOff(1, pitch, 0.0f));
            handleRecordNoteOff(pitch);
            mKeyboardState.noteOff(1, pitch, 0.0f);
            keysToRemove.push_back(keyCode);
        }
    }
    for (int key : keysToRemove) {
        mActiveKeys.erase(key);
    }
    return true;
}

void MainComponent::handleIncomingMidiMessage(juce::MidiInput* source, const juce::MidiMessage& message) {
    if (message.getRawDataSize() > 8) return;
    auto msgCopy = message;
    int deviceIndex = -1;
    if (source != nullptr) {
        const juce::ScopedLock sl (mMidiDeviceLock);
        for (int i = 0; i < mActiveMidiDevices.size(); ++i) {
            if (mActiveMidiDevices[i].identifier == source->getDeviceInfo().identifier) {
                deviceIndex = i;
                break;
            }
        }
    }
    
    // F57 s1: the channel the player sent survives. It used to be overwritten
    // with the device number, which is how live play learned the device; the
    // route number now carries both (AudioEngine::routeForMidiSource).
    const int sourceChannel = message.getChannel() > 0 ? message.getChannel() : 1;
    if (deviceIndex >= 0) {
        msgCopy.setChannel(mEngine.routeForMidiSource(deviceIndex, sourceChannel));
    }
    
    mMidiCollector.addMessageToQueue(msgCopy);
    
    if (!message.isActiveSense() && !message.isMidiClock()) {
        mMidiFlashTicks.store(5, std::memory_order_relaxed);
    }

    if (message.isNoteOn()) {
        mKeyboardState.noteOn(msgCopy.getChannel(), message.getNoteNumber(), message.getFloatVelocity());
        handleRecordNoteOn(message.getNoteNumber(), message.getFloatVelocity(), deviceIndex, 0.0, sourceChannel);
    } else if (message.isNoteOff()) {
        mKeyboardState.noteOff(msgCopy.getChannel(), message.getNoteNumber(), message.getFloatVelocity());
        handleRecordNoteOff(message.getNoteNumber(), deviceIndex, sourceChannel);
    }
}

bool MainComponent::handleSectionMouseDown(const juce::MouseEvent& event) {
    const float top = getTopBarHeight() + 30.0f;
    const auto pos = event.position;
    if (pos.x < arrangeLeftX() || pos.x > arrangeRightX()
        || pos.y < top || pos.y > top + kSectionLaneHeight) return false;
    const double beat = std::max(0.0, snapBeat(getBeatForX(pos.x)));
    constexpr float edge = 7.0f;
    for (auto it = mProject.sections.rbegin(); it != mProject.sections.rend(); ++it) {
        const float left = mTimelineTransform.getXForBeat(it->startBeat);
        const float right = mTimelineTransform.getXForBeat(it->startBeat + it->lengthBeats);
        if (pos.x < left || pos.x > right) continue;
        mActiveSectionId = it->id;
        if (event.mods.isPopupMenu()) { showSectionContextMenu(it->id, pos); return true; }
        mSectionGestureStartBeat = beat;
        mSectionGestureOriginalStart = it->startBeat;
        mSectionGestureOriginalLength = it->lengthBeats;
        mSectionPreviewStart = it->startBeat;
        mSectionPreviewLength = it->lengthBeats;
        if (std::abs(pos.x - left) <= edge) mIsResizingSectionStart = true;
        else if (std::abs(pos.x - right) <= edge) mIsResizingSectionEnd = true;
        else mIsMovingSection = true;
        selectRegionsInSection(it->id);
        repaint();
        return true;
    }
    mActiveSectionId.clear();
    if (event.mods.isPopupMenu()) {
        juce::PopupMenu menu; menu.addItem(1, "Add Section");
        juce::Component::SafePointer<MainComponent> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, beat](int result) {
            if (safeThis && result == 1) safeThis->executeCommandWithGUIFeedback(
                std::make_unique<AddSectionCommand>("Section", beat, 4.0));
        });
        return true;
    }
    mIsCreatingSection = true;
    mSectionGestureStartBeat = beat;
    mSectionPreviewStart = beat;
    mSectionPreviewLength = 0.25;
    repaint();
    return true;
}

void MainComponent::handleSectionMouseDrag(juce::Point<float> pos) {
    const double beat = std::max(0.0, snapBeat(getBeatForX(pos.x)));
    if (mIsCreatingSection) {
        mSectionPreviewStart = std::min(mSectionGestureStartBeat, beat);
        mSectionPreviewLength = std::max(0.25, std::abs(beat - mSectionGestureStartBeat));
    } else if (mIsMovingSection) {
        const double delta = beat - mSectionGestureStartBeat;
        mSectionPreviewStart = std::max(0.0, mSectionGestureOriginalStart + delta);
    } else if (mIsResizingSectionStart) {
        const double end = mSectionGestureOriginalStart + mSectionGestureOriginalLength;
        mSectionPreviewStart = std::clamp(beat, 0.0, end - 0.25);
        mSectionPreviewLength = end - mSectionPreviewStart;
    } else if (mIsResizingSectionEnd) {
        mSectionPreviewLength = std::max(0.25, beat - mSectionGestureOriginalStart);
    }
    repaint();
}

/** Track > Add Section. Sowily could not find how to start one, because the only ways were a
    drag or a right-click on a strip nothing labels. Four bars at the playhead; drag to adjust. */
void MainComponent::addSectionAtPlayhead() {
    constexpr double kNewSectionBeats = 16.0;
    const std::string id = "section_" + std::to_string(mProject.nextSectionId);
    const auto spot = findSectionSpot(mProject.sections, snapBeat(mEngine.getPlayheadBeats()), kNewSectionBeats);
    if (executeCommandWithGUIFeedback(std::make_unique<AddSectionCommand>("", spot.startBeat, spot.lengthBeats, id))) {
        mActiveSectionId = id;
        // N27: Sowily could not tell it had worked, so the window says where it went.
        mStatusBar.setStatus("Added a section at beat " + juce::String(spot.startBeat, 2) + ".",
                             MetalStatusBar::Severity::Ok);
    }
    repaint();
}

void MainComponent::handleSectionMouseUp() {
    const bool creating = mIsCreatingSection;
    const bool moving = mIsMovingSection;
    const bool resizing = mIsResizingSectionStart || mIsResizingSectionEnd;
    mIsCreatingSection = mIsMovingSection = mIsResizingSectionStart = mIsResizingSectionEnd = false;
    if (creating) {
        const std::string id = "section_" + std::to_string(mProject.nextSectionId);
        if (executeCommandWithGUIFeedback(std::make_unique<AddSectionCommand>(
                "Section", mSectionPreviewStart, mSectionPreviewLength, id))) mActiveSectionId = id;
    } else if (moving) {
        // F59 s2: a crossing region is asked about, never carried or cut silently.
        const double target = mSectionPreviewStart;
        const std::string id = mActiveSectionId;
        runSectionEdit(id, SectionEditKind::Move, {}, [id, target](CrossingPolicy policy) {
            return std::make_unique<MoveSectionCommand>(id, target, policy);
        });
    } else if (resizing) {
        executeCommandWithGUIFeedback(std::make_unique<ResizeSectionCommand>(
            mActiveSectionId, mSectionPreviewStart, mSectionPreviewLength));
    }
    repaint();
}

void MainComponent::selectRegionsInSection(const std::string& sectionId) {
    const auto* section = findArrangementSection(mProject, sectionId);
    if (!section) return;
    SelectionState selection;
    for (const auto& track : mProject.tracks) for (const auto& region : track.regions)
        if (beatIsInsideSection(region.startBeat, section->startBeat, section->lengthBeats)) {
            selection.selectedRegionIds.push_back(region.id);
            if (std::find(selection.selectedTrackIds.begin(), selection.selectedTrackIds.end(), track.id)
                == selection.selectedTrackIds.end()) selection.selectedTrackIds.push_back(track.id);
        }
    mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(selection), mProject);
}

void MainComponent::showSectionContextMenu(const std::string& sectionId, juce::Point<float>) {
    const auto* section = findArrangementSection(mProject, sectionId);
    if (!section) return;
    // F59 s2: each moving item says what it moves BEFORE it is chosen (the preview).
    std::string previousId, nextId, afterNextId;
    for (size_t i = 0; i < mProject.sections.size(); ++i) if (mProject.sections[i].id == sectionId) {
        if (i > 0) previousId = mProject.sections[i - 1].id;
        if (i + 1 < mProject.sections.size()) nextId = mProject.sections[i + 1].id;
        if (i + 2 < mProject.sections.size()) afterNextId = mProject.sections[i + 2].id;
    }
    auto withScope = [](const char* label, const std::string& scope) {
        return juce::String::fromUTF8(label) + (scope.empty() ? juce::String() : juce::String::fromUTF8(" — ") + juce::String(scope));
    };
    juce::PopupMenu menu;
    menu.addItem(1, "Rename Section");
    menu.addItem(2, withScope("Duplicate Section", sectionEditScope(sectionId, SectionEditKind::Duplicate, {})));
    if (!previousId.empty())
        menu.addItem(7, withScope("Move Earlier", sectionEditScope(sectionId, SectionEditKind::Reorder, previousId)));
    if (!nextId.empty())
        menu.addItem(8, withScope("Move Later", sectionEditScope(sectionId, SectionEditKind::Reorder, afterNextId)));
    menu.addItem(3, "Select All In Section");
    menu.addItem(4, juce::String::fromUTF8("Move Section To Beat..."));
    if (mProject.sectionDeleteChoiceRemembered) menu.addItem(5, "Delete Section");
    else {
        menu.addItem(5, juce::String::fromUTF8("Delete Section — Keep Contents"));
        menu.addItem(6, juce::String::fromUTF8("Delete Section — Delete Items Starting Inside And Close Gap"));
    }
    juce::Component::SafePointer<MainComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options(), [safeThis, sectionId, previousId, afterNextId](int result) {
        if (safeThis && result != 0) safeThis->handleSectionMenuResult(result, sectionId, previousId, afterNextId);
    });
}

/**
 * What choosing an item from a section's menu does once the popup closes
 * (F59 s3: a method, like handleRegionMenuResultExtended, so the control check
 * can choose an item without a popup). `previousId`/`afterNextId` are the
 * neighbours the menu offered Move Earlier / Move Later against.
 */
void MainComponent::handleSectionMenuResult(int result, const std::string& sectionId, const std::string& previousId,
                                            const std::string& afterNextId) {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    if (result == 1) {
        const auto* current = findArrangementSection(safeThis->mProject, sectionId); if (!current) return;
        auto* alert = new juce::AlertWindow("Rename Section", "Name this song section.", juce::AlertWindow::NoIcon);
        alert->addTextEditor("name", current->name, "Name:"); alert->addButton("Rename", 1); alert->addButton("Cancel", 0);
        alert->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, alert, sectionId](int choice) {
            if (safeThis && choice == 1) safeThis->executeCommandWithGUIFeedback(
                std::make_unique<RenameSectionCommand>(sectionId, alert->getTextEditorContents("name").toStdString()));
        }), true);
    } else if (result == 2) {
        safeThis->runSectionEdit(sectionId, SectionEditKind::Duplicate, {}, [sectionId](CrossingPolicy policy) {
            return std::make_unique<InsertSectionCopyCommand>(sectionId, policy);
        });
    } else if (result == 7 || result == 8) {
        const auto before = result == 7 ? previousId : afterNextId; // "" = to the end
        safeThis->runSectionEdit(sectionId, SectionEditKind::Reorder, before, [sectionId, before](CrossingPolicy policy) {
            return std::make_unique<ReorderSectionCommand>(sectionId, before, policy);
        });
    }
    else if (result == 3) safeThis->selectRegionsInSection(sectionId);
    else if (result == 4) {
        const auto* current = findArrangementSection(safeThis->mProject, sectionId); if (!current) return;
        auto* alert = new juce::AlertWindow("Move Section", "Enter the new start beat.", juce::AlertWindow::NoIcon);
        alert->addTextEditor("start", juce::String(current->startBeat), "Start beat:");
        alert->addButton("Move", 1); alert->addButton("Cancel", 0);
        alert->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, alert, sectionId](int choice) {
            if (!safeThis || choice != 1) return;
            const double target = alert->getTextEditorContents("start").getDoubleValue();
            safeThis->runSectionEdit(sectionId, SectionEditKind::Move, {}, [sectionId, target](CrossingPolicy policy) {
                return std::make_unique<MoveSectionCommand>(sectionId, target, policy);
            });
        }), true);
    } else if (result == 5) {
        const bool contents = safeThis->mProject.sectionDeleteChoiceRemembered && safeThis->mProject.deleteSectionContentsOnDelete;
        if (!contents) safeThis->executeCommandWithGUIFeedback(std::make_unique<DeleteSectionCommand>(sectionId, false));
        else safeThis->runSectionEdit(sectionId, SectionEditKind::Delete, {}, [sectionId](CrossingPolicy policy) {
            return std::make_unique<DeleteSectionCommand>(sectionId, true, policy);
        });
    }
    else if (result == 6) safeThis->runSectionEdit(sectionId, SectionEditKind::Delete, {}, [sectionId](CrossingPolicy policy) {
        return std::make_unique<DeleteSectionCommand>(sectionId, true, policy);
    });
    safeThis->repaint();
}


/** "2 tracks, 6 regions" -- what a section edit would move, said before it happens. */
std::string MainComponent::sectionEditScope(const std::string& sectionId, SectionEditKind kind,
                                            const std::string& beforeId) const {
    std::vector<double> boundaries; bool ripple = false; std::string error;
    if (!sectionEditBoundaries(mProject, sectionId, kind, beforeId, boundaries, ripple, error)) return {};
    const auto p = previewSectionEdit(mProject, boundaries, ripple);
    std::string text = std::to_string(p.trackIds.size()) + (p.trackIds.size() == 1 ? " track, " : " tracks, ")
        + std::to_string(p.regionIds.size()) + (p.regionIds.size() == 1 ? " region" : " regions");
    if (!p.crossingRegionIds.empty()) text += ", " + std::to_string(p.crossingRegionIds.size()) + " crossing an edge";
    return text;
}

/**
 * Runs a section edit. When nothing crosses a section edge it simply runs. When
 * something does, it asks once -- split there, move whole, or cancel -- naming
 * the regions, because cutting someone's region is never decided silently.
 * `make` builds the command for the chosen policy.
 */
void MainComponent::runSectionEdit(const std::string& sectionId, SectionEditKind kind, const std::string& beforeId,
                                   std::function<std::unique_ptr<Command>(CrossingPolicy)> make) {
    std::vector<double> boundaries; bool ripple = false; std::string error;
    if (!sectionEditBoundaries(mProject, sectionId, kind, beforeId, boundaries, ripple, error)) { flashWarning(error); return; }
    const auto preview = previewSectionEdit(mProject, boundaries, ripple);
    if (preview.crossingRegionIds.empty()) { executeCommandWithGUIFeedback(make(CrossingPolicy::Refuse)); repaint(); return; }
    juce::String names;
    for (const auto& id : preview.crossingRegionIds)
        if (auto [t, r] = findRegion(mProject, id); r) names << (names.isEmpty() ? "" : ", ") << (r->name.empty() ? id : r->name) << " (" << t->name << ")";
    auto* alert = new juce::AlertWindow("Regions cross a section edge",
        "These regions run across the edge of what is moving: " + names + ".", juce::AlertWindow::QuestionIcon);
    alert->addButton("Split at section edges", 1);
    alert->addButton("Keep each with its start", 2);
    alert->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> safeThis(this);
    alert->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, make](int choice) {
        if (!safeThis || choice == 0) return;
        safeThis->executeCommandWithGUIFeedback(make(choice == 1 ? CrossingPolicy::SplitAtBoundaries : CrossingPolicy::KeepWithStart));
        safeThis->repaint();
    }), true);
}

std::vector<std::string> MainComponent::regionIdsForAction() const {
    if (!mProject.selection.selectedRegionIds.empty()) return mProject.selection.selectedRegionIds;
    return mActiveRegionId.empty() ? std::vector<std::string>{} : std::vector<std::string>{mActiveRegionId};
}

bool MainComponent::moveSelectedRegions(double deltaBeats) {
    std::vector<BatchMoveRegionsCommand::RegionMove> moves;
    for (const auto& id : regionIdsForAction()) moves.push_back({id, deltaBeats});
    return executeCommandWithGUIFeedback(std::make_unique<BatchMoveRegionsCommand>(std::move(moves)));
}

void MainComponent::updateRubberBandSelection() {
    auto box = juce::Rectangle<float>::leftTopRightBottom(
        std::min(mRubberBandStart.x, mRubberBandCurrent.x), std::min(mRubberBandStart.y, mRubberBandCurrent.y),
        std::max(mRubberBandStart.x, mRubberBandCurrent.x), std::max(mRubberBandStart.y, mRubberBandCurrent.y));
    SelectionState selection;
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        const auto& track = mProject.tracks[i];
        for (const auto& region : track.regions) {
            juce::Rectangle<float> regionRect(mTimelineTransform.getXForBeat(region.startBeat),
                yPosForTrackIndex(static_cast<int>(i)) + 4.0f,
                mTimelineTransform.getWidthForBeats(region.lengthBeats), track.rowHeight - 13.0f);
            if (box.intersects(regionRect)) {
                selection.selectedRegionIds.push_back(region.id);
                if (std::find(selection.selectedTrackIds.begin(), selection.selectedTrackIds.end(), track.id)
                    == selection.selectedTrackIds.end()) selection.selectedTrackIds.push_back(track.id);
            }
        }
    }
    mProject.selection = std::move(selection);
}

void MainComponent::mouseDown(const juce::MouseEvent& event) {
    grabKeyboardFocus();
    auto pos = event.position;

    // Check click on scrollbar
    float maxScroll = maxVerticalScroll();
    if (maxScroll > 0.0f) {
        float trackAreaTop = arrangeRowsTopY();
        float trackAreaHeight = static_cast<float>(getHeight()) - trackAreaTop;
        float barRightX = arrangeRightX() - 6.0f;
        float barLeftX = arrangeLeftX() - 7.0f;
        
        bool onRightBar = (pos.x >= barRightX - 4.0f && pos.x <= barRightX + 8.0f);
        bool onLeftBar = (pos.x >= barLeftX - 4.0f && pos.x <= barLeftX + 8.0f);
        
        if ((onRightBar || onLeftBar) && pos.y >= trackAreaTop && pos.y <= trackAreaTop + trackAreaHeight) {
            float contentHeight = totalTracksContentHeight();
            float thumbHeight = std::max(20.0f, trackAreaHeight * (trackAreaHeight / contentHeight));
            float thumbY = trackAreaTop + (mVerticalScrollY / maxScroll) * (trackAreaHeight - thumbHeight);
            
            if (pos.y >= thumbY && pos.y <= thumbY + thumbHeight) {
                mIsDraggingScrollbar = true;
                mScrollbarDragStartY = pos.y;
                mScrollbarDragStartScrollY = mVerticalScrollY;
            } else {
                if (pos.y < thumbY) {
                    mVerticalScrollY = std::clamp(mVerticalScrollY - trackAreaHeight, 0.0f, maxScroll);
                } else {
                    mVerticalScrollY = std::clamp(mVerticalScrollY + trackAreaHeight, 0.0f, maxScroll);
                }
                repaint();
            }
            return;
        }
    }
    
    // Check click on ruler
    float topBarHeight = getTopBarHeight();
    if (pos.y >= topBarHeight && pos.y <= topBarHeight + 30.0f && pos.x >= arrangeLeftX()) {
        double beat = getBeatForX(pos.x);
        if (beat >= 0.0) {
            // R30 s1 (A30-02): the ruler seeks. It edits a cycle or punch range
            // ONLY while Playback > Edit Cycle/Punch Range is ticked -- modifier
            // keys and which half of the strip was hit no longer choose a range.
            beginRulerRangeDrag(pos.x, beat);
            mIsScrubbingRuler = true;
            mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, beat), mProject);
            repaint();
            return;
        }
    }

    if (handleSectionMouseDown(event)) return;
    
    // Check click on a row's bottom-edge resize handle before anything else
    // in the track area, so it always wins over the arm button / region hit
    // tests for the few pixels it occupies.
    if (startTrackResizeDrag(pos)) {
        return;
    }

    // M2.5 Task 5: the painted-header arm-dot, color-swatch and header-select/
    // context-menu hit-tests that used to live here (hardcoded armX=235,
    // swatchX=258, and the pos.x < timelineStartX header band) are GONE. The
    // track header is now a real TrackHeaderComponent tile in the left column
    // (Task 3) that owns arm/mute/solo/select/rename/color via its own child
    // controls and mouseDown (onArmToggled/onColorSwatch/onSelect/onRename).
    // Re-aiming those dead coords would only mis-fire on invisible targets, so
    // they are deleted rather than re-pointed.

    if (mAutomationMode) {
        // F68: points on track rows and the master row (MainComponentAutomation.cpp)
        if (handleAutomationMouseDown(event)) return;

        // 2. Otherwise, check click on tracks (to select the track)
        auto* track = getTrackAtPosition(pos);
        if (track) {
            setActiveTrack(track->id);
            mActiveRegionId = ""; // deselect region
            repaint();
            return;
        }
    } else {
        if (hitTestAndSelectRegion(pos, event)) {
            repaint();
            return;
        }
    }

    if (event.mods.isPopupMenu()) {
        juce::PopupMenu menu;
        // 2026-10-07: an AI ability no installed service offers is shown, greyed, with why.
        menu.addItem(1, aiMenuLabel("Suggest Part (AI)", "suggest_part"), aiCapabilityRefusal("suggest_part").empty());
        menu.addItem(2, aiMenuLabel("Critique Range (AI)", "critique_range"), aiCapabilityRefusal("critique_range").empty());
        menu.addItem(3, "Assistance budget...");
        menu.addItem(4, "Double Take");
        menu.addItem(5, "Add Harmony");
        menu.addItem(6, "Stack This");
        menu.addItem(7, "Discuss this selection...");
        menu.addItem(8, "Review musical options...");
        menu.addItem(9, "Explore musical options...");

        juce::PopupMenu voiceSubMenu;
        voiceSubMenu.addItem(10, "Default (Track Voice)");
        voiceSubMenu.addItem(11, "vocal_lead");
        voiceSubMenu.addItem(12, "vocal_soprano");
        voiceSubMenu.addItem(13, "vocal_alto");
        voiceSubMenu.addItem(14, "vocal_tenor");
        voiceSubMenu.addItem(15, "vocal_bass");
        menu.addSubMenu("Voice for this region", voiceSubMenu);

        std::string trkId = mActiveTrackId;
        std::string regId = mActiveRegionId;
        auto [selectedTrack, selectedRegion] = findRegion(mProject, regId);
        if (selectedTrack == nullptr || selectedRegion == nullptr || selectedTrack->id != trkId) regId.clear();
        if (const auto* laneTrack = findTrack(mProject, trkId)) {   // F59: Lock where people right-click
            menu.addSeparator();
            menu.addItem(90, "Lock Edits on This Track", true, laneTrack->editLocked);
        }
        
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(this), [this, trkId, regId](int result) {
            if (result == 1) {
                executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "suggest_part", trkId, 0.0, 16.0));
            } else if (result == 2) {
                executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "critique_range", trkId, 0.0, 16.0));
            } else if (result == 90) {
                toggleTrackEditLock(trkId);
            } else if (result == 3) {
                promptServiceBudgetDialog();
            } else if (result == 7) {
                promptCollaborationContext();
            } else if (result == 8) {
                showCollaborationWindow();
            } else if (result == 9) {
                showExploreWindow();
            } else if ((result == 4 || result == 6 || (result >= 10 && result <= 15)) && regId.empty()) {
                mFlashMessage = "Select a region before using this command.";
                mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
                mFlashMessageTicks = 80;
            } else if (result == 4) {
                confirmDoubleTake(regId);
            } else if (result == 5 && !trkId.empty()) {
                executeCommandWithGUIFeedback(std::make_unique<AddShadowVoiceCommand>(trkId));
            } else if (result == 6 && !trkId.empty()) {
                confirmDoubleTake(regId, trkId, true);
            } else if (result >= 10 && result <= 15 && !regId.empty()) {
                std::string selectedVoice = "";
                if (result == 11) selectedVoice = "vocal_lead";
                else if (result == 12) selectedVoice = "vocal_soprano";
                else if (result == 13) selectedVoice = "vocal_alto";
                else if (result == 14) selectedVoice = "vocal_tenor";
                else if (result == 15) selectedVoice = "vocal_bass";
                executeCommandWithGUIFeedback(std::make_unique<SetRegionVoiceCommand>(regId, selectedVoice));
            }
        });
        return;
    }
}

void MainComponent::promptServiceBudgetDialog() {
    auto alert = std::make_unique<juce::AlertWindow>(
        "Assistance Budget",
        "Set maximum AI service request ceiling for this project (0 = unlimited):",
        juce::AlertWindow::QuestionIcon);
    alert->addTextEditor("budget", juce::String(mProject.serviceBudget), "Ceiling:");
    alert->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey));
    alert->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    // ONE owner. enterModalState(..., true) makes JUCE delete the window when it closes,
    // so the callback must only borrow it. It used to OWN it too (a unique_ptr moved
    // into the callback): closing the dialog deleted the window twice and crashed
    // Tocco -- Sowily, 2026-10-07: "I set it to 5 and boom. Gone."
    auto* dialog = alert.get();
    alert->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog](int result) {
        if (result != 1) return;
        const int newBudget = dialog->getTextEditorContents("budget").getIntValue();
        executeCommandWithGUIFeedback(std::make_unique<SetServiceBudgetCommand>(newBudget));
    }), true);
    alert.release(); // JUCE owns it from here (deleteWhenDismissed)
}

void MainComponent::confirmDoubleTake(const std::string& regionId, const std::string& trackId, bool stackPart) {
    constexpr int cost = 2;
    if (mProject.serviceBudget > 0 && mProject.serviceBudget < cost) {
        mFlashMessage = "Double Take requires 2 generation credits; the project ceiling is "
            + juce::String(mProject.serviceBudget) + ".";
        mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
        mFlashMessageTicks = 80;
        return;
    }
    const juce::String action = stackPart ? "Stack This" : "Double Take";
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::QuestionIcon)
            .withTitle(action + juce::String::fromUTF8(" — cost preview"))
            .withMessage("This queues two generated performances for 2 credits. "
                         "Width: 20 ms timing spread and 8 cents pitch spread.")
            .withButton("Generate")
            .withButton("Cancel"),
        [this, regionId, trackId, stackPart](int result) {
            if (result != 1) return;
            if (stackPart) {
                executeCommandWithGUIFeedback(std::make_unique<StackPartCommand>(trackId, regionId));
            } else {
                executeCommandWithGUIFeedback(std::make_unique<DoubleTakeCommand>(regionId));
            }
        });
}

// "Listen"
void MainComponent::toggleListenPanel() {
    auto cmd = std::make_unique<ShowListenPanelCommand>(!mListenPanelVisible);
    cmd->execute(mProject);
    if (mListenPanel != nullptr) {
        mListenPanelVisible = !mListenPanelVisible;
        mListenPanel->setVisible(mListenPanelVisible);
        resized();
    }
}

void MainComponent::toggleRecording() {
    bool wasRecording = mEngine.isRecording();
    if (!wasRecording) {
        // R30 s2: the audition ends inside the command, only once Record really starts -- a refused
        // Record used to silence a loop it never interrupted.
        // R30 s1 (A30-01): this used to ARM the selected audio track when
        // nothing was armed, so one press of R could open the microphone on a
        // track nobody chose. Now nothing is armed for you. The refusal is
        // asked here, before the Save dialog below, so nobody is asked to save
        // a song only to be told there was nothing to record into.
        const std::string refusal = recordRefusalReason(mProject);
        if (!refusal.empty()) {
            showFlash(refusal, MetalStatusBar::Severity::Warn);
            return;
        }
    }
    
    if (!wasRecording && mProject.projectFilePath.empty()) {
        saveProjectAs();
        // "Could Not Start Recording"
        // "Save the project before recording"
        mStatusBar.setStatus("Save project before recording", MetalStatusBar::Severity::Warn);
        return;
    }
    
    if (!mUndoStack.executeDirect(std::make_unique<ToggleRecordingCommand>(mEngine), mProject)) {
        std::string errStr = mUndoStack.getLastErrorMsg();
        if (errStr.empty()) errStr = "Recording refused";
        mStatusBar.setStatus("Record refused: " + errStr, MetalStatusBar::Severity::Error);
        return;
    }
    
    if (wasRecording) {
        stopRecordingAndCommit();
    } else {
        const double startBeat = mProject.punchEnabled
            ? mProject.punchInBeat
            : mEngine.getRecordingStartBeat();
        if (mProject.countInEnabled) {
            mFlashMessage = "Count-in: " + juce::String(mProject.countInBars)
                + (mProject.countInBars == 1 ? " bar. " : " bars. ")
                + "Recording starts at beat " + juce::String(startBeat, 2)
                + (mProject.punchEnabled ? " (Punch is ON)." : ".");
        } else if (mProject.punchEnabled) {
            mFlashMessage = "Punch is ON: recording starts at beat "
                + juce::String(startBeat, 2) + " after "
                + juce::String(mProject.preRollBeats, 2) + " beats of pre-roll.";
        } else {
            mFlashMessage = "Recording from beat " + juce::String(startBeat, 2) + ".";
        }
        // R30 s1: say WHAT is being recorded, so a take can never start unnoticed
        // on a track someone forgot was armed.
        mFlashMessage += " Recording into: "
            + juce::String::fromUTF8(describeRecordTargets(armedRecordTargets(mProject)).c_str()) + ".";
        mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
        mFlashMessageTicks = 80;
    }
}

void MainComponent::showFlash(const juce::String& text, MetalStatusBar::Severity severity) {
    mFlashMessage = text;
    mFlashMessageSeverity = severity;
    mFlashMessageTicks = 80;
    mStatusBar.setStatus(text, severity);   // at once, not on the next timer tick
}

/** The line the status bar holds for the whole take (R30 s1).
    Inputs: engine + song. Output: "" when not recording. Side effects: none.
    The clock counts samples a take writer ACCEPTED, so during count-in or
    pre-roll it says "waiting", never a running time over an empty file. A
    MIDI-only take has no writer; its clock is the song time since the
    recording point, which is what the MIDI capture keeps. */
juce::String MainComponent::previewIndicatorText() const {
    return juce::String::fromUTF8(previewSentence(mEngine.previews().state()).c_str());
}

juce::String MainComponent::recordingIndicatorText() const {
    if (!mEngine.isRecording()) return {};
    const auto targets = armedRecordTargets(mProject);
    const juce::String who = juce::String::fromUTF8(describeRecordTargets(targets).c_str());
    const bool anyAudio = std::any_of(mProject.tracks.begin(), mProject.tracks.end(),
        [](const Track& t) { return t.isArmed && t.type == TrackType::Audio; });
    double seconds = 0.0;
    if (anyAudio) {
        const double sr = mEngine.getSampleRate();
        if (sr > 0.0) seconds = static_cast<double>(mEngine.getCapturedSamplesThisTake()) / sr;
    } else {
        const double from = mEngine.getRecordingStartBeat();
        const double now = mEngine.getPlayheadBeats();
        if (now > from) seconds = mEngine.getTimeConverter().beatsToSecondsSpan(from, now);
    }
    if (seconds <= 0.0) {
        return juce::String::fromUTF8("\xe2\x97\x8f REC  waiting for the recording point  -  ") + who;
    }
    const int whole = static_cast<int>(seconds);
    const juce::String clock = juce::String(whole / 60) + ":" + juce::String(whole % 60).paddedLeft('0', 2);
    return juce::String::fromUTF8("\xe2\x97\x8f REC ") + clock + "  -  " + who;
}

bool MainComponent::keystrokesBelongToText(const juce::Component* focused, const juce::Component* self) {
    // A text box that let a key fall through (read-only, or a key it doesn't
    // use) must still not turn "r" into Record while someone is typing.
    return focused != nullptr && focused != self
        && dynamic_cast<const juce::TextEditor*>(focused) != nullptr;
}

void MainComponent::stopRecordingAndCommit() {
    std::vector<AudioEngine::RecordedAudioFile> recordedAudioFiles;
    mEngine.stopAudioRecording(recordedAudioFiles);
    
    std::vector<RecordedMidiNote> recordedMidiNotes;
    mEngine.stopMidiRecording(recordedMidiNotes);
    
    if (CommitRecordingCommand::hasSomethingToReport(recordedMidiNotes, recordedAudioFiles, mEngine)) {
        // "Finalising take" (P4's reachability marker for this commit path).
        // F57 s2: through the feedback path. This used to discard the commit's
        // message AND its error, so a take that failed to land said nothing.
        const bool kept = executeCommandWithGUIFeedback(
            std::make_unique<CommitRecordingCommand>(recordedMidiNotes, recordedAudioFiles, &mEngine));
        // A silent or cut-short take is something to check, not a success:
        // amber, and long enough to read.
        if (kept && CommitRecordingCommand::messageNeedsAttention(mUndoStack.getLastResultMessage())) {
            mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
            mFlashMessageTicks = 80;
        }
    }
}

void MainComponent::offerInterruptedTakes() {
    if (MusiqueBox::gIsHeadlessTesting) return;   // no dialogs under test; the agent tools cover it
    auto takes = interruptedTakesForSong(mProject);
    if (takes.empty()) return;
    juce::String list;
    for (const auto& take : takes) {
        const std::string name = take.marker.trackName.empty() ? take.marker.trackId : take.marker.trackName;
        list << "\n    " << juce::String(name) << "  "
             << (take.passes.empty() ? juce::String(take.problem) : juce::String(minutesSeconds(take.totalSeconds())));
    }
    const juce::String message = "Tocco found " + juce::String(static_cast<int>(takes.size()))
        + " take(s) that were still recording when it closed:" + list
        + "\n\nAdd them to the song as new takes? Each is added from a repaired copy; "
          "the original files are not changed. Nothing will be armed or recorded.";
    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::QuestionIcon)
            .withTitle("Takes Still Recording When Tocco Closed")
            .withMessage(message)
            .withButton("Add to song")
            .withButton("Not now")
            .withButton("Leave them out"),
        [this, takes](int result) { answerInterruptedTakes(result, takes); });
}

void MainComponent::answerInterruptedTakes(int choice, const std::vector<InterruptedTake>& takes) {
    if (choice == 1) {
        // Through the feedback path: success or a refusal both show their sentence.
        executeCommandWithGUIFeedback(std::make_unique<RecoverInterruptedTakesCommand>(takes, &mEngine));
    } else if (choice == 3) {
        mFlashMessage = juce::String(leaveInterruptedTakesOut(takes));
        mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
        mFlashMessageTicks = 80;
    }
    // "Not now" (2) or closed: nothing changes; they are offered again next time.
}

void MainComponent::handleRecordNoteOn(int pitch, float velocity, int sourceDeviceIndex, double pitchOffsetCents, int channel) {
    mEngine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(channel, pitch, velocity), sourceDeviceIndex, pitchOffsetCents);
}

void MainComponent::handleRecordNoteOff(int pitch, int sourceDeviceIndex, int channel) {
    mEngine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(channel, pitch), sourceDeviceIndex);
}

void MainComponent::showAudioSettings() {
    if (mDeviceManager == nullptr) return;
    auto* selector = new juce::AudioDeviceSelectorComponent(
        *mDeviceManager, 
        0, 256, // min/max inputs
        0, 256, // min/max outputs
        true, true, // midi options
        false, false // stereo pair, advanced options
    );
    selector->setSize(500, 450);
    
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(selector);
    options.dialogTitle = "Audio Device Settings";
    options.dialogBackgroundColour = juce::Colour(0xff12131a);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    
    options.launchAsync();
}

bool MainComponent::tracksListChanged() {
    if (mProject.tracks.size() != mTrackMixerControls.size()) return true;
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        if (mProject.tracks[i].id != mTrackMixerControls[i].trackId) return true;
    }
    return false;
}

void MainComponent::createVolumePanSliders(TrackMixerControls& ctrl, const Track& track) {
    ctrl.panSlider = std::make_unique<juce::Slider>();
    ctrl.panSlider->setSliderStyle(juce::Slider::LinearHorizontal);
    ctrl.panSlider->setRange(-1.0, 1.0, 0.01);
    ctrl.panSlider->setValue(track.pan, juce::dontSendNotification);
    ctrl.panSlider->addListener(this);
    ctrl.panSlider->setDoubleClickReturnValue(true, 0.0);
    ctrl.panSlider->setScrollWheelEnabled(true);
    ctrl.panSlider->setTooltip("Track pan");
    addAndMakeVisible(*ctrl.panSlider);
}

void MainComponent::createInsertList(TrackMixerControls& ctrl, const Track& track) {
    ctrl.insertList = std::make_unique<InsertSlotListComponent>();
    ctrl.insertList->setInserts(track.inserts);
    wireInsertList(*ctrl.insertList, track.id);
    addAndMakeVisible(*ctrl.insertList);
}

/**
 * What clicking a slot in an insert list means -- for a track, or for the master.
 *
 * F33c s1 rule 1: these four callbacks used to look the destination up with
 * findTrack, which is why they could never have served the master. They resolve
 * a CHAIN now, so the master column and a track column run the same code and
 * cannot drift into behaving differently.
 */
void MainComponent::wireInsertList(InsertSlotListComponent& list, const std::string& destinationId) {
    list.onBypassToggled = [this, destinationId](int slotIdx, bool nextBypass) {
        auto* chain = resolveInsertChain(mProject, destinationId);
        if (chain == nullptr || slotIdx < 0 || slotIdx >= static_cast<int>(chain->size())) return;
        std::string fxId = (*chain)[static_cast<size_t>(slotIdx)].id;
        mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
            mEngine, destinationId, fxId, "bypassed", nextBypass ? 1.0f : 0.0f), mProject);
        syncMixerUiToState();
    };

    list.onRemoveClicked = [this, destinationId](int slotIdx) {
        auto* chain = resolveInsertChain(mProject, destinationId);
        if (chain == nullptr || slotIdx < 0 || slotIdx >= static_cast<int>(chain->size())) return;
        std::string fxId = (*chain)[static_cast<size_t>(slotIdx)].id;
        closePluginEditor(destinationId, fxId);
        mUndoStack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(
            mEngine, destinationId, fxId), mProject);
        syncMixerUiToState();
    };

    list.onMoveClicked = [this, destinationId](int slotIdx, int targetIdx) {
        auto* chain = resolveInsertChain(mProject, destinationId);
        if (chain == nullptr || slotIdx < 0 || slotIdx >= static_cast<int>(chain->size())) return;
        std::string fxId = (*chain)[static_cast<size_t>(slotIdx)].id;
        mUndoStack.executeCommand(std::make_unique<MoveInsertEffectCommand>(
            mEngine, destinationId, fxId, targetIdx), mProject);
        syncMixerUiToState();
    };

    list.onSlotClicked = [this, destinationId](int slotIdx) {
        auto* chain = resolveInsertChain(mProject, destinationId);
        if (chain == nullptr || slotIdx < 0 || slotIdx >= static_cast<int>(chain->size())) return;
        const auto& fx = (*chain)[static_cast<size_t>(slotIdx)];
        if (fx.type == EffectType::VstPlugin) openPluginEditor(destinationId, fx.id);
        else openBuiltInInsertEditor(destinationId, fx.id);
    };

    list.onAddClicked = [this, destinationId](juce::Component* target) {
        showInsertPickerMenu(destinationId, target);
    };
}

/** The master strip's insert list and the preset button beside it. Built before
    MixerPanel so the panel can adopt them in its constructor like every other
    master widget. */
void MainComponent::createMasterInsertList() {
    mMasterInsertList = std::make_unique<InsertSlotListComponent>();
    mMasterInsertList->setInserts(mProject.masterInserts);
    wireInsertList(*mMasterInsertList, kMasterDestinationId);
    mMasterPresetButton.getProperties().set("metalStyle", "chip");
    mMasterPresetButton.setTooltip("Apply a saved master chain to the master bus");
    mMasterPresetButton.onClick = [this] { showMasterPresetMenu(&mMasterPresetButton); };
}

/** Every master_*.json in assets/channel_strips, offered by the display name
    inside the file. F33c s1 rule 5: a command with no caller is not a feature,
    and this is ApplyMasterPresetCommand's caller. */
std::vector<std::pair<std::string, std::string>> MainComponent::findMasterPresets() const {
    std::vector<std::pair<std::string, std::string>> presets; // shown name, file stem
    juce::File dir = resolveChannelStripPresetFile(mProject, "master_gentle_glue").getParentDirectory();
    if (!dir.isDirectory()) return presets;
    for (const auto& f : dir.findChildFiles(juce::File::findFiles, false, "master_*.json")) {
        std::string stem = f.getFileNameWithoutExtension().toStdString();
        std::string shown = stem;
        // Hold the var: getDynamicObject() returns a pointer into it, and a
        // temporary would be gone before the next line reads through it.
        juce::var parsed = juce::JSON::parse(f);
        if (auto* obj = parsed.getDynamicObject()) {
            if (obj->hasProperty("name")) shown = obj->getProperty("name").toString().toStdString();
        }
        presets.push_back({shown, stem});
    }
    return presets;
}

void MainComponent::showMasterPresetMenu(juce::Component* targetComponent) {
    auto presets = findMasterPresets();
    juce::PopupMenu menu;
    menu.addSectionHeader("Master Preset");
    if (presets.empty()) {
        // An honest empty state, not a menu that does nothing when clicked
        // (CONVENTIONS.md 3, No Fabricated Fallbacks).
        menu.addItem(1, "No master presets in assets/channel_strips", false, false);
    } else {
        for (size_t i = 0; i < presets.size(); ++i) {
            menu.addItem(static_cast<int>(i + 1), juce::String(presets[i].first));
        }
    }
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(targetComponent),
        [this, presets](int result) {
            if (result <= 0 || static_cast<size_t>(result) > presets.size()) return;
            executeCommandWithGUIFeedback(std::make_unique<ApplyMasterPresetCommand>(
                mEngine, presets[static_cast<size_t>(result - 1)].second));
            syncMixerUiToState();
        });
}

void MainComponent::showInsertPickerMenu(const std::string& trackId, juce::Component* targetComponent) {
    // trackId may be "master" (F33c s1 rule 1); AddInsertEffectCommand resolves it.
    juce::PopupMenu menu;
    menu.addSectionHeader("Built-in Effects");
    menu.addItem(1, "EQ");
    menu.addItem(2, "Compressor");
    menu.addItem(3, "Reverb");
    menu.addItem(4, "Delay");
    menu.addItem(5, "Chorus");
    menu.addItem(6, "Limiter");
    menu.addItem(7, "Amp Simulator");
    menu.addItem(8, "Pedalboard");
    menu.addItem(9, "Noise Gate");
    menu.addItem(10, "De-Esser");
    menu.addItem(11, "Saturation");
    menu.addItem(12, "Stereo Width");
    menu.addItem(13, "Pitch Shift");
    menu.addItem(14, "Modulation Delay");

    // F39c sitting 2: insert presets use the same on-disk channel-strip JSON
    // loader as full strip presets. Nothing about a preset is compiled here.
    struct InsertPresetItem { std::string name; juce::File file; EffectType type; };
    std::vector<InsertPresetItem> insertPresets;
    juce::PopupMenu ampPresets;
    juce::PopupMenu otherEffectPresets;
    for (const auto& info : getAvailableEffectPresets(mProject.projectFilePath)) {
        InsertEffect presetEffect;
        if (!parseSingleEffectPresetFile(info.file, presetEffect)) continue;
        const int itemId = 1000 + static_cast<int>(insertPresets.size());
        insertPresets.push_back({info.name, info.file, presetEffect.type});
        if (presetEffect.type == EffectType::AmpSim) ampPresets.addItem(itemId, info.name);
        else otherEffectPresets.addItem(itemId, info.name);
    }
    menu.addSubMenu("Amp Presets", ampPresets, ampPresets.getNumItems() > 0);
    menu.addSubMenu("Effect Presets", otherEffectPresets, otherEffectPresets.getNumItems() > 0);

    auto scannedPlugins = mEngine.getScannedPluginsVar();
    struct PluginItem {
        std::string name;
        std::string path;
    };
    std::vector<PluginItem> vstEffects;

    for (const auto& var : scannedPlugins) {
        if (auto* obj = var.getDynamicObject()) {
            bool isInst = static_cast<bool>(obj->getProperty("is_instrument"));
            if (!isInst && shouldShowPlugin(var)) {
                std::string name = obj->getProperty("name").toString().toStdString();
                std::string path = obj->getProperty("path").toString().toStdString();
                vstEffects.push_back({ name, path });
            }
        }
    }

    if (!vstEffects.empty()) {
        menu.addSectionHeader("VST3 Effects");
        for (size_t i = 0; i < vstEffects.size(); ++i) {
            menu.addItem(static_cast<int>(20 + i), juce::String(vstEffects[i].name));
        }
    }

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(targetComponent), [this, trackId, vstEffects, insertPresets](int result) {
        if (result <= 0) return;

        InsertEffect fx;
        if (result >= 1000) {
            const size_t idx = static_cast<size_t>(result - 1000);
            if (idx >= insertPresets.size() || !parseSingleEffectPresetFile(insertPresets[idx].file, fx, &fx.presetName)) return;
            fx.id = "fx_" + std::to_string(mProject.nextInsertId++);
        } else if (result == 1) {
            fx = InsertEffect{"fx_eq", EffectType::EQ, {{"hp_freq", 80.0f}, {"hp_q", 0.707f}, {"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}};
        } else if (result == 2) {
            fx = InsertEffect{"fx_comp", EffectType::Compressor, {{"threshold", -20.0f}, {"ratio", 4.0f}, {"attack", 10.0f}, {"release", 100.0f}}};
        } else if (result == 3) {
            fx = InsertEffect{"fx_verb", EffectType::Reverb, {{"room_size", 0.5f}, {"damping", 0.5f}, {"wet_level", 0.33f}, {"dry_level", 0.4f}, {"width", 1.0f}}};
        } else if (result == 4) {
            fx = InsertEffect{"fx_delay", EffectType::Delay, {{"delay_ms", 200.0f}, {"feedback", 0.3f}, {"mix", 0.33f}}};
        } else if (result == 5) {
            fx = InsertEffect{"fx_chorus", EffectType::Chorus, {{"rate", 1.5f}, {"depth", 5.0f}, {"mix", 0.4f}}};
        } else if (result == 6) {
            fx = InsertEffect{"fx_limiter", EffectType::Limiter, {{"ceiling", -0.1f}, {"release", 100.0f}}};
        } else if (result == 7) {
            const juce::File defaultAmp = resolveChannelStripPresetFile(mProject, "effect_amp_crunch_rhythm");
            if (!loadSingleInsertPreset(defaultAmp, fx)) return;
            fx.id = "fx_" + std::to_string(mProject.nextInsertId++);
        } else if (result == 8) {
            fx = InsertEffect{"fx_pedals", EffectType::Pedalboard, {{"overdrive_enable", 1.0f}, {"overdrive_drive", 3.0f}, {"gate_enable", 1.0f}, {"gate_threshold", -45.0f}}};
        } else if (result == 9) {
            fx = InsertEffect{"fx_gate", EffectType::Gate, {{"threshold", -45.0f}, {"release", 100.0f}}};
        } else if (result == 10) {
            fx = InsertEffect{"fx_deesser", EffectType::DeEsser, {{"freq", 6500.0f}, {"threshold", -20.0f}, {"amount", 50.0f}}};
        } else if (result == 11) {
            fx = InsertEffect{"fx_sat", EffectType::Saturation, {{"drive", 3.0f}, {"warmth", 0.0f}, {"mix", 1.0f}}};
        } else if (result == 12) {
            fx = InsertEffect{"fx_width", EffectType::StereoWidth, {{"width", 100.0f}}};
        } else if (result == 13) {
            fx = InsertEffect{"fx_pitch", EffectType::PitchShift, {{"semitones", 0.0f}, {"cents", 0.0f}}};
        } else if (result == 14) {
            fx = InsertEffect{"fx_moddelay", EffectType::ModulationDelay, {{"delay_ms", 250.0f}, {"rate", 1.0f}, {"depth", 3.0f}, {"feedback", 0.4f}, {"mix", 0.33f}}};
        } else if (result >= 20) {
            size_t idx = static_cast<size_t>(result - 20);
            if (idx < vstEffects.size()) {
                fx.type = EffectType::VstPlugin;
                fx.pluginName = vstEffects[idx].name;
                fx.pluginPath = vstEffects[idx].path;
            }
        }

        if (!fx.id.empty() || fx.type == EffectType::VstPlugin) {
            // The master's own command for the master's own door (F33c s1): the
            // base class would work identically, and would leave the command the
            // manifest names with no caller a person can reach.
            if (isMasterDestination(trackId)) {
                executeCommandWithGUIFeedback(std::make_unique<AddMasterInsertCommand>(mEngine, fx));
            } else {
                mUndoStack.executeCommand(std::make_unique<AddInsertEffectCommand>(
                    mEngine, trackId, fx
                ), mProject);
            }
            syncMixerUiToState();
        }
    });
}

void MainComponent::rebuildMixerControls() {
    if (!tracksListChanged()) return;
    // Drop the panel's borrowed per-track pointers BEFORE destroying the combos
    // they point at: a later setBounds() would otherwise fire MixerPanel::resized
    // on freed pointers before layoutMixerPanelPerTrack refreshes them (UAF).
    if (mMixerPanel) mMixerPanel->setPerTrackControls(nullptr, nullptr, nullptr);
    // F73: tracks only ADDED at the end keep the controls they have; only the new ones are
    // made. Rebuilding all of them made the 255th add_track remake 255 sets (~0.5 s, probe 3).
    const bool onlyAppended = mTrackMixerControls.size() < mProject.tracks.size()
        && std::equal(mTrackMixerControls.begin(), mTrackMixerControls.end(), mProject.tracks.begin(),
                      [](const TrackMixerControls& c, const Track& t) { return c.trackId == t.id; });
    if (!onlyAppended) mTrackMixerControls.clear();
    for (size_t i = mTrackMixerControls.size(); i < mProject.tracks.size(); ++i) {
        const auto& track = mProject.tracks[i];
        TrackMixerControls ctrl;
        ctrl.trackId = track.id;
        createVolumePanSliders(ctrl, track);
        createInsertList(ctrl, track);
        createInputCombo(ctrl, track);
        mTrackMixerControls.push_back(std::move(ctrl));
    }
    resized();
}

bool MainComponent::trackHeadersListChanged() const {
    if (mProject.tracks.size() != mTrackHeaders.size()) return true;
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        if (mProject.tracks[i].id != mTrackHeaders[i]->trackId()) return true;
    }
    return false;
}

// Route a tile's user-intent callbacks through the SAME command paths the
// existing mixer controls already use (rule S3: no new command logic here).
// The tile reports WHAT was clicked; this decides WHAT it means.
void MainComponent::wireTrackHeaderCallbacks(TrackHeaderComponent& tile, const std::string& trackId) {
    wireTrackHeaderBasicCallbacks(tile, trackId);
    wireTrackHeaderVolumeCallbacks(tile, trackId);
    wireTrackHeaderMovementCallbacks(tile, trackId);
}

void MainComponent::wireTrackHeaderBasicCallbacks(TrackHeaderComponent& tile, const std::string& trackId) {
    tile.onSelect = [this, trackId] {
        mActiveTrackId = trackId;
        mActiveRegionId = "";
        updateParamsPanel();
        repaint();
    };
    tile.onInstrumentClick = [this, trackId, &tile] {
        showInstrumentPickerMenu(trackId, &tile.instrumentChipForTest());
    };
    tile.onMuteToggled = [this, trackId] {
        mUndoStack.executeCommand(std::make_unique<ToggleMuteCommand>(trackId), mProject);
    };
    tile.onSoloToggled = [this, trackId] {
        mUndoStack.executeCommand(std::make_unique<ToggleSoloCommand>(trackId), mProject);
    };
    tile.onArmToggled = [this, trackId] {
        bool currentArm = false;
        if (auto* track = findTrack(mProject, trackId)) currentArm = track->isArmed;
        mUndoStack.executeCommand(std::make_unique<ArmTrackCommand>(trackId, !currentArm), mProject);
    };
    tile.onRename = [this, trackId] { promptRenameTrack(trackId); };
    tile.onNameRenamed = [this, trackId](const std::string& newName) {
        mUndoStack.executeCommand(std::make_unique<RenameTrackCommand>(trackId, newName), mProject);
    };
    tile.onColorSwatch = [this, trackId] { showTrackColorPicker(trackId); };
    tile.onTimebaseToggled = [this, trackId](bool isMusical) {
        mUndoStack.executeCommand(std::make_unique<SetTrackTimebaseCommand>(trackId, isMusical), mProject);
    };
    tile.onVoiceChanged = [this, trackId](const std::string& voiceId) {
        executeCommandWithGUIFeedback(std::make_unique<SetTrackVoiceCommand>(trackId, voiceId));
    };
    tile.onAuditionVoice = [this](const std::string& voiceId) {
        auditionVoice(voiceId);
    };
    tile.onDrummerStyleChosen = [this, trackId](const std::string& styleId) {
        DrummerDirectionChange change;
        change.style = styleId;
        directDrummer(change, trackId);
    };
    tile.onAuditionDrummer = [this, trackId](const MidiNote& note) {
        const int meter = mEngine.getMeterIndexForTrack(trackId);
        mEngine.triggerSampledNote(meter, note.pitch, note.velocity, 0, 0.001f, 0.04f, 0.7f, 0.12f);
    };
    tile.onApplyChannelStripPreset = [this, trackId](const std::string& presetPath) {
        executeCommandWithGUIFeedback(std::make_unique<ApplyChannelStripPresetCommand>(mEngine, trackId, presetPath));
    };
    tile.onSuggestPart = [this, trackId] {
        executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "suggest_part", trackId, 0.0, 16.0));
    };
    tile.onDoubleTake = [this, trackId] {
        auto [selectedTrack, selectedRegion] = findRegion(mProject, mActiveRegionId);
        if (selectedTrack != nullptr && selectedRegion != nullptr && selectedTrack->id == trackId) {
            confirmDoubleTake(selectedRegion->id);
        } else {
            mFlashMessage = "Select a region before using Double Take.";
            mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
            mFlashMessageTicks = 80;
        }
    };
    tile.onAddShadowVoice = [this, trackId] {
        executeCommandWithGUIFeedback(std::make_unique<AddShadowVoiceCommand>(trackId));
    };
    tile.onStackPart = [this, trackId] {
        auto [selectedTrack, selectedRegion] = findRegion(mProject, mActiveRegionId);
        if (selectedTrack != nullptr && selectedRegion != nullptr && selectedTrack->id == trackId) {
            confirmDoubleTake(selectedRegion->id, trackId, true);
        } else {
            mFlashMessage = "Select a region before using Stack This.";
            mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
            mFlashMessageTicks = 80;
        }
    };
    tile.onVcaGroupChanged = [this, trackId](int vcaGroup) {
        mUndoStack.executeCommand(std::make_unique<SetTrackVcaGroupCommand>(mEngine, trackId, vcaGroup), mProject);
    };
    tile.onDuckingToggled = [this, trackId](bool isSource, bool isDucked) {
        // F33c s2, two repairs on one line. The constructor's order is
        // (isDucked, isDuckSource) and this call handed it the two the other way
        // round, so "Set as Duck Source" recorded the track as DUCKED. And the
        // command can now refuse -- ducking a track when no track is the source
        // -- and a refusal nobody sees is a control that does nothing for a new
        // reason, so the message is put on screen.
        if (!mUndoStack.executeCommand(std::make_unique<SetDuckingCommand>(mEngine, trackId, isDucked, isSource, ""), mProject)) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Ducking",
                juce::String(mUndoStack.getLastErrorMsg()), "OK");
        }
    };
    tile.onEditLockToggled = [this, trackId] { toggleTrackEditLock(trackId); };
    // F68 s3: the header's right-click menu on a frozen track -- hear it live or frozen.
    tile.onHearFrozenComparison = [this, trackId](int choice) {
        if (choice == 2) mEngine.previews().stopAll();
        else runFreezeComparison(trackId, choice == 0);
    };
    tile.suggestRefusal = [] { return aiCapabilityRefusal("suggest_part"); };
    tile.onFreezeToggled = [this, trackId] {
        if (auto* track = findTrack(mProject, trackId)) {
            if (track->isFrozen) {
                executeCommandWithGUIFeedback(std::make_unique<UnfreezeTrackCommand>(mEngine, trackId));
            } else {
                triggerFreezeTrackCommand(trackId);
            }
        }
    };
}

void MainComponent::wireTrackHeaderVolumeCallbacks(TrackHeaderComponent& tile, const std::string& trackId) {
    // F68: the header's fader is the same control as the strip's, so it records the
    // same way (MainComponentMixGestures.cpp).
    tile.onVolumeDragStarted = [this, trackId](float db) { beginStripDrag(trackId, "volume", db); };
    tile.onVolumeDragEnded = [this, trackId](float db) { endStripDrag(trackId, "volume", db); };
    tile.onVolumeChanged = [this, trackId](float db) { moveStripControl(trackId, "volume", db); };
}

void MainComponent::wireTrackHeaderMovementCallbacks(TrackHeaderComponent& tile, const std::string& trackId) {
    tile.onMoveUp = [this, trackId] {
        mUndoStack.executeCommand(std::make_unique<MoveTrackCommand>(trackId, true), mProject);
        syncTrackHeaders();
        repaint();
    };
    tile.onMoveDown = [this, trackId] {
        mUndoStack.executeCommand(std::make_unique<MoveTrackCommand>(trackId, false), mProject);
        syncTrackHeaders();
        repaint();
    };
    tile.onDelete = [this, trackId] {
        closePluginEditorsForTrack(trackId);
        mUndoStack.executeCommand(std::make_unique<DeleteTrackCommand>(trackId), mProject);
        if (mActiveTrackId == trackId) mActiveTrackId = "";
        syncTrackHeaders();
        repaint();
    };


    tile.onHeaderDragged = [this, trackId, &tile](const juce::MouseEvent& e) {
        if (!mIsDraggingTrackHeader && e.getDistanceFromDragStart() > 4) {
            mIsDraggingTrackHeader = true;
            mDragTrackSourceId = trackId;
            setActiveTrack(trackId);
        }
        if (mIsDraggingTrackHeader) {
            float mouseWindowY = arrangeRowsTopY() - mVerticalScrollY + tile.getY() + e.position.y;
            int targetIdx = trackIndexForMouseY(mouseWindowY);
            mDragTrackTargetIndex = targetIdx;
            
            float trackAreaTop = arrangeRowsTopY();
            float trackAreaBottom = static_cast<float>(getHeight()) - 26.0f;
            if (mouseWindowY < trackAreaTop + 10.0f) {
                mVerticalScrollY = std::max(0.0f, mVerticalScrollY - 5.0f);
            } else if (mouseWindowY > trackAreaBottom - 10.0f) {
                mVerticalScrollY = std::min(maxVerticalScroll(), mVerticalScrollY + 5.0f);
            }
            repaint();
        }
    };

    tile.onHeaderDragEnded = [this, trackId, &tile](const juce::MouseEvent& e) {
        if (mIsDraggingTrackHeader) {
            mIsDraggingTrackHeader = false;
            float mouseWindowY = arrangeRowsTopY() - mVerticalScrollY + tile.getY() + e.position.y;
            int targetIdx = trackIndexForMouseY(mouseWindowY);
            if (targetIdx >= 0 && targetIdx < static_cast<int>(mProject.tracks.size())) {
                mUndoStack.executeCommand(std::make_unique<ReorderTrackCommand>(trackId, targetIdx), mProject);
                syncTrackHeaders();
            }
            mDragTrackTargetIndex = -1;
            repaint();
        }
    };

}

// Rebuild/refresh the left-column tiles to match mProject.tracks and stack them
// top-to-bottom at each track's rowHeight in CONTENT coordinates (no scroll
// term). The viewport then applies mVerticalScrollY, so each tile lands on
// screen at exactly yPosForTrackIndex(i) -- pixel-aligned with its arrange row.
void MainComponent::syncTrackHeaders() {
    if (trackHeadersListChanged()) {
        // F73: as rebuildMixerControls -- tracks only added at the end keep their tiles.
        const bool onlyAppended = mTrackHeaders.size() < mProject.tracks.size()
            && std::equal(mTrackHeaders.begin(), mTrackHeaders.end(), mProject.tracks.begin(),
                          [](const std::unique_ptr<TrackHeaderComponent>& h, const Track& t) { return h->trackId() == t.id; });
        if (!onlyAppended) mTrackHeaders.clear();
        for (size_t i = mTrackHeaders.size(); i < mProject.tracks.size(); ++i) {
            auto tile = std::make_unique<TrackHeaderComponent>();
            wireTrackHeaderCallbacks(*tile, mProject.tracks[i].id);
            mHeaderStack.addAndMakeVisible(*tile);
            mTrackHeaders.push_back(std::move(tile));
        }
    }

    for (size_t i = 0; i < mProject.tracks.size() && i < mTrackHeaders.size(); ++i) {
        mTrackHeaders[i]->setPluginFailed(mEngine.isPluginFailedForTrack(mProject.tracks[i].id));
        mTrackHeaders[i]->setTrack(mProject.tracks[i], getInstrumentNameForTrack(mProject.tracks[i]));   // refresh name/color/mute/solo/arm/volume each sync
    }
    layoutTrackHeaders();

    // Mixer second pass Task 4: push the same tracks into the All Tracks
    // console so it tracks the list and current values and never drifts --
    // one-directional flow (state -> console), never a mixer-local source
    // of truth.
    if (mMixerPanel) {
        mMixerPanel->console().setTracks(mProject.tracks, 
            [this](const std::string& trackId) {
                return mEngine.isPluginFailedForTrack(trackId);
            },
            [this](const std::string& trackId) {
                if (auto* t = findTrack(mProject, trackId)) return getInstrumentNameForTrack(*t);
                return std::string();
            });
    }
}

// Geometry-only pass: positions each existing tile at yPosForTrackIndex(i)
// using its track's current rowHeight, with no value refresh (setTrack) and
// no console push. Extracted from syncTrackHeaders (Task 5 fix wave 1) so the
// resize-drag path can re-follow the new row height every mouseDrag frame
// without the O(N) tile-value + console fan-out syncTrackHeaders does --
// churn that was heavier than the one-tick lag it replaced.
void MainComponent::layoutTrackHeaders() {
    int stackW = std::max(0, mHeaderViewport.getWidth());
    float y = 0.0f;
    for (size_t i = 0; i < mProject.tracks.size() && i < mTrackHeaders.size(); ++i) {
        const auto& track = mProject.tracks[i];
        auto& tile = *mTrackHeaders[i];
        int h = std::max(0, static_cast<int>(track.rowHeight) - 5); // 5px gutter = row separator
        tile.setBounds(0, static_cast<int>(y), stackW, h);
        y += track.rowHeight;
    }
    mHeaderStack.setSize(stackW, static_cast<int>(y));
    // Same offset the arrange rows use, so tiles and rows scroll together (G3).
    mHeaderViewport.setViewPosition(0, static_cast<int>(mVerticalScrollY));
}

juce::ComboBox* MainComponent::getTrackInputCombo(const std::string& trackId) {
    for (auto& ctrl : mTrackMixerControls) {
        if (ctrl.trackId == trackId) return ctrl.inputCombo.get();
    }
    return nullptr;
}

// Reports how many input channels the current audio device exposes so the
// picker can offer real channel numbers instead of a guessed range. Falls
// back to a conservative 2 when no device is open yet (e.g. in headless
// unit tests), matching the stereo-interface common case.
int MainComponent::activeInputChannelCount() const {
    if (mDeviceManager != nullptr) {
        if (auto* device = mDeviceManager->getCurrentAudioDevice()) {
            int count = device->getActiveInputChannels().countNumberOfSetBits();
            if (count > 0) return count;
        }
    }
    return 2;
}

// Input channel id 1 is "Auto" (inputChannel = -1, the pre-existing
// track-index fallback); ids 2..N+1 map to zero-based channels 0..N-1.
void MainComponent::createInputCombo(TrackMixerControls& ctrl, const Track& track) {
    ctrl.inputCombo = std::make_unique<juce::ComboBox>();
    ctrl.inputCombo->setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xff1f212a));
    ctrl.inputCombo->setColour(juce::ComboBox::textColourId, juce::Colour(0xffe2e8f0));
    ctrl.inputCombo->setColour(juce::ComboBox::arrowColourId, juce::Colour(0xff00e5ff));
    
    const juce::ScopedLock sl (mMidiDeviceLock);
    
    if (track.type == TrackType::Audio) {
        ctrl.inputCombo->addItem("Auto", 1);
        int numChannels = activeInputChannelCount();
        for (int ch = 0; ch < numChannels; ++ch) {
            ctrl.inputCombo->addItem("In " + juce::String(ch + 1), ch + 2);
        }
    } else {
        ctrl.inputCombo->addItem("All MIDI Inputs", 1);
        for (int i = 0; i < mActiveMidiDevices.size(); ++i) {
            ctrl.inputCombo->addItem(mActiveMidiDevices[i].name, i + 2);
        }
    }
    
    int selectedId = 1;
    if (track.type == TrackType::Audio) {
        selectedId = track.inputChannel >= 0 ? track.inputChannel + 2 : 1;
    } else {
        if (!track.inputDeviceId.empty()) {
            int foundIdx = -1;
            for (int i = 0; i < mActiveMidiDevices.size(); ++i) {
                if (mActiveMidiDevices[i].identifier.toStdString() == track.inputDeviceId) {
                    foundIdx = i;
                    break;
                }
            }
            if (foundIdx >= 0) {
                selectedId = foundIdx + 2;
            }
        } else {
            selectedId = (track.inputChannel >= 0 && track.inputChannel < mActiveMidiDevices.size()) ? track.inputChannel + 2 : 1;
        }
    }
    
    ctrl.inputCombo->setSelectedId(selectedId, juce::dontSendNotification);
    ctrl.inputCombo->addListener(this);
    addAndMakeVisible(*ctrl.inputCombo);
}

void MainComponent::handleMixerButtonClicked(juce::Button* button) {
    if (button == &mMixerToggleButton) {
        // Task 6: mutually-exclusive with Loops for the one docked right column.
        // Click Mixer to dock it (hiding Loops); if it is already the column,
        // click again to hide the column entirely (arrange goes full width).
        if (mMixerVisible) {
            mMixerVisible = false;
        } else {
            mMixerVisible = true;
            mLoopBrowserVisible = false;
        }
        resized();
        repaint();
        return;
    }
    if (button == &mDrummerFillButton || button == &mDrummerGenerateButton) {
        generateDrummerTake(button == &mDrummerFillButton);
        return;
    }
}

void MainComponent::handleMixerSliderChanged(juce::Slider* slider) {
    if (slider == &mMasterVolumeSlider) {
        if (mActiveDraggingSlider == slider) {
            mEngine.setMasterVolumeDb(static_cast<float>(slider->getValue()));
            mProject.masterVolumeDb = static_cast<float>(slider->getValue());
        } else {
            mUndoStack.executeCommand(std::make_unique<SetMasterVolumeCommand>(mEngine, static_cast<float>(slider->getValue())), mProject);
        }
    }
    if ((slider == &mDrummerIntensitySlider || slider == &mDrummerComplexitySlider) && !mActiveTrackId.empty()) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (track && track->type == TrackType::Drummer) {
            DrummerDirectionChange change;
            if (slider == &mDrummerIntensitySlider) change.intensity = static_cast<float>(mDrummerIntensitySlider.getValue());
            else change.complexity = static_cast<float>(mDrummerComplexitySlider.getValue());
            directDrummer(change);
        }
    }
    for (auto& ctrl : mTrackMixerControls) {
        if (slider == ctrl.panSlider.get()) {
            if (auto* track = findTrack(mProject, ctrl.trackId)) {
                if (mActiveDraggingSlider == slider) {
                    track->pan = static_cast<float>(slider->getValue());
                    syncEngineTracks(mProject, mEngine);
                } else {
                    mUndoStack.executeCommand(std::make_unique<SetPanCommand>(ctrl.trackId, static_cast<float>(slider->getValue())), mProject);
                }
            }
        }
    }
}

void MainComponent::handleInsertComboChanged(const TrackMixerControls& ctrl, int sel) {
    std::vector<InsertEffect> newInserts;
    if (sel == 2) {
        newInserts.push_back(InsertEffect{"fx_eq", EffectType::EQ, {{"hp_freq", 80.0f}, {"hp_q", 0.707f}, {"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}});
    } else if (sel == 3) {
        newInserts.push_back(InsertEffect{"fx_comp", EffectType::Compressor, {{"threshold", -20.0f}, {"ratio", 4.0f}, {"attack", 10.0f}, {"release", 100.0f}}});
    } else if (sel == 4) {
        newInserts.push_back(InsertEffect{"fx_rev", EffectType::Reverb, {{"room_size", 0.5f}, {"damping", 0.5f}, {"wet_level", 0.33f}, {"dry_level", 0.4f}, {"width", 1.0f}}});
    }
    mUndoStack.executeCommand(std::make_unique<SetTrackInsertsCommand>(mEngine, ctrl.trackId, std::move(newInserts)), mProject);
}

// Combo id 1 = Auto (-1); ids 2..N+1 = zero-based channel (id - 2).
void MainComponent::handleInputComboChanged(const TrackMixerControls& ctrl, int sel) {
    int channel = sel == 1 ? -1 : (sel - 2);
    std::string deviceId = "";
    if (auto* track = findTrack(mProject, ctrl.trackId)) {
        const juce::ScopedLock sl (mMidiDeviceLock);
        if (track->type != TrackType::Audio && channel >= 0 && channel < mActiveMidiDevices.size()) {
            deviceId = mActiveMidiDevices[channel].identifier.toStdString();
        }
        mUndoStack.executeCommand(std::make_unique<SetTrackInputChannelCommand>(ctrl.trackId, channel, deviceId), mProject);
    }
}

void MainComponent::handleMixerComboChanged(juce::ComboBox* comboBox) {
    if (comboBox == &mDrummerStyleCombo && !mActiveTrackId.empty()) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (track && track->type == TrackType::Drummer) {
            auto styles = DrummerPatternEngine::getAvailableStyles();
            int sel = mDrummerStyleCombo.getSelectedId();
            if (sel < 1 || sel > static_cast<int>(styles.size())) return;   // nothing chosen: change nothing
            DrummerDirectionChange change;
            change.style = styles[static_cast<size_t>(sel - 1)].id;
            directDrummer(change);
            return;
        }
    }
    for (const auto& ctrl : mTrackMixerControls) {
        if (comboBox == ctrl.inputCombo.get()) {
            handleInputComboChanged(ctrl, comboBox->getSelectedId());
            return;
        }
    }
}

bool MainComponent::handleFileShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown()) return false;

    if (key.getModifiers().isShiftDown()) {
        if (keyCode == 'n' || keyCode == 'N') {
            askToSaveChanges([this](bool proceed) {
                if (proceed) createNewProjectWithTemplate();
            });
            return true;
        }
        if (keyCode == 'm' || keyCode == 'M') {
            triggerExportMidiCommand();
            return true;
        }
        if (keyCode == 'x' || keyCode == 'X') {
            triggerExportMusicXmlCommand();
            return true;
        }
        // The File menu advertises these three; without them the keys fell
        // through to plain Ctrl+O/Ctrl+I and did a different job.
        if (keyCode == 'i' || keyCode == 'I') {
            triggerAnalyzeSongCommand();
            return true;
        }
        if (keyCode == 'd' || keyCode == 'D') {
            triggerSeparateStemsCommand();
            return true;
        }
        if (keyCode == 'o' || keyCode == 'O') {
            triggerExportForOstinatiCommand();
            return true;
        }
    }
    
    if (keyCode == 'n' || keyCode == 'N') {
        askToSaveChanges([this](bool proceed) {
            if (proceed) createNewProject();
        });
        return true;
    }
    if (keyCode == 'o' || keyCode == 'O') {
        openProject();
        return true;
    }
    if (keyCode == 's' || keyCode == 'S') {
        if (key.getModifiers().isShiftDown()) {
            saveProjectAs();
        } else {
            saveProject();
        }
        return true;
    }
    if (keyCode == 'i' || keyCode == 'I') {
        triggerImportFileDialog();
        return true;
    }
    if (keyCode == 'e' || keyCode == 'E') {
        triggerExportCommand();
        return true;
    }
    if (keyCode == 'k' || keyCode == 'K') {
        mMusicalTypingActive = !mMusicalTypingActive;
        mMusicalTypingButton.setColour(juce::TextButton::buttonColourId,
            mMusicalTypingActive ? juce::Colour(0xff00e5ff).withAlpha(0.6f) : juce::Colour(0xff1f212a));
        updateMusicalTypingButtonText();
        if (mKeyboardComponent) {
            mKeyboardComponent->setVisible(mMusicalTypingActive);
            mKeyboardComponent->setOctave(mBaseOctave);
        }
        resized();
        repaint();
        return true;
    }
    return false;
}

void MainComponent::createNewProject() {
    retireSongBeingLeft(mProject.projectId, mEngine, "Pending result cancelled because a new song was created");
    mSeenSongSession = currentSongSession();
    // R30 s1: a new or reopened song never starts with the ruler editing a range.
    mRangeEditMode = RangeEditMode::None;
    mRangeDrag = {};
    closeAllPluginEditors();
    mUndoStack.executeCommand(std::make_unique<NewProjectCommand>(), mProject);
    mUndoStack.clear(&mProject);
    mEngine.setBpm(mProject.bpm);
    mEngine.setMasterVolumeDb(mProject.masterVolumeDb);
    mEngine.setMetronomeEnabled(mProject.metronomeEnabled);
    mEngine.setCountInEnabled(mProject.countInEnabled);
    mCurrentProjectPath = "";
    mEngine.clearVoices();
    mWaveformCache.clear();
    mActiveRegionId = "";
    mActiveTrackId = "";
    if (mPianoRollEditor) {
        mPianoRollEditor->setVisible(false);
    }
    resized();
    repaint();
}

void MainComponent::createNewProjectWithTemplate() {
    showTemplatePickerDialog([this](const std::string& templateName) {
        if (templateName != "Empty Project") {
            juce::File templateFile = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates").getChildFile(templateName + ".json");
            if (!templateFile.existsAsFile()) {
                templateFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("templates").getChildFile(templateName + ".json");
            }
            if (!templateFile.existsAsFile()) {
                std::string errStr = "ERROR: Template file '" + templateName + ".json' not found at '" + templateFile.getFullPathName().toStdString() + "'";
                mStatusBar.setStatus(errStr, MetalStatusBar::Severity::Error);
                return;
            }
            if (!loadTemplateFile(templateFile)) return;
        } else {
            createNewProject();
        }
        mEngine.syncProjectGlobalState(mProject);
        mCurrentProjectPath = "";
        mEngine.clearVoices();
        mWaveformCache.clear();
        mActiveRegionId = "";
        mActiveTrackId = "";
        if (mPianoRollEditor) {
            mPianoRollEditor->setVisible(false);
        }
        resized();
        repaint();
    });
}

bool MainComponent::loadTemplateFile(const juce::File& templateFile) {
    // "Choose a template" reaches this transactional validation seam.
    ProjectState candidate;
    candidate.sandboxProjectRoot = mProject.sandboxProjectRoot;
    LoadProjectCommand command(templateFile.getFullPathName().toStdString(), nullptr, true);
    if (!command.execute(candidate)) {
        mStatusBar.setStatus("ERROR: Failed to load template '" + templateFile.getFileName().toStdString()
            + "': " + command.getErrorMessage(), MetalStatusBar::Severity::Error);
        return false;
    }
    retireSongBeingLeft(mProject.projectId, mEngine, "Pending result cancelled because a template replaced the song");
    mSeenSongSession = currentSongSession();
    // R30 s1: a new or reopened song never starts with the ruler editing a range.
    mRangeEditMode = RangeEditMode::None;
    mRangeDrag = {};
    closeAllPluginEditors();
    mProject = std::move(candidate);
    mUndoStack.clear(&mProject);
    mEngine.syncProjectGlobalState(mProject);
    syncEngineMidiNotes(mProject, mEngine);
    syncEngineTracks(mProject, mEngine);
    mCurrentProjectPath.clear();
    return true;
}

void MainComponent::openProject(bool disablePlugins) {
    askToSaveChanges([this, disablePlugins](bool proceed) {
        if (!proceed) return;
        
        mFileChooser = std::make_unique<juce::FileChooser>(
            disablePlugins ? "Open Without Plugins..." : "Open Project...",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory),
            projectFileWildcard()
        );
        mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safe = juce::Component::SafePointer<MainComponent>(this), disablePlugins](const juce::FileChooser& fc) {
                juce::File file = fc.getResult();
                if (safe && file.existsAsFile()) {
                    safe->loadProjectFromFile(file, disablePlugins);
                }
            });
    });
}

void MainComponent::openProjectFile(const std::string& path) {
    const std::string actualPath = recentProjectPathFromDisplay(path);
    juce::File file(actualPath);
    if (file.existsAsFile()) {
        loadProjectFromFile(file);
    } else {
        relinkMissingProject(actualPath);
    }
}

void MainComponent::relinkMissingProject(const std::string& missingPath) {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Find this project...", juce::File(missingPath).getParentDirectory(), projectFileWildcard());
    mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this, missingPath](const juce::FileChooser& chooser) {
            const auto replacement = chooser.getResult();
            if (!replacement.existsAsFile()) return;
            mRecentFiles.removeString(juce::String(recentProjectDisplayName(missingPath)));
            updateRecentFiles(replacement.getFullPathName().toStdString());
            loadProjectFromFile(replacement);
        });
}

bool MainComponent::saveProject() {
    if (mProject.projectFilePath.empty()) {
        return saveProjectAs();
    }
    
    return saveProjectTo(juce::File(mProject.projectFilePath));
}

bool MainComponent::saveProjectTo(const juce::File& destination, const SaveProjectOptions* options) {
    // Reachability anchor for the existing "Could Not Save" GUI outcome: the
    // status bar below is the non-modal implementation of that named door.
    const juce::File file = withPreferredProjectExtension(destination);
    cancelArrangeGesture(); // F59 s1: a save never writes a drag that was not released
    flushPluginEditorChanges();
    SaveProjectCommand command(file.getFullPathName().toStdString(), &mUndoStack, options, &mEngine);
    if (command.execute(mProject)) {
        mUndoStack.setHasUnsavedChanges(false);
        mCurrentProjectPath = mProject.projectFilePath;
        updateRecentFiles(mCurrentProjectPath);
        juce::File autoSaveFile(mCurrentProjectPath + ".tocco.autosave");
        if (autoSaveFile.existsAsFile()) autoSaveFile.deleteFile();
        return true;
    }
    std::string errStr = command.getErrorMessage();
    if (errStr.empty()) errStr = "Save failed";
    mStatusBar.setStatus("Save failed: " + errStr, MetalStatusBar::Severity::Error);
    return false;
}

bool MainComponent::saveProjectAs() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Save Project...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Untitled.tocco"),
        projectFileWildcard()
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = withPreferredProjectExtension(fc.getResult());
            if (file.getFullPathName().isNotEmpty()) {
                saveProjectTo(file);
            }
        });
    return true;
}

void MainComponent::triggerExit() {
    askToSaveChanges([this](bool proceed) {
        if (proceed) {
            invalidateCurrentProjectJobs("Pending result cancelled because Tocco is exiting");
            juce::MessageManager::getInstance()->stopDispatchLoop();
        }
    });
}

void MainComponent::updateWindowTitle() {
    if (auto* window = findParentComponentOfClass<juce::DocumentWindow>()) {
        juce::String title = "Tocco";
        if (!mCurrentProjectPath.empty()) {
            juce::File file(mCurrentProjectPath);
            title += " - " + file.getFileName();
        } else {
            title += " - [Unsaved Project]";
        }
        if (mUndoStack.hasUnsavedChanges()) {
            title += " *";
        }
        window->setName(title);
    }
}

bool MainComponent::loadProjectFromFile(const juce::File& file, bool disablePlugins) {
    const std::string previousProjectId = mProject.projectId;
    closeAllPluginEditors();
    // Route the actual load through the SAME command the MCP path uses, so GUI

    // Open and AI load run identical parse/validate/assign logic and can never
    // drift apart (defect D4, command-first parity). The command validates
    // plugins against the scanned list, sets projectFilePath, and (via
    // shouldClearUndoHistory) resets the undo stack. The GUI-only steps --
    // engine sync, UI reset, recent files -- stay here.
    auto cmd = std::make_unique<LoadProjectCommand>(file.getFullPathName().toStdString(), &mEngine, false, disablePlugins);
    if (!mUndoStack.executeCommand(std::move(cmd), mProject)) {
        showCopyableErrorAlert("Could Not Load Project", juce::String(mUndoStack.getLastErrorMsg()));
        return false;
    }
    retireSongBeingLeft(previousProjectId, mEngine, "Pending result cancelled because another song was opened");
    mSeenSongSession = currentSongSession();
    // R30 s1: a new or reopened song never starts with the ruler editing a range.
    mRangeEditMode = RangeEditMode::None;
    mRangeDrag = {};
    // Read here, before the twenty lines of UI work below: any of them could run
    // another command and replace it.
    const std::string loadNotes = mUndoStack.getLastResultMessage();

    juce::String fileName = file.getFileName();
    if (fileName.endsWithIgnoreCase(".autosave")) {
        if (fileName.startsWithIgnoreCase("unsaved.")) {
            mCurrentProjectPath = "";
        } else if (fileName.endsWithIgnoreCase(".tocco.autosave")) {
            juce::String origName = fileName.dropLastCharacters(15);
            mCurrentProjectPath = file.getParentDirectory().getChildFile(origName).getFullPathName().toStdString();
        } else {
            mCurrentProjectPath = "";
        }
    } else {
        mCurrentProjectPath = file.getFullPathName().toStdString();
    }
    mProject.projectFilePath = mCurrentProjectPath;

    // The save binds its marker and both sidecars to a hash of the file's BYTES
    // (saveProjectTransaction). Re-serialising the loaded song is not the same thing: loading
    // adds "Take 1" to a clip saved without one, so until 2026-10-18 every song holding an AI
    // clip reopened as "Incomplete project save detected" and without its Undo history.
    const std::string loadedProjectHash = juce::SHA256(file).toHexString().toStdString();
    const std::string loadedProjectId = mProject.projectId;

    std::string commitError;
    const bool transactionComplete = validateProjectCommit(file, loadedProjectId, loadedProjectHash, commitError);
    if (!transactionComplete) {
        mStatusBar.setStatus(commitError, MetalStatusBar::Severity::Error);
    }
    std::string jobPath = getProjectJobQueueFile(mCurrentProjectPath);
    std::string jobErr;
    if (transactionComplete && juce::File(jobPath).existsAsFile()) {
        if (!getJobQueue().loadFromFile(jobPath, jobErr, loadedProjectId, loadedProjectHash)) {
            if (jobErr.find("Legacy job history") != std::string::npos) {
                juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon,
                    "Legacy Job History", juce::String(jobErr), "Import History", "Ignore History", this,
                    juce::ModalCallbackFunction::create([this, jobPath](int answer) {
                        if (answer != 1) return;
                        std::string importError;
                        if (!getJobQueue().loadFromFile(jobPath, importError, {}, {}, true))
                            mStatusBar.setStatus("Could not import legacy job history: " + importError, MetalStatusBar::Severity::Error);
                    }));
            } else {
                mStatusBar.setStatus("Could not restore job queue: " + jobErr, MetalStatusBar::Severity::Error);
            }
        }
    }

    std::string undoPath = getProjectUndoHistoryFile(mCurrentProjectPath);
    std::string undoErr;
    if (transactionComplete && juce::File(undoPath).existsAsFile()) {
        if (!mUndoStack.loadFromFile(undoPath, mProject, undoErr, loadedProjectId, loadedProjectHash)) {
            if (undoErr.find("Legacy undo history") != std::string::npos) {
                juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon,
                    "Legacy Undo History", juce::String(undoErr), "Import History", "Ignore History", this,
                    juce::ModalCallbackFunction::create([this, undoPath](int answer) {
                        if (answer != 1) return;
                        std::string importError;
                        if (!mUndoStack.loadFromFile(undoPath, mProject, importError, {}, {}, true))
                            mStatusBar.setStatus("Could not import legacy undo history: " + importError, MetalStatusBar::Severity::Error);
                    }));
            } else {
                mStatusBar.setStatus("Could not restore undo history: " + undoErr, MetalStatusBar::Severity::Error);
            }
        }
    }

    mEngine.syncProjectGlobalState(mProject);

    // Sync engine to the loaded project
    syncEngineMidiNotes(mProject, mEngine);
    std::string syncError;
    if (!syncEngineTracks(mProject, mEngine, &syncError)) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Engine Sync Error",
            juce::String(syncError)
        );
    }

    mActiveRegionId = "";
    mActiveTrackId = "";
    mWaveformCache.clear(); // Clear cached waveforms on load!
    if (mPianoRollEditor) {
        mPianoRollEditor->setVisible(false);
    }
    if (!mCurrentProjectPath.empty()) {
        updateRecentFiles(mCurrentProjectPath);
    }
    mForceMixerRebuild = true;
    rebuildMixerControls();
    syncTrackHeaders();
    syncMixerUiToState();
    resized();
    repaint();

    // Options > Generated audio cleanup (agent/OpenedSongTidy.h). Only for a song opened from its own
    // saved file whose save finished, with its job and Undo history read back cleanly: a recovered
    // autosave or a history that would not load is exactly when "nothing points at it" is unsure.
    const bool openedItsOwnFile = mCurrentProjectPath == file.getFullPathName().toStdString();
    if (openedItsOwnFile && transactionComplete && jobErr.empty() && undoErr.empty()) {
        const std::string tidied = tidyGeneratedAudioOfOpenedSong(mProject, mUndoStack, getJobQueue());
        if (!tidied.empty()) mStatusBar.setStatus(tidied, MetalStatusBar::Severity::Ok);
    } else {
        writeGlobalAppLog("STORAGE_GC", std::string("Generated audio cleanup did nothing: ")
            + (!openedItsOwnFile ? "an autosave was opened, not the song itself"
               : !transactionComplete ? "the song's last save did not finish"
               : !jobErr.empty() ? "its job history did not load (" + jobErr + ")"
               : "its Undo history did not load (" + undoErr + ")"));
    }

    // R22 s2 rules 1-3: the song opened. If anything in it could not be found,
    // or was moved into the project folder on the way in, say so -- in the same
    // sentence the agent gets (Rule 21), and after the load rather than instead
    // of it.
    if (!loadNotes.empty()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon, "About This Song's Audio",
            juce::String(loadNotes), "OK");
    }
    return true;
}

juce::File MainComponent::getRecentFilesFile() {
    return AudioEngine::getAppDataDirectory().getChildFile("recent_projects.txt");
}

void MainComponent::loadRecentFiles() {
    writeGlobalAppLog("loadRecentFiles", "entry");
    try {
        mRecentFiles.clear();
        juce::File f = getRecentFilesFile();
        if (f.existsAsFile()) {
            juce::StringArray lines;
            f.readLines(lines);
            for (auto& line : lines) {
                if (line.isNotEmpty() && !isTemplateProjectPath(line.toStdString())) {
                    mRecentFiles.add(recentProjectDisplayName(line.toStdString()));
                }
            }
        }
    } catch (const std::exception& e) {
        writeGlobalAppLog("loadRecentFiles", "EXCEPTIONAL ERROR: " + std::string(e.what()));
    } catch (...) {
        writeGlobalAppLog("loadRecentFiles", "UNKNOWN EXCEPTIONAL ERROR");
    }
    writeGlobalAppLog("loadRecentFiles", "exit");
}

void MainComponent::updateRecentFiles(const std::string& path) {
    if (path.empty() || isTemplateProjectPath(path)) return;
    juce::String jpath(path);
    mRecentFiles.removeString(jpath);
    mRecentFiles.removeString(juce::String(recentProjectDisplayName(path)));
    mRecentFiles.insert(0, jpath);
    while (mRecentFiles.size() > 5) {
        mRecentFiles.remove(5);
    }
    
    writeRecentFiles();
}

void MainComponent::writeRecentFiles() {
    juce::StringArray raw;
    for (const auto& display : mRecentFiles)
        raw.add(recentProjectPathFromDisplay(display.toStdString()));
    auto file = getRecentFilesFile();
    file.getParentDirectory().createDirectory();
    file.replaceWithText(raw.joinIntoString("\n"));
}

SessionState MainComponent::captureSessionState() const {
    SessionState s;
    s.projectPath = mProject.projectFilePath;
    s.playheadBeat = mEngine.getPlayheadBeats();
    s.pixelsPerBeat = mTimelineTransform.pixelsPerBeat;
    s.scrollX = mTimelineTransform.scrollX;
    s.activeTrackId = mActiveTrackId;
    s.loopBrowserVisible = mLoopBrowserVisible;
    s.mixerVisible = mMixerVisible;
    s.listenVisible = mListenPanelVisible;
    s.tempoLaneVisible = mTempoLaneVisible;
    return s;
}

bool MainComponent::saveSessionState() {
    std::string error;
    const bool ok = saveSessionStateFile(getLastSessionFile(), captureSessionState(), error);
    if (!ok) mStatusBar.setStatus(error, MetalStatusBar::Severity::Error);
    return ok;
}

void MainComponent::applySessionState(const SessionState& s) {
    mEngine.setPlayheadBeats(s.playheadBeat);
    mTimelineTransform.pixelsPerBeat = s.pixelsPerBeat;
    mTimelineTransform.scrollX = s.scrollX;
    mActiveTrackId = findTrack(mProject, s.activeTrackId) ? s.activeTrackId : "";
    mLoopBrowserVisible = s.loopBrowserVisible;
    mMixerVisible = s.mixerVisible;
    mListenPanelVisible = s.listenVisible;
    mTempoLaneVisible = s.tempoLaneVisible;
    resized();
    repaint();
}

void MainComponent::offerSessionRestore() {
    SessionState saved;
    std::string error;
    if (!loadSessionStateFile(getLastSessionFile(), saved, error) || saved.projectPath.empty()) return;
    juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon, "Restore Last Session",
        "Reopen " + juce::File(saved.projectPath).getFileName() + " where you left off?", "Restore", "Start Fresh", nullptr,
        juce::ModalCallbackFunction::create([this, saved](int result) {
            if (result == 0) { mStatusBar.setStatus("Last session restore declined.", MetalStatusBar::Severity::Ok); return; }
            if (!juce::File(saved.projectPath).existsAsFile()) { relinkMissingProject(saved.projectPath); return; }
            if (loadProjectFromFile(juce::File(saved.projectPath))) {
                applySessionState(saved);
                mStatusBar.setStatus("Restored last session.", MetalStatusBar::Severity::Ok);
            }
        }));
}

void MainComponent::askToSaveChanges(std::function<void(bool)> continuation) {
    if (!mUndoStack.hasUnsavedChanges()) {
        continuation(true);
        return;
    }
    
    juce::AlertWindow::showYesNoCancelBox(
        juce::AlertWindow::WarningIcon,
        "Unsaved Changes",
        "Do you want to save your changes before proceeding?",
        "Save",
        "Don't Save",
        "Cancel",
        nullptr,
        juce::ModalCallbackFunction::create([this, continuation](int result) {
            if (result == 1) { // Save
                if (mCurrentProjectPath.empty()) {
                    mFileChooser = std::make_unique<juce::FileChooser>(
                        "Save Project...",
                        juce::File::getSpecialLocation(juce::File::userHomeDirectory).getChildFile("Untitled.tocco"),
                        projectFileWildcard()
                    );
                    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                        [this, continuation](const juce::FileChooser& fc) {
                            juce::File file = withPreferredProjectExtension(fc.getResult());
                            if (file.getFullPathName().isNotEmpty()) {
                                if (saveProjectTo(file)) {
                                    continuation(true);
                                } else {
                                    continuation(false);
                                }
                            } else {
                                continuation(false);
                            }
                        });
                } else {
                    if (saveProject()) {
                        continuation(true);
                    } else {
                        continuation(false);
                    }
                }
            } else if (result == 2) { // Don't Save
                continuation(true);
            } else { // Cancel / Closed
                continuation(false);
            }
        })
    );
}

void MainComponent::triggerLoadReferenceSongDialog() {
    // F33c s3: the door that did not exist. ImportReferenceTrackCommand was
    // built, tested and reachable only through the agent's import_reference_track
    // tool -- so Ref A/B and Match LUFS, both wired and both correct, had nothing
    // to work on and no person could put anything there.
    //
    // MIDI is deliberately absent from the filter: a reference is a finished
    // RECORDING to measure loudness against, and a MIDI file carries no audio to
    // measure.
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Load a reference song to compare your mix against...",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.mp3;*.aif;*.aiff;*.flac"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = fc.getResult();
            if (!file.existsAsFile()) return;
            if (executeCommandWithGUIFeedback(std::make_unique<ImportReferenceTrackCommand>(
                    mEngine, file.getFullPathName().toStdString()))) {
                // Say so. A file dialog that closes and changes nothing visible
                // is the same silence this sitting exists to remove.
                mFlashMessage = "Reference song loaded: " + file.getFileName()
                              + ". Press Ref A/B to hear it, or Match LUFS first to level them.";
                mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
                mFlashMessageTicks = 80;
                syncMixerUiToState();
            }
        });
}

void MainComponent::triggerImportFileDialog() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Import Audio/MIDI file...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.wav;*.mp3;*.aif;*.aiff;*.flac;*.mid;*.midi"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = fc.getResult();
            if (file.existsAsFile()) {
                double startBeat = mEngine.getPlayheadBeats();
                if (startBeat < 0.0) startBeat = 0.0;
                importFile(file, startBeat);
            }
        });
}

void MainComponent::triggerImportStemsFolderDialog() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Choose the folder that holds the exported stems...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory));
    mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            const juce::File folder = fc.getResult();
            if (folder.isDirectory()) confirmStemsFolderImport(folder);   // Cancel gives no folder: nothing happens
        });
}

/**
 * R39. The person sees what the folder holds BEFORE anything changes, then chooses Import or Cancel.
 * A folder that cannot be imported (the song already has parts, two files disagree on the tempo) says why here,
 * in the same words an AI is given. Side effects: none until Import; then one Undo step.
 */
void MainComponent::confirmStemsFolderImport(const juce::File& folder) {
    const auto plan = stems_folder::previewPlan(mProject, folder);
    if (!plan.refusal.empty()) { showImportError(juce::String::fromUTF8(plan.refusal.c_str())); return; }
    const int parts = static_cast<int>(plan.midiParts.size() + plan.audioParts.size());
    const juce::String found = "I found " + juce::String(parts) + (parts == 1 ? " part" : " parts") + " in \"" + folder.getFileName()
        + "\". I will line them all up at the start of the song and use the folder's own beat.\n\n"
        + juce::String::fromUTF8(stems_folder::describe(plan).c_str());
    juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon, "Import a Stems Folder", found, "Import", "Cancel", this,
        juce::ModalCallbackFunction::create([this, path = folder.getFullPathName().toStdString()](int result) {
            if (result != 1) return;   // Cancel: the song is untouched
            if (!executeCommandWithGUIFeedback(std::make_unique<stems_folder::ImportStemsFolderCommand>(path, &mEngine)))
                showImportError(mUndoStack.getLastErrorMsg());
            resized();
            repaint();
        }));
}

static juce::String decodePercentEncoding(const juce::String& s) {
    juce::String result;
    auto* src = s.toRawUTF8();
    while (*src != 0) {
        if (*src == '%' && src[1] != 0 && src[2] != 0) {
            char hex[3] = { src[1], src[2], 0 };
            char* end;
            long val = std::strtol(hex, &end, 16);
            if (end == hex + 2) {
                result += static_cast<char>(val);
                src += 3;
                continue;
            }
        }
        result += *src++;
    }
    return result;
}

static juce::String sanitizeFilePath(const juce::String& path) {
    juce::String cleanPath = path.trim();
    if (cleanPath.startsWithIgnoreCase("file://")) {
        cleanPath = cleanPath.substring(7);
    } else if (cleanPath.startsWithIgnoreCase("file:")) {
        cleanPath = cleanPath.substring(5);
    }
    cleanPath = decodePercentEncoding(cleanPath);
#if JUCE_WINDOWS
    if (cleanPath.startsWithChar('/') && cleanPath.length() >= 3 && cleanPath[2] == ':') {
        cleanPath = cleanPath.substring(1);
    }
#endif
    return cleanPath;
}

bool MainComponent::isInterestedInFileDrag(const juce::StringArray& files) {
    for (const auto& file : files) {
        juce::File f(sanitizeFilePath(file));
        if (f.isDirectory()) return true;   // R39: a dropped folder is a stems folder
        juce::String ext = f.getFileExtension();
        if (ext.equalsIgnoreCase(".wav") || ext.equalsIgnoreCase(".mp3") ||
            ext.equalsIgnoreCase(".aif") || ext.equalsIgnoreCase(".aiff") ||
            ext.equalsIgnoreCase(".flac") || ext.equalsIgnoreCase(".mid") ||
            ext.equalsIgnoreCase(".midi")) {
            return true;
        }
    }
    return false;
}

void MainComponent::fileDragEnter(const juce::StringArray&, int, int) {}
void MainComponent::fileDragMove(const juce::StringArray&, int, int) {}
void MainComponent::fileDragExit(const juce::StringArray&) {}

bool MainComponent::isSupportedFile(const juce::File& file) {
    juce::String ext = file.getFileExtension();
    return ext.equalsIgnoreCase(".wav") || ext.equalsIgnoreCase(".mp3") ||
           ext.equalsIgnoreCase(".aif") || ext.equalsIgnoreCase(".aiff") ||
           ext.equalsIgnoreCase(".flac") || ext.equalsIgnoreCase(".mid") ||
           ext.equalsIgnoreCase(".midi");
}

void MainComponent::filesDropped(const juce::StringArray& files, int x, int y) {
    double startBeat = std::max(0.0, getBeatForX(static_cast<float>(x)));
    auto* initialTrack = getTrackAtPosition(juce::Point<float>(static_cast<float>(x), static_cast<float>(y)));
    std::string targetTrackId = initialTrack ? initialTrack->id : "";

    for (const auto& file : files) {
        juce::File f(sanitizeFilePath(file));
        // R39: a dropped FOLDER used to be ignored without a word. It is a stems folder: every file in it goes to
        // beat 0 on one clock (not to where the mouse was), after the person has seen the list and pressed Import.
        if (f.isDirectory()) { confirmStemsFolderImport(f); return; }
        if (isSupportedFile(f)) {
            mActiveTrackId = targetTrackId;
            importFile(f, startBeat);
            targetTrackId = ""; // Subsequent files go to new tracks
        }
    }
}

bool MainComponent::isInterestedInDragSource(const SourceDetails& dragSourceDetails) {
    return dragSourceDetails.description.toString().startsWith("loop_file:");
}

void MainComponent::itemDragEnter(const SourceDetails&) {}

void MainComponent::itemDragMove(const SourceDetails& dragSourceDetails) {
    auto pos = dragSourceDetails.localPosition;
    auto* targetTrack = getTrackAtPosition(pos.toFloat());
    if (targetTrack) {
        mShowDragPreview = true;
        mPreviewStartBeat = std::max(0.0, snapBeat(getBeatForX(static_cast<float>(pos.x))));
        mPreviewLengthBeats = 4.0;
        mPreviewTrackId = targetTrack->id;
        auto desc = dragSourceDetails.description.toString();
        bool isMidi = desc.endsWith(".mid") || desc.endsWith(".midi");
        mPreviewType = isMidi ? RegionType::Midi : RegionType::Audio;
    } else {
        mShowDragPreview = false;
    }
    repaint();
}

void MainComponent::itemDragExit(const SourceDetails&) {
    mShowDragPreview = false;
    repaint();
}

void MainComponent::itemDropped(const SourceDetails& dragSourceDetails) {
    mShowDragPreview = false;
    auto desc = dragSourceDetails.description.toString();
    if (desc.startsWith("loop_file:")) {
        // F51: the loop is in the song now. Leaving its preview running is a second
        // copy nothing on the timeline controls (Sowily muted the track; it kept going).
        if (mLoopBrowserPanel != nullptr) {
            mLoopBrowserPanel->stopPreview();
        }
        auto filePath = desc.substring(10);
        juce::File f(sanitizeFilePath(filePath));
        auto pos = dragSourceDetails.localPosition;
        double startBeat = getBeatForX(static_cast<float>(pos.x));
        if (startBeat < 0.0) startBeat = 0.0;
        
        if (auto* track = getTrackAtPosition(pos.toFloat())) {
            mActiveTrackId = track->id;
        } else {
            mActiveTrackId = "";
        }
        
        importFile(f, startBeat);
    }
    repaint();
}

void MainComponent::importFile(const juce::File& file, double startBeat) {
    std::string filePath = file.getFullPathName().toStdString();
    bool isMidi = file.getFileExtension().equalsIgnoreCase(".mid") || file.getFileExtension().equalsIgnoreCase(".midi");
    
    std::string trackId = mActiveTrackId;
    bool needNewTrack = true;
    
    if (!trackId.empty()) {
        for (const auto& t : mProject.tracks) {
            if (t.id == trackId) {
                if (isMidi && t.type == TrackType::Midi) {
                    needNewTrack = false;
                } else if (!isMidi && t.type == TrackType::Audio) {
                    needNewTrack = false;
                }
                break;
            }
        }
    }
    
    std::string trackName = "";
    if (needNewTrack) {
        trackName = (isMidi ? "MIDI Track " : "Audio Track ") + std::to_string(mProject.tracks.size() + 1);
        trackId = "";
    }
    
    bool isSMPTE = false;
    double fileBpm = 120.0;
    bool foundTempo = false;
    if (isMidi) {
        juce::MidiFile mf;
        std::unique_ptr<juce::FileInputStream> in(file.createInputStream());
        if (in && in->openedOk() && mf.readFrom(*in)) {
            if (mf.getTimeFormat() < 0) {
                isSMPTE = true;
            } else {
                auto distinctTempos = scanMidiTempos(mf);
                foundTempo = !distinctTempos.empty();
                if (foundTempo) {
                    fileBpm = std::clamp(distinctTempos.front().bpm, 10.0, 999.0);
                }
            }
        }
    }

    bool pristine = isProjectPristine(mProject);
    
    if (isMidi && !isSMPTE && !pristine && foundTempo) {
        juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::QuestionIcon,
            "MIDI Import Tempo Policy",
            "The imported MIDI file contains tempo data. Do you want to adopt the file's tempo and time signature, or keep the project's current tempo and time signature?",
            "Use file's tempo (" + juce::String(static_cast<int>(std::round(fileBpm))) + " BPM)",
            "Keep project tempo (" + juce::String(static_cast<int>(std::round(mProject.bpm))) + " BPM)",
            this,
            juce::ModalCallbackFunction::create([this, filePath, startBeat, trackId, isMidi, trackName](int result) {
                std::string tempoPolicy = (result == 1) ? "adopt" : "keep";
                auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, tempoPolicy);
                std::string createdId;
                if (executeCommandWithGUIFeedback(std::move(cmd), &createdId)) {
                    mActiveRegionId = createdId;
                    if (!trackId.empty()) mActiveTrackId = trackId;
                    else if (auto [createdTrack, createdRegion] = findRegion(mProject, createdId); createdTrack && createdRegion)
                        mActiveTrackId = createdTrack->id;
                } else {
                    juce::String errMsg = mUndoStack.getLastErrorMsg();
                    if (errMsg.isEmpty()) errMsg = "Failed to import MIDI file.";
                    showImportError(errMsg);
                }
                resized();
                repaint();
            })
        );
    } else if (!isMidi) {
        double detectedBpm = 0.0;
        std::string questionText = "";
        // F47 stage 2: ask about the tempo the INSERT will use. Reading only the
        // filename here meant a pack-annotated loop was inserted stretched without
        // this question ever being asked, or asked about the wrong number.
        const MusiqueBox::LoopAnnotation dropAnnotation = MusiqueBox::lookupPackAnnotation(file);
        // F52 stage 2: the preview resolver and ImportAudioFileCommand already ask
        // the tempo map at the insertion beat. The GUI decision used bar one's
        // scalar BPM instead, so a drop after a tempo change could ask the wrong
        // question and then pass the wrong source tempo into the shared command.
        const double sectionBpm = mProject.tempoMap.getBpmAtBeat(startBeat, mProject.bpm);
        MusiqueBox::LoopBpmDecision decision = MusiqueBox::ImportAudioFileCommand::getBpmDecision(sectionBpm, file.getFileNameWithoutExtension().toStdString(), 0.0, "", detectedBpm, questionText, dropAnnotation.bpm);
        if (decision == MusiqueBox::LoopBpmDecision::question_pending) {
            const auto choice = MusiqueBox::loopTempoChoiceForPerson(detectedBpm, sectionBpm);
            juce::AlertWindow::showOkCancelBox(
                juce::AlertWindow::QuestionIcon,
                juce::String::fromUTF8(choice.title.c_str()),
                juce::String::fromUTF8(choice.message.c_str()),
                juce::String::fromUTF8(choice.matchButton.c_str()),
                juce::String::fromUTF8(choice.keepButton.c_str()),
                this,
                juce::ModalCallbackFunction::create([this, filePath, startBeat, trackId, isMidi, trackName, detectedBpm](int result) {
                    // R39: "Keep as recorded" passed sectionBpm (the SONG's tempo) as the file's own.
                    const auto answer = MusiqueBox::loopTempoForAnswer(result == 1, detectedBpm);
                    auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, "", answer.fileBpm, answer.policy);
                    std::string createdId;
                    if (executeCommandWithGUIFeedback(std::move(cmd), &createdId)) {
                        mActiveRegionId = createdId;
                        if (!trackId.empty()) mActiveTrackId = trackId;
                        else if (auto [createdTrack, createdRegion] = findRegion(mProject, createdId); createdTrack && createdRegion)
                            mActiveTrackId = createdTrack->id;
                    } else {
                        juce::String errMsg = mUndoStack.getLastErrorMsg();
                        if (errMsg.isEmpty()) errMsg = "Failed to import file.";
                        showImportError(errMsg);
                    }
                    resized();
                    repaint();
                })
            );
        } else {
            // An annotated loop is an asserted source tempo, even when no dialog
            // is needed. Passing sectionBpm here stamped it "already matched" and
            // skipped the stretch that preview preparation had disclosed.
            //
            // R38 N41: when nothing is known (no pack, no tempo in the name), this used to pass
            // sectionBpm, the SONG's tempo, as the file's own. The command took it as a stated
            // tempo and locked a 132 BPM vocal at 120 ("[Tempo-locked]"), so the grid lied and a
            // tempo change stretched the voice. Sowily: "whatever tempo it comes in at somehow
            // becomes a standard." 0 means "not known": the command plays it at its own speed
            // (the N32 rule the agent's door already had) and says so.
            const double sourceBpm = decision == MusiqueBox::LoopBpmDecision::applied
                                          && detectedBpm > 0.0
                                      ? detectedBpm : 0.0;
            auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, "", sourceBpm);
            std::string createdId;
            if (executeCommandWithGUIFeedback(std::move(cmd), &createdId)) {
                mActiveRegionId = createdId;
                if (!trackId.empty()) mActiveTrackId = trackId;
                else if (auto [createdTrack, createdRegion] = findRegion(mProject, createdId); createdTrack && createdRegion)
                    mActiveTrackId = createdTrack->id;
                if (sourceBpm <= 0.0) offerMeasuredTempo(createdId);   // R38 N41: measure what nobody knew
            } else {
                juce::String errMsg = mUndoStack.getLastErrorMsg();
                if (errMsg.isEmpty()) errMsg = "Failed to import file.";
                showImportError(errMsg);
            }
            resized();
            repaint();
        }
    } else {
        std::string tempoPolicy = "";
        if (isMidi) {
            if (pristine) tempoPolicy = "adopt";
            else tempoPolicy = "keep";
        }
        auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, tempoPolicy);
        std::string createdId;
        if (executeCommandWithGUIFeedback(std::move(cmd), &createdId)) {
            mActiveRegionId = createdId;
            if (!trackId.empty()) mActiveTrackId = trackId;
            else if (auto [createdTrack, createdRegion] = findRegion(mProject, createdId); createdTrack && createdRegion)
                mActiveTrackId = createdTrack->id;
        } else {
            juce::String errMsg = mUndoStack.getLastErrorMsg();
            if (errMsg.isEmpty()) errMsg = "Failed to import file. Ensure it is a valid, uncorrupted audio or MIDI file.";
            showImportError(errMsg);
        }
        resized();
        repaint();
    }
}

double MainComponent::getBeatForX(float x) const {
    return mTimelineTransform.getBeatForX(x);
}

double MainComponent::getRulerBeatSpacing() const {
    if (mTimelineTransform.pixelsPerBeat < 5.0f) return 8.0;
    if (mTimelineTransform.pixelsPerBeat < 10.0f) return 4.0;
    if (mTimelineTransform.pixelsPerBeat < 20.0f) return 2.0;
    return 1.0;
}

void MainComponent::drawRulerTicks(juce::Graphics& g, int topBarHeight, float timelineStartX, float maxTimelineWidth) {
    const Finish& f = mMetalLnf.finish();
    double startBeat = std::max(0.0, mTimelineTransform.getBeatForX(timelineStartX));
    double maxBeats = mTimelineTransform.getBeatForX(maxTimelineWidth);
    double spacing = getRulerBeatSpacing();
    
    for (double beat = std::floor(startBeat); beat <= maxBeats; beat += spacing) {
        float x = mTimelineTransform.getXForBeat(beat);
        if (x < timelineStartX || x > maxTimelineWidth) continue;
        
        // F32c s3: bars come from the time-signature map. This was a hardcoded
        // 4 -- not even the project's own numerator -- so a song in 3/4 got bar
        // lines every four beats and bar numbers to match.
        BarPosition pos = mProject.timeSignatureMap.barAtBeat(
            beat, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);
        bool isBar = (pos.beatInBar < 1e-6);
        g.setColour(f.line.withAlpha(isBar ? 0.9f : 0.45f));
        g.drawVerticalLine(static_cast<int>(x), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 30));

        // README ruler numbers: mono, 600 weight — bar numbers in ink, beat
        // subdivisions dimmer.
        g.setColour(isBar ? f.ink : f.ink.withAlpha(0.55f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::bold));
        juce::String txt = isBar ? juce::String(pos.bar) : juce::String(beat, 1);
        int yOffset = isBar ? 2 : 12;
        g.drawText(txt, static_cast<int>(x + 4), topBarHeight + yOffset, 50, 15, juce::Justification::left);
    }
}

void MainComponent::drawRuler(juce::Graphics& g) {
    int topBarHeight = static_cast<int>(getTopBarHeight());
    // README ruler: a metal strip with mono bar numbers. Cached so the grain
    // stripes aren't re-rendered every playback frame (skin rule S4).
    mMetalLnf.paintCachedPanel(g, { 0, topBarHeight, getWidth(), 30 }, false, 0.0f);
    g.setColour(mMetalLnf.finish().line);
    g.drawHorizontalLine(topBarHeight + 30, 0.0f, static_cast<float>(getWidth()));

    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxTimelineWidth = arrangeRightX();

    // Draw cycle region strip in ruler (Milestone F7)
    if (mProject.loopEnd > mProject.loopStart) {
        float cx1 = std::max(mTimelineTransform.getXForBeat(mProject.loopStart), timelineStartX);
        float cx2 = std::min(mTimelineTransform.getXForBeat(mProject.loopEnd), maxTimelineWidth);
        if (cx2 > cx1) {
            juce::Colour cycleCol = mProject.loopActive ? juce::Colour(0xfff59e0b) : juce::Colour(0x77f59e0b);
            g.setColour(cycleCol.withAlpha(mProject.loopActive ? 0.35f : 0.20f));
            g.fillRect(cx1, static_cast<float>(topBarHeight), cx2 - cx1, 15.0f);
            g.setColour(cycleCol);
            g.drawHorizontalLine(topBarHeight + 1, cx1, cx2);
            g.drawHorizontalLine(topBarHeight + 14, cx1, cx2);
            g.drawVerticalLine(static_cast<int>(cx1), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 15));
            g.drawVerticalLine(static_cast<int>(cx2), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 15));
        }
    }

    // Draw punch region strip in ruler (Milestone F16)
    if (mProject.punchOutBeat > mProject.punchInBeat) {
        float px1 = std::max(mTimelineTransform.getXForBeat(mProject.punchInBeat), timelineStartX);
        float px2 = std::min(mTimelineTransform.getXForBeat(mProject.punchOutBeat), maxTimelineWidth);
        if (px2 > px1) {
            juce::Colour punchCol = mProject.punchEnabled ? juce::Colour(0xffef4444) : juce::Colour(0x77ef4444);
            g.setColour(punchCol.withAlpha(mProject.punchEnabled ? 0.35f : 0.20f));
            g.fillRect(px1, static_cast<float>(topBarHeight + 15), px2 - px1, 15.0f);
            g.setColour(punchCol);
            g.drawHorizontalLine(topBarHeight + 15, px1, px2);
            g.drawHorizontalLine(topBarHeight + 29, px1, px2);
            g.drawVerticalLine(static_cast<int>(px1), static_cast<float>(topBarHeight + 15), static_cast<float>(topBarHeight + 30));
            g.drawVerticalLine(static_cast<int>(px2), static_cast<float>(topBarHeight + 15), static_cast<float>(topBarHeight + 30));
        }
    }

    drawRulerTicks(g, topBarHeight, timelineStartX, maxTimelineWidth);
    drawRangeEditBanner(g, topBarHeight);
}

/** R30 s1: while the ruler edits a range, say so ON the ruler -- a mode you
    can't see is the surprise this stage removes. Outlined in the range's own
    colour, with a solid dark label so its words stay readable on every Finish
    (white on #15171C is about 17:1). Side effects: paint only. */
void MainComponent::drawRangeEditBanner(juce::Graphics& g, int topBarHeight) {
    if (mRangeEditMode == RangeEditMode::None) return;
    const juce::Colour edge = mRangeEditMode == RangeEditMode::Punch ? juce::Colour(0xffef4444) : juce::Colour(0xfff59e0b);
    const juce::Rectangle<float> strip(arrangeLeftX(), static_cast<float>(topBarHeight),
                                       arrangeRightX() - arrangeLeftX(), 30.0f);
    g.setColour(edge);
    g.drawRect(strip.reduced(1.0f), 2.0f);
    const juce::String text(rangeEditModeBanner(mRangeEditMode));
    const juce::Font font(14.0f, juce::Font::bold);
    const float width = juce::GlyphArrangement::getStringWidth(font, text) + 20.0f;
    const auto label = juce::Rectangle<float>(strip.getRight() - width - 6.0f, strip.getY() + 4.0f, width, 22.0f);
    g.setColour(juce::Colour(0xff15171c));
    g.fillRoundedRectangle(label, 4.0f);
    g.setColour(edge);
    g.drawRoundedRectangle(label, 4.0f, 1.5f);
    g.setColour(juce::Colours::white);
    g.setFont(font);
    g.drawText(text, label, juce::Justification::centred, false);
}

void MainComponent::drawSectionLane(juce::Graphics& g) {
    const float top = getTopBarHeight() + 30.0f;
    const auto lane = juce::Rectangle<float>(arrangeLeftX(), top,
        arrangeRightX() - arrangeLeftX(), kSectionLaneHeight);
    g.setColour(juce::Colour(0xff20242b));
    g.fillRect(lane);
    g.setColour(mMetalLnf.finish().line.withAlpha(0.65f));
    g.drawHorizontalLine(static_cast<int>(lane.getBottom()), lane.getX(), lane.getRight());

    auto drawSpan = [&](double start, double length, const juce::String& name,
                        bool active, float alpha) {
        float left = std::max(mTimelineTransform.getXForBeat(start), lane.getX());
        float right = std::min(mTimelineTransform.getXForBeat(start + length), lane.getRight());
        if (right <= left) return;
        juce::Rectangle<float> rect(left, top + 3.0f, right - left, kSectionLaneHeight - 6.0f);
        auto colour = active ? juce::Colour(0xff00e5ff) : juce::Colour(0xff8b5cf6);
        g.setColour(colour.withAlpha(alpha)); g.fillRoundedRectangle(rect, 4.0f);
        g.setColour(colour.withAlpha(std::min(1.0f, alpha + 0.25f))); g.drawRoundedRectangle(rect, 4.0f, active ? 2.0f : 1.0f);
        g.setColour(juce::Colours::white.withAlpha(alpha)); g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(name, rect.reduced(5.0f, 0.0f), juce::Justification::centredLeft, true);
    };
    for (const auto& section : mProject.sections)
        drawSpan(section.startBeat, section.lengthBeats, section.name,
                 section.id == mActiveSectionId, 0.78f);
    if (mIsCreatingSection || mIsMovingSection || mIsResizingSectionStart || mIsResizingSectionEnd)
        drawSpan(mSectionPreviewStart, mSectionPreviewLength, "Section preview", true, 0.45f);
}

void MainComponent::drawRubberBandSelection(juce::Graphics& g) {
    if (!mIsRubberBandSelecting) return;
    auto rect = juce::Rectangle<float>::leftTopRightBottom(
        std::min(mRubberBandStart.x, mRubberBandCurrent.x),
        std::min(mRubberBandStart.y, mRubberBandCurrent.y),
        std::max(mRubberBandStart.x, mRubberBandCurrent.x),
        std::max(mRubberBandStart.y, mRubberBandCurrent.y));
    g.setColour(juce::Colour(0x2800e5ff)); g.fillRect(rect);
    g.setColour(juce::Colour(0xcc00e5ff)); g.drawRect(rect, 1.0f);
}

void MainComponent::drawGridLines(juce::Graphics& g) {
    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxTimelineWidth = arrangeRightX();
    double startBeat = mTimelineTransform.getBeatForX(timelineStartX);
    if (startBeat < 0.0) startBeat = 0.0;
    double maxBeats = mTimelineTransform.getBeatForX(maxTimelineWidth);
    
    double beatSpacing = 1.0;
    if (mTimelineTransform.pixelsPerBeat < 5.0f) {
        beatSpacing = 8.0;
    } else if (mTimelineTransform.pixelsPerBeat < 10.0f) {
        beatSpacing = 4.0;
    } else if (mTimelineTransform.pixelsPerBeat < 20.0f) {
        beatSpacing = 2.0;
    }
    
    float tracksTop = yPosForTrackIndex(0);
    float tracksBottom = tracksTop + totalTracksContentHeight();

    // Draw cycle region arrange background overlay (Milestone F7)
    if (mProject.loopActive && mProject.loopEnd > mProject.loopStart) {
        float cx1 = std::max(mTimelineTransform.getXForBeat(mProject.loopStart), timelineStartX);
        float cx2 = std::min(mTimelineTransform.getXForBeat(mProject.loopEnd), maxTimelineWidth);
        if (cx2 > cx1) {
            g.setColour(juce::Colour(0xfff59e0b).withAlpha(0.08f));
            g.fillRect(cx1, tracksTop, cx2 - cx1, tracksBottom - tracksTop);
        }
    }

    // Draw punch region arrange background overlay (Milestone F16)
    if (mProject.punchEnabled && mProject.punchOutBeat > mProject.punchInBeat) {
        float px1 = std::max(mTimelineTransform.getXForBeat(mProject.punchInBeat), timelineStartX);
        float px2 = std::min(mTimelineTransform.getXForBeat(mProject.punchOutBeat), maxTimelineWidth);
        if (px2 > px1) {
            g.setColour(juce::Colour(0xffef4444).withAlpha(0.08f));
            g.fillRect(px1, tracksTop, px2 - px1, tracksBottom - tracksTop);
        }

        // F34c s2: the run-up. Pressing record with a punch armed no longer
        // starts AT the punch -- it starts this far before it and plays in, so
        // there is somewhere to breathe. Drawn dimmer than the punch itself and
        // hatched at its left edge, because nothing here gets recorded; it is
        // the stretch you sing along to. Without it the transport appears to
        // jump backwards on record for no reason anyone can see.
        double preRoll = mEngine.getPreRollBeats();
        if (preRoll > 0.0) {
            double rollStart = std::max(0.0, mProject.punchInBeat - preRoll);
            float rx1 = std::max(mTimelineTransform.getXForBeat(rollStart), timelineStartX);
            float rx2 = std::min(px1, maxTimelineWidth);
            if (rx2 > rx1) {
                g.setColour(juce::Colour(0xffef4444).withAlpha(0.035f));
                g.fillRect(rx1, tracksTop, rx2 - rx1, tracksBottom - tracksTop);
                g.setColour(juce::Colour(0xffef4444).withAlpha(0.30f));
                g.drawVerticalLine(static_cast<int>(rx1), tracksTop, tracksBottom);
            }
        }

        // And the run-out, drawn the same way, because the transport now stops
        // itself at the end of it. A stop nobody asked for reads as a crash
        // unless the place it happens is on screen before it happens.
        double postRoll = mEngine.getPostRollBeats();
        if (postRoll > 0.0) {
            float tx1 = std::max(px2, timelineStartX);
            float tx2 = std::min(mTimelineTransform.getXForBeat(mProject.punchOutBeat + postRoll),
                                 maxTimelineWidth);
            if (tx2 > tx1) {
                g.setColour(juce::Colour(0xffef4444).withAlpha(0.035f));
                g.fillRect(tx1, tracksTop, tx2 - tx1, tracksBottom - tracksTop);
                g.setColour(juce::Colour(0xffef4444).withAlpha(0.30f));
                g.drawVerticalLine(static_cast<int>(tx2), tracksTop, tracksBottom);
            }
        }
    }

    for (double beat = std::floor(startBeat); beat <= maxBeats; beat += beatSpacing) {
        float x = mTimelineTransform.getXForBeat(beat);
        if (x >= timelineStartX && x <= maxTimelineWidth) {
            bool isBar = (std::fmod(beat, 4.0) == 0.0);
            // README arrange gridlines: bar lines white @5.5%, beats white @4%.
            g.setColour(juce::Colours::white.withAlpha(isBar ? 0.055f : 0.04f));
            g.drawVerticalLine(static_cast<int>(x), tracksTop, tracksBottom);
        }
    }

    if (mProject.tracks.empty()) {
        g.setColour(juce::Colours::white.withAlpha(0.35f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 14.0f, juce::Font::bold));
        juce::Rectangle<float> promptArea(timelineStartX + 20.0f, getTopBarHeight() + 60.0f, maxTimelineWidth - timelineStartX - 40.0f, 60.0f);
        g.drawText("Drag a loop in, or press R to record.", promptArea, juce::Justification::centred, true);
    }
}

void MainComponent::mouseDrag(const juce::MouseEvent& event) {
    auto pos = event.position;
    if (mIsDraggingRegion || mIsTrimmingLeft || mIsTrimmingRight || mIsRubberBandSelecting) {
        mLastDragPos = pos; mLastDragCtrl = event.mods.isCtrlDown(); mAutoscrollArmed = true;
    }
    if (mIsCreatingSection || mIsMovingSection || mIsResizingSectionStart || mIsResizingSectionEnd) {
        handleSectionMouseDrag(pos);
    } else if (mIsRubberBandSelecting) {
        mRubberBandCurrent = pos;
        updateRubberBandSelection();
        repaint();
    } else if (mIsDraggingScrollbar) {
        float maxScroll = maxVerticalScroll();
        if (maxScroll > 0.0f) {
            float trackAreaTop = arrangeRowsTopY();
            float trackAreaHeight = static_cast<float>(getHeight()) - trackAreaTop;
            float contentHeight = totalTracksContentHeight();
            float thumbHeight = std::max(20.0f, trackAreaHeight * (trackAreaHeight / contentHeight));
            float travelDistance = trackAreaHeight - thumbHeight;
            if (travelDistance > 0.0f) {
                float deltaY = pos.y - mScrollbarDragStartY;
                float deltaScroll = (deltaY / travelDistance) * maxScroll;
                mVerticalScrollY = std::clamp(mScrollbarDragStartScrollY + deltaScroll, 0.0f, maxScroll);
                mHeaderViewport.setViewPosition(0, static_cast<int>(mVerticalScrollY));
                layoutTrackHeaderWidgets();
                repaint();
            }
        }
    } else if (mIsScrubbingRuler) {
        handleDragScrubbingRuler(pos);
    } else if (mIsDraggingAutomationPoint) {
        handleAutomationPointDrag(pos);
    } else if (mIsDraggingRegion) {
        handleDragMovingRegion(pos, event.mods.isCtrlDown());
    } else if (mIsTrimmingLeft) {
        handleDragTrimmingLeft(pos);
    } else if (mIsTrimmingRight) {
        handleDragTrimmingRight(pos);
    } else if (mIsDraggingFadeIn) {
        handleDragFadeIn(pos);
    } else if (mIsDraggingFadeOut) {
        handleDragFadeOut(pos);
    } else if (mIsDraggingRegionGain) {
        handleDragRegionGain(pos);
    } else if (mIsDraggingLoopHandle) {
        handleDragLoopHandle(pos);
    } else if (mIsResizingTrackHeight) {
        handleDragResizingTrackHeight(pos);
    }
}

void MainComponent::mouseUp(const juce::MouseEvent& event) {
    mAutoscrollArmed = false; // F59 s3: releasing the mouse stops autoscroll at once
    mIsDraggingScrollbar = false;
    auto pos = event.position;
    mIsScrubbingRuler = false;
    if (mIsCreatingSection || mIsMovingSection || mIsResizingSectionStart || mIsResizingSectionEnd) {
        handleSectionMouseUp();
    } else if (mIsRubberBandSelecting) {
        mIsRubberBandSelecting = false;
        SelectionState result = mProject.selection;
        mProject.selection = mSelectionBeforeRubberBand;
        mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(result), mProject);
        repaint();
    } else if (mIsDraggingAutomationPoint) {
        finishAutomationPointDrag(pos);
    } else if (mIsDraggingRegion) {
        handleMouseUpDraggingRegion(pos, event.mods.isCtrlDown());
    } else if (mIsTrimmingLeft) {
        handleMouseUpTrimmingLeft(pos);
    } else if (mIsTrimmingRight) {
        handleMouseUpTrimmingRight(pos);
    } else if (mIsDraggingFadeIn) {
        handleMouseUpFadeIn();
    } else if (mIsDraggingFadeOut) {
        handleMouseUpFadeOut();
    } else if (mIsDraggingRegionGain) {
        handleMouseUpRegionGain();
    } else if (mIsDraggingLoopHandle) {
        handleMouseUpLoopHandle();
    } else if (mIsResizingTrackHeight) {
        handleMouseUpResizingTrackHeight();
    } else if (mRangeDrag.press != RulerPress::Seek) {
        finishRulerRangeDrag();
        repaint();
    }
}

void MainComponent::mouseMove(const juce::MouseEvent& event) {
    auto pos = event.position;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    // F59: the edge of a region says what it does -- the trim/stretch choice was invisible.
    const bool onEdge = pointerOnRegionEdge(pos);
    if (onEdge) setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
    if (onEdge && !mPointerWasOnRegionEdge) {
        mFlashMessage = "Region edge: drag to trim. Hold Alt while dragging to stretch instead (same pitch).";
        mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
        mFlashMessageTicks = 40;
    }
    mPointerWasOnRegionEdge = onEdge;
    if (trackIndexForResizeHandle(pos) >= 0) {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        return;
    }
    if (mAutomationMode) {
        if (automationPointUnderMouse(pos)) setMouseCursor(juce::MouseCursor::PointingHandCursor);
        return;
    }
    if (mScissorsMode) {
        setMouseCursor(juce::MouseCursor::CrosshairCursor);
        return;
    }
    auto* track = getTrackAtPosition(pos);
    if (!track) return;
    const float edgeThreshold = 8.0f;
    for (const auto& r : track->regions) {
        float rx = mTimelineTransform.getXForBeat(r.startBeat);
        float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
        if (pos.x >= rx && pos.x <= rx + rw) {
            if (pos.x <= rx + edgeThreshold || pos.x >= rx + rw - edgeThreshold) {
                setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
                return;
            }
        }
    }
}

// F59 s1: one grid for drags and nudges (ui/EditGrid.h); Bar follows the signature.
double MainComponent::snapBeat(double beat) const {
    return snapToEditGrid(beat, snapChoiceFromId(mSnapCombo.getSelectedId()), mProject.timeSignatureMap,
                          mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);
}

// Sums the row heights of every track before `index` (plus the fixed 80px
// header/ruler offset and the current scroll offset) to find where that
// track's row begins on screen. Tracks have variable, user-resizable
// heights (Phase 6 polish), so this replaces the old fixed `index * 45`.
float MainComponent::yPosForTrackIndex(int index) const {
    float y = arrangeRowsTopY() - mVerticalScrollY;
    int count = std::min(index, static_cast<int>(mProject.tracks.size()));
    for (int i = 0; i < count; ++i) {
        y += mProject.tracks[static_cast<size_t>(i)].rowHeight;
    }
    return y;
}

int MainComponent::trackIndexForMouseY(float mouseY) const {
    float y = arrangeRowsTopY() - mVerticalScrollY;
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        float h = mProject.tracks[i].rowHeight;
        if (mouseY >= y && mouseY < y + h) return static_cast<int>(i);
        y += h;
    }
    return -1;
}

float MainComponent::totalTracksContentHeight() const {
    float total = 0.0f;
    for (const auto& t : mProject.tracks) total += t.rowHeight;
    return total;
}

float MainComponent::maxVerticalScroll() const {
    float visibleHeight = static_cast<float>(mHeaderViewport.getHeight());
    if (visibleHeight <= 0.0f) {
        visibleHeight = std::max(0.0f, static_cast<float>(getHeight()) - (arrangeRowsTopY()));
    }
    return std::max(0.0f, totalTracksContentHeight() - visibleHeight);
}

void MainComponent::clampVerticalScroll() {
    mVerticalScrollY = std::clamp(mVerticalScrollY, 0.0f, maxVerticalScroll());
}

// Bottom-edge resize handle for each track row: a thin band spanning the
// header/timeline width. Kept separate from trackIndexForMouseY (which
// covers the whole row body) so a click near the border resizes rather
// than selecting/dragging whatever the row contains.
int MainComponent::trackIndexForResizeHandle(juce::Point<float> pos) const {
    if (pos.x < arrangeLeftX() || pos.x > arrangeRightX()) return -1;
    const float handleBand = 5.0f;
    float y = arrangeRowsTopY() - mVerticalScrollY;
    for (size_t i = 0; i < mProject.tracks.size(); ++i) {
        float h = mProject.tracks[i].rowHeight;
        if (pos.y >= y + h - handleBand && pos.y <= y + h) return static_cast<int>(i);
        y += h;
    }
    return -1;
}

bool MainComponent::startTrackResizeDrag(juce::Point<float> pos) {
    int idx = trackIndexForResizeHandle(pos);
    if (idx < 0) return false;
    auto& track = mProject.tracks[static_cast<size_t>(idx)];
    mIsResizingTrackHeight = true;
    mResizeTrackId = track.id;
    mResizeStartHeight = track.rowHeight;
    mResizeStartMouseY = pos.y;
    setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
    return true;
}

// Live-mutates rowHeight during the drag (no Command yet, matching the
// Phase 5 gesture rule); the Command is dispatched exactly once, on
// mouse-up, in handleMouseUpResizingTrackHeight.
void MainComponent::handleDragResizingTrackHeight(juce::Point<float> pos) {
    auto* track = findTrack(mProject, mResizeTrackId);
    if (!track) return;
    float delta = pos.y - mResizeStartMouseY;
    track->rowHeight = std::clamp(mResizeStartHeight + delta, kMinTrackRowHeight, kMaxTrackRowHeight);
    layoutTrackHeaders();   // geometry-only: reposition tiles to the new row height this
                            // frame -- skips syncTrackHeaders' per-tile setTrack() value
                            // refresh and console push, which don't change during a resize.
    repaint();
}

void MainComponent::handleMouseUpResizingTrackHeight() {
    mIsResizingTrackHeight = false;
    auto* track = findTrack(mProject, mResizeTrackId);
    if (!track) return;
    float finalHeight = track->rowHeight;
    track->rowHeight = mResizeStartHeight; // restore so the command captures the true old value for undo
    mUndoStack.executeCommand(std::make_unique<SetTrackRowHeightCommand>(mResizeTrackId, finalHeight), mProject);
    clampVerticalScroll();
    repaint();
}

Track* MainComponent::getTrackAtPosition(juce::Point<float> pos) {
    if (pos.y < (arrangeRowsTopY()) || pos.x < arrangeLeftX()) return nullptr;
    int trackIndex = trackIndexForMouseY(pos.y);
    if (trackIndex < 0) return nullptr;
    return &mProject.tracks[static_cast<size_t>(trackIndex)];
}

bool MainComponent::hitTestAndSelectRegion(juce::Point<float> pos, const juce::MouseEvent& event) {
    if (pos.x < arrangeLeftX()) return false;
    auto* track = getTrackAtPosition(pos);
    if (!track) {
        mActiveRegionId = "";
        mActiveTrackId = "";
        return true;
    }
    return checkRegionHit(*track, pos, event);
}

bool MainComponent::checkRegionHit(Track& track, juce::Point<float> pos, const juce::MouseEvent& event) {
    double clickBeat = getBeatForX(pos.x);
    for (auto& r : track.regions) {
        float rx = mTimelineTransform.getXForBeat(r.startBeat);
        float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
        if (pos.x >= rx && pos.x <= rx + rw) {
            mActiveRegionId = r.id;
            setActiveTrack(track.id);

            if (event.mods.isShiftDown() && !event.mods.isPopupMenu()) {
                SelectionState selection = mProject.selection;
                auto found = std::find(selection.selectedRegionIds.begin(), selection.selectedRegionIds.end(), r.id);
                if (found == selection.selectedRegionIds.end()) selection.selectedRegionIds.push_back(r.id);
                else selection.selectedRegionIds.erase(found);
                selection.selectedTrackIds.clear();
                for (const auto& id : selection.selectedRegionIds) {
                    auto [selectedTrack, selectedRegion] = findRegion(mProject, id);
                    if (selectedTrack && std::find(selection.selectedTrackIds.begin(), selection.selectedTrackIds.end(), selectedTrack->id)
                        == selection.selectedTrackIds.end()) selection.selectedTrackIds.push_back(selectedTrack->id);
                }
                mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(selection), mProject);
                return true;
            }

            const bool alreadySelected = std::find(mProject.selection.selectedRegionIds.begin(),
                mProject.selection.selectedRegionIds.end(), r.id) != mProject.selection.selectedRegionIds.end();
            if (!event.mods.isPopupMenu() && !(r.takesExpanded && r.takes.size() > 1)
                && (!alreadySelected || mProject.selection.selectedRegionIds.size() <= 1)) {
                SelectionState selection; selection.selectedRegionIds = {r.id}; selection.selectedTrackIds = {track.id};
                mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(selection), mProject);
            }

            // Milestone F2: Stale Badge click routing
            if (r.type == RegionType::Audio && r.isGenerated) {
                juce::Rectangle<float> rect(rx, yPosForTrackIndex(trackIndexForMouseY(pos.y)) + 4.0f, rw, track.rowHeight - 13.0f);
                juce::Rectangle<float> badgeRect(rect.getRight() - 18.0f, rect.getY() + 3.0f, 14.0f, 14.0f);
                if (badgeRect.contains(pos)) {
                    uint64_t curUndoVer = mUndoStack.getVersion();
                    auto cacheIt = mStalenessCache.find(r.id);
                    if (cacheIt == mStalenessCache.end() || cacheIt->second.undoVersion != curUndoVer) {
                        state::StalenessResult res = state::evaluateStaleness(mProject, r);
                        mStalenessCache[r.id] = StalenessCacheEntry{ curUndoVer, res };
                    }
                    if (mStalenessCache[r.id].result.isStale) {
                        regenerateVocalTake(r.id, true);
                        return true;
                    }
                }
            }

            // take lane swipe: historical reachability label, not an implemented swipe gesture.
            // Lane clicks select one performance; phrase comping uses the Splice Takes menu.
            if (r.takesExpanded && r.takes.size() > 1 && !event.mods.isPopupMenu()) {
                float trackY = yPosForTrackIndex(trackIndexForMouseY(pos.y)) + 4.0f;
                float trackH = track.rowHeight - 13.0f;
                float laneH = trackH / static_cast<float>(r.takes.size());
                int clickedTakeIdx = std::clamp(static_cast<int>((pos.y - trackY) / laneH), 0, static_cast<int>(r.takes.size() - 1));
                std::string targetTakeId = r.takes[static_cast<size_t>(clickedTakeIdx)].takeId;
                if (targetTakeId != r.activeTakeId) {
                    mEngine.previews().stopAll();
                    executeCommandWithGUIFeedback(std::make_unique<SelectTakeCommand>(r.id, targetTakeId, true));
                } else if (!alreadySelected) {
                    SelectionState selection; selection.selectedRegionIds = {r.id}; selection.selectedTrackIds = {track.id};
                    mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(selection), mProject);
                }
                return true;
            }

            if (event.mods.isPopupMenu()) {
                if (!alreadySelected) {
                    SelectionState selection;
                    selection.selectedRegionIds = {r.id};
                    selection.selectedTrackIds = {track.id};
                    mUndoStack.executeCommand(std::make_unique<SetSelectionCommand>(selection), mProject);
                }
                showRegionContextMenu(r, track, pos);
                return true;
            }
            // F59 s1: a locked or frozen track's region stays selectable, but no
            // gesture starts -- a region that slides and then snaps back reads as
            // a glitch. Say why instead, in the same words the agent would get.
            if (const auto refusal = protectedTrackRefusal(track, "Edit"); !refusal.empty()) {
                flashWarning(refusal);
                return true;
            }
            if (mScissorsMode) {
                executeCommandWithGUIFeedback(std::make_unique<SplitRegionCommand>(r.id, clickBeat, ""));
                return true;
            }
            if (!mAutomationMode && startRegionEditHandleDrag(track, r, pos, rx, rw)) {
                return true;
            }
            mIsDraggingSelection = mProject.selection.selectedRegionIds.size() > 1
                && std::find(mProject.selection.selectedRegionIds.begin(), mProject.selection.selectedRegionIds.end(), r.id)
                    != mProject.selection.selectedRegionIds.end();
            mSelectionDragStarts.clear();
            if (mIsDraggingSelection) for (const auto& id : mProject.selection.selectedRegionIds) {
                auto [selectedTrack, selectedRegion] = findRegion(mProject, id);
                if (selectedRegion) mSelectionDragStarts[id] = selectedRegion->startBeat;
            }
            startRegionDragOrTrim(track, r, clickBeat, pos.x - rx, event.mods.isAltDown());
            return true;
        }
    }
    mActiveRegionId = "";
    setActiveTrack(track.id);
    if (event.mods.isPopupMenu()) {
        showEmptySpaceContextMenu(track, clickBeat);
        return true;
    }
    if (event.getNumberOfClicks() == 2 && track.type == TrackType::Midi) {
        double snapBeatVal = snapBeat(clickBeat);
        mUndoStack.executeCommand(std::make_unique<CreateMidiRegionCommand>(track.id, snapBeatVal, 4.0, ""), mProject);
        return true;
    }
    mSelectionBeforeRubberBand = mProject.selection;
    mProject.selection.clear();
    mIsRubberBandSelecting = true;
    mRubberBandStart = pos;
    mRubberBandCurrent = pos;
    return true;
}

float MainComponent::rowTopYForMouseY(float mouseY) const {
    int index = trackIndexForMouseY(mouseY);
    return index >= 0 ? yPosForTrackIndex(index) : mouseY;
}

namespace {
enum class RegionHandle { None, Loop, FadeOut, FadeIn, Gain };

// Priority order matters: loop and fade corners are small sub-regions of the
// body, checked first so they win over the wider gain line and the fallback
// move/trim body hit. Caller already guarantees pos.x is within [rx, rx+rw].
RegionHandle hitTestRegionHandle(const Region& r, juce::Point<float> pos, float rx, float rw, float rectY, float rectBottom) {
    float cornerW = std::min(14.0f, rw * 0.4f);
    if (pos.x >= rx + rw - 10.0f && pos.y >= rectBottom - 10.0f && pos.y <= rectBottom) return RegionHandle::Loop;
    if (pos.x >= rx + rw - cornerW && pos.y >= rectY && pos.y <= rectY + 14.0f) return RegionHandle::FadeOut;
    if (pos.x <= rx + cornerW && pos.y >= rectY && pos.y <= rectY + 14.0f) return RegionHandle::FadeIn;
    float gainY = rectBottom - (std::clamp(r.gain, 0.0f, 2.0f) / 2.0f) * (rectBottom - rectY);
    if (pos.x >= rx + 16.0f && pos.x <= rx + rw - 16.0f && pos.y >= gainY - 4.0f && pos.y <= gainY + 4.0f) {
        return RegionHandle::Gain;
    }
    return RegionHandle::None;
}
} // namespace

// Hit-tests the gain line and the fade-in/fade-out/loop corner handles on an
// audio region. Regions narrower than 40px skip handles entirely; there is no
// room to grab one without fighting the edge-trim zones.
bool MainComponent::startRegionEditHandleDrag(Track& track, Region& r, juce::Point<float> pos, float rx, float rw) {
    if (rw < 40.0f) return false;
    float rectY = rowTopYForMouseY(pos.y) + 4.0f;
    float rectBottom = rectY + track.rowHeight - 13.0f;
    RegionHandle hit = hitTestRegionHandle(r, pos, rx, rw, rectY, rectBottom);
    if (hit == RegionHandle::None) return false;

    mActiveRegionId = r.id;
    setActiveTrack(track.id);
    mDragRegionId = r.id;
    mDragStartTrackId = track.id;
    mDragStartRegionState = r;
    mDragRegionRowY = rectY - 4.0f;

    mIsDraggingLoopHandle = (hit == RegionHandle::Loop);
    mIsDraggingFadeOut = (hit == RegionHandle::FadeOut);
    mIsDraggingFadeIn = (hit == RegionHandle::FadeIn);
    mIsDraggingRegionGain = (hit == RegionHandle::Gain);
    return true;
}

void MainComponent::startRegionDragOrTrim(Track& track, Region& r, double clickBeat, float clickOffsetPixels, bool stretch) {
    mEdgeDragStretches = stretch;
    mActiveRegionId = r.id;
    setActiveTrack(track.id);
    mDragRegionId = r.id;
    mDragStartTrackId = track.id;
    mDragStartBeat = r.startBeat;
    mDragStartLength = r.lengthBeats;
    mDragOffsetBeats = clickBeat - r.startBeat;
    mDragStartRegionState = r;
    if (mPianoRollEditor && mPianoRollEditor->isVisible()) {
        if (r.type == RegionType::Midi) mPianoRollEditor->setRegion(track.id, r.id);
        else { mPianoRollEditor->setVisible(false); resized(); }
    }
    float rw = mTimelineTransform.getWidthForBeats(r.lengthBeats);
    if (clickOffsetPixels <= 8.0f) {
        mIsDraggingSelection = false;
        mIsTrimmingLeft = true;
    } else if (clickOffsetPixels >= rw - 8.0f) {
        mIsDraggingSelection = false;
        mIsTrimmingRight = true;
    } else {
        mIsDraggingRegion = true;
    }
}

void MainComponent::handleDragScrubbingRuler(juce::Point<float> pos) {
    double beat = getBeatForX(pos.x);
    if (beat < 0.0) return;
    // R30 s1: only a drag that began in Edit Cycle/Punch Range touches a range;
    // an ordinary drag just follows the hand with the playhead.
    if (mRangeDrag.press != RulerPress::Seek) previewRulerRangeDrag(beat);
    mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, beat), mProject);
    repaint();
}

/** Starts a range drag if the ruler is in an edit mode (R30 s1).
    Inputs: pixel x and beat of the press. Side effects: mRangeDrag only --
    the range itself does not change until the hand moves. In None mode this
    records a Seek and returns: the press only moves the playhead. */
void MainComponent::beginRulerRangeDrag(float x, double beat) {
    mRangeDrag = {};
    const bool punch = mRangeEditMode == RangeEditMode::Punch;
    const double start = punch ? mProject.punchInBeat : mProject.loopStart;
    const double end = punch ? mProject.punchOutBeat : mProject.loopEnd;
    const RulerRangeOnScreen onScreen{ end > start,
        mTimelineTransform.getXForBeat(start), mTimelineTransform.getXForBeat(end) };
    mRangeDrag.press = classifyRulerPress(mRangeEditMode, x, onScreen, 6.0f);
    mRangeDrag.punch = punch;
    mRangeDrag.origStart = start;
    mRangeDrag.origEnd = end;
    mRangeDrag.anchorBeat = snapBeat(beat);
    mRangeDrag.grabOffset = beat - start;
}

/** Moves the bracket under the hand while dragging. It never turns cycle or
    punch ON: editing a range and playing it are separate choices (R30 s1).
    Inputs: the beat under the pointer. Side effects: the project's range
    fields and the engine's copy of them, both put back on release. */
void MainComponent::previewRulerRangeDrag(double beat) {
    const auto& d = mRangeDrag;
    double s = d.origStart, e = d.origEnd;
    const double here = snapBeat(beat);
    switch (d.press) {
        case RulerPress::CreateRange:
            s = std::min(d.anchorBeat, here);
            e = std::max(d.anchorBeat, here);
            if (e - s < 0.25) return;   // a wobble under a sixteenth is not a range
            break;
        case RulerPress::DragStart:
            if (here >= d.origEnd - 0.25) return;
            s = std::max(0.0, here);
            break;
        case RulerPress::DragEnd:
            if (here <= d.origStart + 0.25) return;
            e = std::min(kMaxTimelineBeats, here);   // F73: the cycle command's own limit
            break;
        case RulerPress::MoveRange:
            s = std::max(0.0, snapBeat(beat - d.grabOffset));
            e = s + (d.origEnd - d.origStart);
            break;
        case RulerPress::Seek:
            return;
    }
    writeRulerRange(d.punch, s, e);
}

/** Release: put the original range back, then commit the new one as ONE undo
    step. A press that never moved commits nothing -- a click is a seek, it no
    longer toggles cycle or punch. Side effects: undo stack, engine. */
void MainComponent::finishRulerRangeDrag() {
    const auto d = mRangeDrag;
    mRangeDrag = {};
    const double s = d.punch ? mProject.punchInBeat : mProject.loopStart;
    const double e = d.punch ? mProject.punchOutBeat : mProject.loopEnd;
    writeRulerRange(d.punch, d.origStart, d.origEnd);
    if (s == d.origStart && e == d.origEnd) return;
    if (d.punch) {
        executeCommandWithGUIFeedback(std::make_unique<SetPunchBoundsCommand>(mEngine, s, e));
    } else {
        executeCommandWithGUIFeedback(std::make_unique<SetCycleRegionCommand>(s, e, &mEngine));
    }
}

/** Escape during a drag: the range goes back exactly where it was, nothing is
    committed. Side effects: project range fields, engine. */
void MainComponent::cancelRulerRangeDrag() {
    if (mRangeDrag.press == RulerPress::Seek) return;
    writeRulerRange(mRangeDrag.punch, mRangeDrag.origStart, mRangeDrag.origEnd);
    mRangeDrag = {};
}

/** Writes a cycle or punch range into the project and the engine, without an
    undo step (drag preview and restore only). */
void MainComponent::writeRulerRange(bool punch, double start, double end) {
    if (punch) {
        mProject.punchInBeat = start;
        mProject.punchOutBeat = end;
    } else {
        mProject.loopStart = start;
        mProject.loopEnd = end;
    }
    publishRangeToEngine(punch);
}

/** Copies the project's current cycle or punch range to the engine. */
void MainComponent::publishRangeToEngine(bool punch) {
    if (punch) {
        mEngine.applyPunchState(mProject);
    } else {
        mEngine.setCycleRegion(mProject.loopStart, mProject.loopEnd);
    }
}

/** Enter or leave range editing (menu ticks). Picking the mode that is already
    on leaves it. Side effects: cancels a drag in progress, status, repaint. */
void MainComponent::setRangeEditMode(RangeEditMode mode) {
    cancelRulerRangeDrag();
    mRangeEditMode = (mode == mRangeEditMode) ? RangeEditMode::None : mode;
    if (mRangeEditMode == RangeEditMode::None) {
        showFlash("Ruler back to normal: clicking it moves the playhead only.", MetalStatusBar::Severity::Ok);
    } else {
        showFlash(rangeEditModeBanner(mRangeEditMode), MetalStatusBar::Severity::Warn);
    }
    repaint();
}

/** Playback > Clear Cycle. One undo step; also leaves Edit Cycle Range. */
void MainComponent::clearCycleRange() {
    if (mRangeEditMode == RangeEditMode::Cycle) setRangeEditMode(RangeEditMode::Cycle);
    executeCommandWithGUIFeedback(std::make_unique<ClearCycleCommand>(&mEngine));
    showFlash("Cycle cleared. Playback > Edit Cycle Range sets a new one.", MetalStatusBar::Severity::Ok);
    repaint();
}

void MainComponent::restoreRegionToStartState() {
    auto [currTrack, region] = findRegion(mProject, mDragRegionId);
    if (region) {
        if (currTrack->id != mDragStartTrackId) {
            currTrack->regions.erase(std::find_if(currTrack->regions.begin(), currTrack->regions.end(),
                [this](const Region& r) { return r.id == mDragRegionId; }));
            auto* startTrack = findTrack(mProject, mDragStartTrackId);
            if (startTrack) startTrack->regions.push_back(mDragStartRegionState);
        } else {
            *region = mDragStartRegionState;
        }
    }
}

void MainComponent::handleDragMovingRegion(juce::Point<float> pos, bool isCtrlDown) {
    double mouseBeat = getBeatForX(pos.x);
    double snappedStartBeat = std::max(0.0, snapBeat(mouseBeat - mDragOffsetBeats));
    if (mIsDraggingSelection && !isCtrlDown) {
        const double delta = snappedStartBeat - mDragStartBeat;
        for (const auto& [id, original] : mSelectionDragStarts) {
            auto [track, region] = findRegion(mProject, id);
            if (region) region->startBeat = original + delta;
        }
        repaint();
        return;
    }
    auto* targetTrack = getTrackAtPosition(pos);
    if (!targetTrack) return;
    if (isCtrlDown) {
        mShowDragPreview = true;
        mPreviewStartBeat = snappedStartBeat;
        mPreviewLengthBeats = mDragStartLength;
        mPreviewTrackId = targetTrack->id;
        mPreviewType = mDragStartRegionState.type;
    } else {
        mShowDragPreview = false;
        restoreRegionToStartState();
        auto [newCurrTrack, newRegion] = findRegion(mProject, mDragRegionId);
        if (newRegion) {
            newRegion->startBeat = snappedStartBeat;
            if (newCurrTrack->id != targetTrack->id && newCurrTrack->type == targetTrack->type) {
                Region temp = *newRegion;
                newCurrTrack->regions.erase(std::find_if(newCurrTrack->regions.begin(), newCurrTrack->regions.end(),
                    [this](const Region& r) { return r.id == mDragRegionId; }));
                targetTrack->regions.push_back(temp);
            }
        }
    }
    repaint();
}

void MainComponent::handleDragTrimmingLeft(juce::Point<float> pos) {
    double mouseBeat = getBeatForX(pos.x);
    double endBeat = mDragStartBeat + mDragStartLength;
    double snappedStartBeat = std::max(0.0, snapBeat(mouseBeat));
    if (snappedStartBeat >= endBeat) snappedStartBeat = endBeat - 0.25;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (region) {
        double shift = snappedStartBeat - mDragStartBeat;
        *region = mDragStartRegionState;
        region->startBeat = snappedStartBeat;
        region->lengthBeats = endBeat - snappedStartBeat;
        showEdgeDragHint(endBeat - snappedStartBeat);
        if (mEdgeDragStretches) {
            // Stretch preview: only the outline moves; content is rescaled on release.
        } else if (region->type == RegionType::Midi) {
            for (auto& n : region->midiNotes) n.startBeat -= shift;
        } else {
            region->clipStartBeat += shift;
        }
    }
    repaint();
}

/** F59: true when the pointer sits in a region's 8-pixel trim/stretch edge zone. */
bool MainComponent::pointerOnRegionEdge(juce::Point<float> pos) const {
    const int index = trackIndexForMouseY(pos.y);
    if (index < 0 || index >= static_cast<int>(mProject.tracks.size()) || pos.x < mTimelineTransform.timelineStartX) return false;
    for (const auto& r : mProject.tracks[static_cast<size_t>(index)].regions) {
        const float left = mTimelineTransform.getXForBeat(r.startBeat);
        const float right = left + mTimelineTransform.getWidthForBeats(r.lengthBeats);
        if (pos.x >= left && pos.x <= right && (pos.x - left <= 8.0f || right - pos.x <= 8.0f)) return true;
    }
    return false;
}

/** F59: while an edge is dragged, the status bar says which of the two it is doing. */
void MainComponent::showEdgeDragHint(double newLengthBeats) {
    if (mEdgeDragStretches && mDragStartLength > 0.0)
        mFlashMessage = "Stretching to " + juce::String(static_cast<int>(std::lround(newLengthBeats / mDragStartLength * 100.0)))
                      + "% of its length (same pitch) - let go to apply.";
    else
        mFlashMessage = "Trimming. Hold Alt while you drag an edge to stretch the region instead.";
    mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
    mFlashMessageTicks = 30;
}

void MainComponent::handleDragTrimmingRight(juce::Point<float> pos) {
    double mouseBeat = getBeatForX(pos.x);
    double snappedEndBeat = snapBeat(mouseBeat);
    if (snappedEndBeat <= mDragStartBeat) snappedEndBeat = mDragStartBeat + 0.25;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (region) {
        *region = mDragStartRegionState;
        region->lengthBeats = snappedEndBeat - mDragStartBeat;
    }
    showEdgeDragHint(snappedEndBeat - mDragStartBeat);
    repaint();
}

void MainComponent::handleDragFadeIn(juce::Point<float> pos) {
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double beatOffset = getBeatForX(pos.x) - mDragStartRegionState.startBeat;
    region->fadeInBeats = std::clamp(beatOffset, 0.0, mDragStartRegionState.lengthBeats);
    repaint();
}

void MainComponent::handleDragFadeOut(juce::Point<float> pos) {
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double regionEndBeat = mDragStartRegionState.startBeat + mDragStartRegionState.lengthBeats;
    double beatOffset = regionEndBeat - getBeatForX(pos.x);
    region->fadeOutBeats = std::clamp(beatOffset, 0.0, mDragStartRegionState.lengthBeats);
    repaint();
}

void MainComponent::handleDragRegionGain(juce::Point<float> pos) {
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region || !track) return;
    float rectY = mDragRegionRowY + 4.0f;
    float rectH = track->rowHeight - 13.0f;
    float normalized = std::clamp((rectY + rectH - pos.y) / rectH, 0.0f, 1.0f);
    region->gain = normalized * 2.0f;
    repaint();
}

void MainComponent::handleDragLoopHandle(juce::Point<float> pos) {
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double beatOffset = getBeatForX(pos.x) - mDragStartRegionState.startBeat;
    region->loopLengthBeats = std::clamp(beatOffset, 0.0, mDragStartRegionState.lengthBeats);
    region->loopEnabled = region->loopLengthBeats > 0.05;
    repaint();
}

void MainComponent::handleMouseUpDraggingRegion(juce::Point<float> pos, bool isCtrlDown) {
    mIsDraggingRegion = false;
    mShowDragPreview = false;
    if (mIsDraggingSelection && !isCtrlDown) {
        auto [track, active] = findRegion(mProject, mDragRegionId);
        const double finalStart = active ? active->startBeat : mDragStartBeat;
        const double delta = finalStart - mDragStartBeat;
        for (const auto& [id, original] : mSelectionDragStarts) {
            auto [selectedTrack, region] = findRegion(mProject, id);
            if (region) region->startBeat = original;
        }
        mIsDraggingSelection = false;
        moveSelectedRegions(delta);
        repaint();
        return;
    }
    mIsDraggingSelection = false;
    restoreRegionToStartState();
    double snappedStartBeat = std::max(0.0, snapBeat(getBeatForX(pos.x) - mDragOffsetBeats));
    auto* targetTrack = getTrackAtPosition(pos);
    if (!targetTrack) return;
    if (isCtrlDown) {
        if (isCompatible(targetTrack->type, mDragStartRegionState.type)) {
            executeCommandWithGUIFeedback(std::make_unique<DuplicateRegionCommand>(mDragRegionId, "", snappedStartBeat, targetTrack->id));
        }
    } else {
        if (isCompatible(targetTrack->type, mDragStartRegionState.type)) {
            // F59 s1: a refused move (locked target, say) must not leave a crossfade behind.
            if (!executeCommandWithGUIFeedback(std::make_unique<MoveRegionCommand>(mDragRegionId, targetTrack->id, snappedStartBeat))) {
                repaint();
                return;
            }
            // crossfade: drag handles on region bounds -> SetRegionCrossfadeCommand
            // Auto-create equal-power crossfade if region overlaps adjacent region
            if (targetTrack->type == TrackType::Audio) {
                for (const auto& other : targetTrack->regions) {
                    if (other.id != mDragRegionId && other.type == RegionType::Audio) {
                        if (other.startBeat < snappedStartBeat && (other.startBeat + other.lengthBeats) > snappedStartBeat) {
                            double overlap = (other.startBeat + other.lengthBeats) - snappedStartBeat;
                            executeCommandWithGUIFeedback(std::make_unique<SetRegionCrossfadeCommand>(mDragRegionId, overlap, "equal_power"));
                            break;
                        }
                    }
                }
            }
        }
    }
    repaint();
}

void MainComponent::handleMouseUpTrimmingLeft(juce::Point<float> pos) {
    mIsTrimmingLeft = false;
    restoreRegionToStartState();
    double endBeat = mDragStartBeat + mDragStartLength;
    double snappedStartBeat = std::max(0.0, snapBeat(getBeatForX(pos.x)));
    if (snappedStartBeat >= endBeat) snappedStartBeat = endBeat - 0.25;
    if (mEdgeDragStretches)
        executeCommandWithGUIFeedback(std::make_unique<StretchRegionCommand>(mDragRegionId, snappedStartBeat, endBeat));
    else
        executeCommandWithGUIFeedback(std::make_unique<TrimRegionCommand>(mDragRegionId, snappedStartBeat, endBeat));
    mEdgeDragStretches = false;
    repaint();
}

void MainComponent::handleMouseUpTrimmingRight(juce::Point<float> pos) {
    mIsTrimmingRight = false;
    restoreRegionToStartState();
    double snappedEndBeat = snapBeat(getBeatForX(pos.x));
    if (snappedEndBeat <= mDragStartBeat) snappedEndBeat = mDragStartBeat + 0.25;
    if (mEdgeDragStretches)
        executeCommandWithGUIFeedback(std::make_unique<StretchRegionCommand>(mDragRegionId, mDragStartBeat, snappedEndBeat));
    else
        executeCommandWithGUIFeedback(std::make_unique<TrimRegionCommand>(mDragRegionId, mDragStartBeat, snappedEndBeat));
    mEdgeDragStretches = false;
    repaint();
}

void MainComponent::handleMouseUpFadeIn() {
    mIsDraggingFadeIn = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double newFadeIn = region->fadeInBeats;
    *region = mDragStartRegionState;
    executeCommandWithGUIFeedback(std::make_unique<SetAudioRegionFadesCommand>(mDragRegionId, newFadeIn, region->fadeOutBeats));
    repaint();
}

void MainComponent::handleMouseUpFadeOut() {
    mIsDraggingFadeOut = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double newFadeOut = region->fadeOutBeats;
    *region = mDragStartRegionState;
    executeCommandWithGUIFeedback(std::make_unique<SetAudioRegionFadesCommand>(mDragRegionId, region->fadeInBeats, newFadeOut));
    repaint();
}

void MainComponent::handleMouseUpRegionGain() {
    mIsDraggingRegionGain = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    float newGain = region->gain;
    *region = mDragStartRegionState;
    executeCommandWithGUIFeedback(std::make_unique<SetAudioRegionGainCommand>(mDragRegionId, newGain));
    repaint();
}

void MainComponent::handleMouseUpLoopHandle() {
    mIsDraggingLoopHandle = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    bool newLoopEnabled = region->loopEnabled;
    double newLoopLength = region->loopLengthBeats;
    *region = mDragStartRegionState;
    executeCommandWithGUIFeedback(std::make_unique<SetRegionLoopCommand>(mDragRegionId, newLoopEnabled, newLoopLength));
    repaint();
}

void MainComponent::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel) {
    if (event.eventComponent != this) {
        // Event came from track header viewport/subcomponents (listened via addMouseListener)
        // Scroll vertically only to prevent horizontal zoom/scroll calculations with wrong coordinates
        if (wheel.deltaY != 0.0f) {
            float maxScroll = maxVerticalScroll();
            if (maxScroll > 0.0f) {
                mVerticalScrollY -= wheel.deltaY * 60.0f;
                clampVerticalScroll();
                mHeaderViewport.setViewPosition(0, static_cast<int>(mVerticalScrollY));
                layoutTrackHeaderWidgets();
                repaint();
            }
        }
        return;
    }

    if (event.mods.isCtrlDown()) {
        float zoomFactor = 1.0f + wheel.deltaY * 0.2f;
        float newPixelsPerBeat = std::clamp(mTimelineTransform.pixelsPerBeat * zoomFactor, 2.0f, 200.0f);

        double mouseBeat = getBeatForX(event.position.x);
        mTimelineTransform.pixelsPerBeat = newPixelsPerBeat;
        float newMouseX = mTimelineTransform.getXForBeat(mouseBeat);
        mTimelineTransform.scrollX += (newMouseX - event.position.x);
        if (mTimelineTransform.scrollX < 0.0f) mTimelineTransform.scrollX = 0.0f;

        repaint();
    } else if (event.mods.isShiftDown()) {
        // Shift+wheel: most mice have no horizontal wheel, so the vertical
        // wheel delta drives horizontal scroll instead (Phase 6 polish).
        mTimelineTransform.scrollX -= wheel.deltaY * 60.0f;
        if (mTimelineTransform.scrollX < 0.0f) mTimelineTransform.scrollX = 0.0f;
        repaint();
    } else {
        mTimelineTransform.scrollX -= wheel.deltaX * 30.0f;
        if (mTimelineTransform.scrollX < 0.0f) mTimelineTransform.scrollX = 0.0f;
        mVerticalScrollY -= wheel.deltaY * 60.0f;
        clampVerticalScroll();
        // Move the left-column tiles by the SAME offset so they scroll in
        // lockstep with the arrange rows (rule G3).
        mHeaderViewport.setViewPosition(0, static_cast<int>(mVerticalScrollY));
        // Reposition the track-header routing combos to follow the scrolled
        // rows, instead of leaving them pinned at a stale Y (defect D2).
        layoutTrackHeaderWidgets();
        repaint();
    }
}

void MainComponent::updateMetronomeButtonsState() {
    mMetronomeButton.setToggleState(mProject.metronomeEnabled, juce::dontSendNotification);
    mCountInButton.setToggleState(mProject.countInEnabled, juce::dontSendNotification);

    // How many bars of click are coming, said on the control rather than left
    // for the user to find out by pressing record. The caption is only touched
    // when the toolbar is showing captions at all -- an empty one means the
    // toolbar is in its icon-only layout and writing text there would break it.
    if (mCountInButton.getButtonText().isNotEmpty()) {
        mCountInButton.setButtonText(mProject.countInEnabled
            ? "Count-In " + juce::String(mProject.countInBars)
            : juce::String("Count-In"));
    }

    // F34c s2b: and because that caption is ALWAYS empty -- `setToolbarLabeled`
    // is never called with true -- the branch above has never once run, and the
    // count lived only in a tooltip. The badge is drawn next to the icon by
    // MetalLookAndFeel, so the number is on screen without hovering for it.
    // Repainted only when it changes: this runs on every timer tick.
    juce::String badge = mProject.countInEnabled ? juce::String(mProject.countInBars)
                                                 : juce::String();
    if (mCountInButton.getProperties()["iconBadge"].toString() != badge) {
        mCountInButton.getProperties().set("iconBadge", badge);
        mCountInButton.repaint();
    }
    mCountInButton.setTooltip(mProject.countInEnabled
        ? "Count-In Bars ON: " + juce::String(mProject.countInBars)
            + (mProject.countInBars == 1 ? " bar. Click to turn off; Shift-click changes length"
                                        : " bars. Click to turn off; Shift-click changes length")
        : juce::String("Count-In Bars OFF. Click to turn on; Shift-click changes length"));
    
    auto styleButton = [](juce::TextButton& btn, juce::Colour bg, juce::Colour fg) {
        btn.setColour(juce::TextButton::buttonColourId, bg);
        btn.setColour(juce::TextButton::textColourOffId, fg);
        btn.setColour(juce::TextButton::buttonOnColourId, bg.brighter(0.2f));
        btn.setColour(juce::TextButton::textColourOnId, fg);
    };
    
    if (mProject.metronomeEnabled) {
        styleButton(mMetronomeButton, juce::Colour(0xff152d24), juce::Colour(0xff10b981));
    } else {
        styleButton(mMetronomeButton, juce::Colour(0xff1f212a), juce::Colour(0xffe2e8f0));
    }
    
    if (mProject.countInEnabled) {
        styleButton(mCountInButton, juce::Colour(0xff152d24), juce::Colour(0xff10b981));
    } else {
        styleButton(mCountInButton, juce::Colour(0xff1f212a), juce::Colour(0xffe2e8f0));
    }
}

void MainComponent::sliderDragStarted(juce::Slider* slider) {
    auto* track = findTrack(mProject, mActiveTrackId);
    if (slider == &mVolumeSlider && track != nullptr) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = track->volumeDb;
    } else if (slider == &mAttackSlider && track != nullptr && track->type == TrackType::Midi) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = track->synthAttack;
    } else if (slider == &mDecaySlider && track != nullptr && track->type == TrackType::Midi) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = track->synthDecay;
    } else if (slider == &mSustainSlider && track != nullptr && track->type == TrackType::Midi) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = track->synthSustain;
    } else if (slider == &mReleaseSlider && track != nullptr && track->type == TrackType::Midi) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = track->synthRelease;
    } else if (slider == &mTempoSlider) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = mProject.bpm;
    } else if (slider == &mMasterVolumeSlider) {
        mActiveDraggingSlider = slider;
        mSliderStartValue = mProject.masterVolumeDb;
    }
    for (auto& ctrl : mTrackMixerControls) {
        if (slider == ctrl.panSlider.get()) {
            if (auto* t = findTrack(mProject, ctrl.trackId)) {
                mActiveDraggingSlider = slider;
                mSliderStartValue = t->pan;
                break;
            }
        }
    }
}

void MainComponent::sliderDragEnded(juce::Slider* slider) {
    if (mActiveDraggingSlider == slider) {
        auto* track = findTrack(mProject, mActiveTrackId);
        if (slider == &mVolumeSlider && track != nullptr) {
            float finalVal = static_cast<float>(slider->getValue());
            track->volumeDb = static_cast<float>(mSliderStartValue);
            mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(track->id, finalVal), mProject);
        } else if (track != nullptr && track->type == TrackType::Midi && 
                   (slider == &mAttackSlider || slider == &mDecaySlider || slider == &mSustainSlider || slider == &mReleaseSlider)) {
            float a = track->synthAttack;
            float d = track->synthDecay;
            float s = track->synthSustain;
            float r = track->synthRelease;
            
            if (slider == &mAttackSlider) track->synthAttack = static_cast<float>(mSliderStartValue);
            else if (slider == &mDecaySlider) track->synthDecay = static_cast<float>(mSliderStartValue);
            else if (slider == &mSustainSlider) track->synthSustain = static_cast<float>(mSliderStartValue);
            else if (slider == &mReleaseSlider) track->synthRelease = static_cast<float>(mSliderStartValue);
            
            float newA = (slider == &mAttackSlider) ? static_cast<float>(mAttackSlider.getValue()) : a;
            float newD = (slider == &mDecaySlider) ? static_cast<float>(mDecaySlider.getValue()) : d;
            float newS = (slider == &mSustainSlider) ? static_cast<float>(mSustainSlider.getValue()) : s;
            float newR = (slider == &mReleaseSlider) ? static_cast<float>(mReleaseSlider.getValue()) : r;
            
            mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                &mEngine, track->id, newA, newD, newS, newR, track->synthWaveShape
            ), mProject);
        } else if (slider == &mTempoSlider) {
            double finalBpm = mTempoSlider.getValue();
            mProject.bpm = mSliderStartValue;
            if (std::abs(finalBpm - mSliderStartValue) < 1e-9) {
                // A click on the BPM digits with no drag: type a tempo instead.
                // No command, so a click never leaves an Undo step behind.
                mEngine.setBpm(mProject.bpm);
                if (!gIsHeadlessTesting) handleLcdBpmClick();
            } else {
                mUndoStack.executeCommand(std::make_unique<SetTempoCommand>(mEngine, finalBpm), mProject);
            }
        } else if (slider == &mMasterVolumeSlider) {
            float finalVal = static_cast<float>(slider->getValue());
            mProject.masterVolumeDb = static_cast<float>(mSliderStartValue);
            mUndoStack.executeCommand(std::make_unique<SetMasterVolumeCommand>(mEngine, finalVal), mProject);
        }
        for (auto& ctrl : mTrackMixerControls) {
            if (slider == ctrl.panSlider.get()) {
                if (auto* t = findTrack(mProject, ctrl.trackId)) {
                    float finalVal = static_cast<float>(slider->getValue());
                    t->pan = static_cast<float>(mSliderStartValue);
                    mUndoStack.executeCommand(std::make_unique<SetPanCommand>(t->id, finalVal), mProject);
                    break;
                }
            }
        }
        mActiveDraggingSlider = nullptr;
    }
}

/**
 * Make the docked Mixer panel show the ACTIVE track's controls.
 *
 * Fix wave 1 discovered that layoutMixerPanelPerTrack only ran from
 * layoutWidgets()/resized(), so a selection could leave the panel's per-track
 * pan/insert/input routing wired to a stale track -- and since each insert
 * list's "+ Add Effect" callback binds its destination track id at
 * construction (wireInsertList), editing them edits the WRONG track. That fix
 * was inlined into updateParamsPanel, which made it correct for exactly one
 * selection path: the track tile's onSelect.
 *
 * It is a named function now because selection also happens all over the
 * arrange area -- clicking a lane, a region, empty space, or starting a
 * region drag -- and those sites called only repaint(), which in JUCE
 * schedules a paint and never re-runs layout. Sowily hit this by ear: effects
 * added after clicking into a second track's lane landed on the first track,
 * and the panel never cleared. Route selection through setActiveTrack (below)
 * rather than assigning mActiveTrackId and hoping a layout follows.
 */
void MainComponent::refreshMixerPanelForActiveTrack() {
    if (!mMixerPanel) return;
    auto* track = findTrack(mProject, mActiveTrackId);
    if (track != nullptr) {
        bool failed = mEngine.isPluginFailedForTrack(track->id);
        mMixerPanel->setTrack(*track, failed);
    } else {
        mMixerPanel->clearTrack();
    }
    if (mMixerVisible) {
        layoutMixerPanelPerTrack();
    }
}

/**
 * The one place the active track changes.
 *
 * Assigning mActiveTrackId directly is what let the Mixer panel drift out of
 * step with the selection; anything the panel must follow belongs here, so a
 * new selection site cannot forget it.
 */
void MainComponent::setActiveTrack(const std::string& trackId) {
    if (mActiveTrackId == trackId) return;
    mActiveTrackId = trackId;
    refreshMixerPanelForActiveTrack();
}

void MainComponent::updateParamsPanel(bool forceRepopulate) {
    // In All Tracks mode the console owns the panel; the single-track widgets
    // must stay hidden or they paint on top of the console (they get raised
    // above it when reparented). Don't re-show them on a sync while there.
    if (mMixerVisible && mMixerPanel != nullptr
        && mMixerPanel->mode() == MixerPanel::Mode::AllTracks) {
        mMixerPanel->hideThisTrackStack();
        return;
    }

    auto* track = findTrack(mProject, mActiveTrackId);
    if (track != nullptr) {
        bool trackChanged = (mActiveTrackId != mLastActiveTrackId);
        if (trackChanged || forceRepopulate) {
            mLastActiveTrackId = mActiveTrackId;
            
            // Populate Instrument Picker Combo
            mInstrumentPickerCombo.clear(juce::dontSendNotification);
            mInstrumentPickerCombo.addItem("Built-in Synth", 1);
            auto scannedPlugins = mEngine.getScannedPluginsVar();
            int itemIdx = 2;
            for (const auto& var : scannedPlugins) {
                if (auto* obj = var.getDynamicObject()) {
                    bool isInst = static_cast<bool>(obj->getProperty("is_instrument"));
                    if (isInst) {
                        if (shouldShowPlugin(var)) {
                            juce::String name = obj->getProperty("name").toString();
                            mInstrumentPickerCombo.addItem(name, itemIdx++);
                        }
                    }
                }
            }
            
            // Populate Preset Picker Combo
            mPresetPickerCombo.clear(juce::dontSendNotification);
            mPresetPickerCombo.addItem("(No Preset)", 1);
            
            juce::File presetDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("presets");
            if (!presetDir.exists()) {
                presetDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("presets");
            }
            
            juce::Array<juce::File> allPresetFiles;
            presetDir.findChildFiles(allPresetFiles, juce::File::TypesOfFileToFind::findFiles, false, "*.json");
            juce::Array<juce::File> presetFiles;
            for (const auto& file : allPresetFiles) {
                if (!file.getFileName().startsWithIgnoreCase("mock_")) {
                    presetFiles.add(file);
                }
            }
            
            struct FileSorter {
                static int compareElements(const juce::File& first, const juce::File& second) {
                    return first.getFileName().compareIgnoreCase(second.getFileName());
                }
            };
            FileSorter sorter;
            presetFiles.sort(sorter);

            int presetItemIdx = 2;
            for (const auto& file : presetFiles) {
                juce::String name = file.getFileNameWithoutExtension();
                juce::var parsed = juce::JSON::parse(file);
                if (auto* obj = parsed.getDynamicObject()) {
                    if (obj->hasProperty("name")) {
                        name = obj->getProperty("name").toString();
                    }
                }
                mPresetPickerCombo.addItem(name, presetItemIdx++);
            }
            mPresetPickerCombo.setSelectedId(1, juce::dontSendNotification);
        }

        // Update selected instrument ID based on track insert state
        bool hasVstInstrument = false;
        std::string activePluginPath;
        for (const auto& fx : track->inserts) {
            if (fx.type == EffectType::VstPlugin && fx.isInstrument) {
                hasVstInstrument = true;
                activePluginPath = fx.pluginPath;
                break;
            }
        }
        
        if (!hasVstInstrument) {
            mInstrumentPickerCombo.setSelectedId(1, juce::dontSendNotification);
        } else {
            auto scannedPlugins = mEngine.getScannedPluginsVar();
            int selectedId = 1;
            int searchIdx = 2;
            for (const auto& var : scannedPlugins) {
                if (auto* obj = var.getDynamicObject()) {
                    bool isInst = static_cast<bool>(obj->getProperty("is_instrument"));
                    if (isInst) {
                        if (!shouldShowPlugin(var)) continue;
                        std::string path = obj->getProperty("path").toString().toStdString();
                        std::string name = obj->getProperty("name").toString().toStdString();
                        if (path == activePluginPath || name == activePluginPath) {
                            selectedId = searchIdx;
                            break;
                        }
                        searchIdx++;
                    }
                }
            }
            mInstrumentPickerCombo.setSelectedId(selectedId, juce::dontSendNotification);
        }
        
        mVolumeSlider.setEnabled(true);
        mVolumeSlider.setValue(track->volumeDb, juce::dontSendNotification);
        mVolumeLabel.setText(track->name + " Vol", juce::dontSendNotification);
        
        if (track->type == TrackType::Midi) {
            mInstrumentPickerCombo.setVisible(true);
            mInstrumentPickerLabel.setVisible(true);
            mPresetPickerCombo.setVisible(true);
            mPresetPickerLabel.setVisible(true);
            
            bool showSynthControls = !hasVstInstrument;
            bool visibilityChanged = (mWaveShapeCombo.isVisible() != showSynthControls);
            
            mWaveShapeCombo.setVisible(showSynthControls);
            mWaveShapeLabel.setVisible(showSynthControls);
            mAttackSlider.setVisible(showSynthControls);
            mAttackLabel.setVisible(showSynthControls);
            mDecaySlider.setVisible(showSynthControls);
            mDecayLabel.setVisible(showSynthControls);
            mSustainSlider.setVisible(showSynthControls);
            mSustainLabel.setVisible(showSynthControls);
            mReleaseSlider.setVisible(showSynthControls);
            mReleaseLabel.setVisible(showSynthControls);
            
            if (showSynthControls) {
                mWaveShapeCombo.setSelectedId(track->synthWaveShape + 1, juce::dontSendNotification);
                mAttackSlider.setValue(track->synthAttack, juce::dontSendNotification);
                mDecaySlider.setValue(track->synthDecay, juce::dontSendNotification);
                mSustainSlider.setValue(track->synthSustain, juce::dontSendNotification);
                mReleaseSlider.setValue(track->synthRelease, juce::dontSendNotification);
            }
            
            if (trackChanged || visibilityChanged) {
                layoutWidgets();
            }
            if (trackChanged) {
                layoutWidgets();
            }
        }

        showSoundControls(track);   // F67: patch controls + arpeggiator for a MIDI track
        showRig(track);             // F70: guitar/bass rig for an audio track
        bool isDrummer = (track->type == TrackType::Drummer);
        mDrummerStyleCombo.setVisible(isDrummer);
        mDrummerStyleLabel.setVisible(isDrummer);
        mDrummerIntensitySlider.setVisible(isDrummer);
        mDrummerIntensityLabel.setVisible(isDrummer);
        mDrummerComplexitySlider.setVisible(isDrummer);
        mDrummerComplexityLabel.setVisible(isDrummer);
        mDrummerFillButton.setVisible(isDrummer);
        mDrummerGenerateButton.setVisible(isDrummer);
        mDrummerControls.setVisible(isDrummer);
        bool showWarning = isDrummer && (mProject.timeSignatureNumerator != 4 || mProject.timeSignatureDenominator != 4);
        mDrummerMeterWarningLabel.setVisible(showWarning);

        if (isDrummer) {
            // F65 s3: show the direction of the region being worked on (its heard take's
            // recipe), so a loud chorus does not display the quiet verse's settings.
            Track shown = *track;
            const Region* target = drummerTargetRegion(*track);
            if (target != nullptr) drummer_cmd::adoptTakeDirection(shown, *target);
            auto styles = DrummerPatternEngine::getAvailableStyles();
            const auto resolvedStyle = DrummerCharacterRegistry::getInstance().resolveId(shown.drummerStyle);
            int styleId = 1;
            for (size_t i = 0; i < styles.size(); ++i) {
                if (styles[i].id == resolvedStyle) {
                    styleId = static_cast<int>(i + 1);
                    break;
                }
            }
            mDrummerStyleCombo.setSelectedId(styleId, juce::dontSendNotification);
            mDrummerIntensitySlider.setValue(shown.drummerIntensity, juce::dontSendNotification);
            mDrummerComplexitySlider.setValue(shown.drummerComplexity, juce::dontSendNotification);
            mDrummerControls.show(mProject, shown, target);
        }
    } else {
        if (!mLastActiveTrackId.empty()) {
            mLastActiveTrackId = "";
            mSoundControlsButton.setVisible(false);   // F67
            showRig(nullptr);                          // F70
            mVolumeSlider.setEnabled(false);
            mVolumeLabel.setText("No Selection", juce::dontSendNotification);
            mInstrumentPickerCombo.setVisible(false);
            mInstrumentPickerLabel.setVisible(false);
            mPresetPickerCombo.setVisible(false);
            mPresetPickerLabel.setVisible(false);
            mWaveShapeCombo.setVisible(false);
            mWaveShapeLabel.setVisible(false);
            mAttackSlider.setVisible(false);
            mAttackLabel.setVisible(false);
            mDecaySlider.setVisible(false);
            mDecayLabel.setVisible(false);
            mSustainSlider.setVisible(false);
            mSustainLabel.setVisible(false);
            mReleaseSlider.setVisible(false);
            mReleaseLabel.setVisible(false);
            
            layoutWidgets();
        }
    }

    // Fix wave 1 put this inline here; it is a named function now (see
    // refreshMixerPanelForActiveTrack) because updateParamsPanel is not the
    // only place a selection lands.
    refreshMixerPanelForActiveTrack();

    if (mKeyboardComponent) {
        if (track != nullptr && track->type == TrackType::Midi) {
            mKeyboardComponent->updateSounds(mPresetPickerCombo);
        }
    }

    bool showEdit = false;
    if (!mActiveRegionId.empty()) {
        auto [t, region] = findRegion(mProject, mActiveRegionId);
        if (region && region->type == RegionType::Midi) {
            showEdit = true;
        }
    }
    if (mEditRegionButton.isVisible() != showEdit) {
        mEditRegionButton.setVisible(showEdit);
        resized();
    }
}

void MainComponent::flushPluginEditorChanges() {
    for (auto& [key, window] : mPluginWindows)
        if (auto* panel = dynamic_cast<PluginDependenciesPanel*>(window->getContentComponent())) panel->flushPending();
}

/** Host parameter echoes must not create a second Undo entry. */
void MainComponent::commitPluginEditorChange(const std::string& trackId, const std::string& pluginId, bool programChanged) {
    auto* chain = resolveInsertChain(mProject, trackId);
    auto* instance = mEngine.getPluginInstance(trackId, pluginId);
    if (!chain || !instance) return;
    for (const auto& fx : *chain) if (fx.id == pluginId) {
        const auto values = capturedPluginParameters(*instance);
        bool changed = programChanged || values.size() != fx.parameters.size();
        for (const auto& [key, value] : values) {
            const auto found = fx.parameters.find(key);
            changed = changed || found == fx.parameters.end() || std::abs(found->second - value) > 0.00001f;
        }
        auto command = std::make_unique<CapturePluginStateCommand>(mEngine, trackId, pluginId);
        if (changed) executeCommandWithGUIFeedback(std::move(command));
        else mUndoStack.executeDirect(std::move(command), mProject);
        break;
    }
}

void MainComponent::updateAutomationParamCombo() {
    std::string currentParamId = getActiveAutomationParamId();
    mAutomationParamCombo.clear(juce::dontSendNotification);

    mAutomationParamCombo.addItem("Volume", 1);
    mAutomationParamCombo.addItem("Pan", 2);

    int nextId = 3, pluginItem = 10000;
    Track* activeTrack = findTrack(mProject, mActiveTrackId);
    if (activeTrack != nullptr) {
        for (const auto& fx : activeTrack->inserts) {
            if (fx.type == EffectType::VstPlugin) {
                if (auto* instance = mEngine.getPluginInstance(activeTrack->id, fx.id)) {
                    int index = 0;
                    for (auto* parameter : instance->getParameters()) {
                        const auto id = "plugin_" + fx.id + "_" + std::to_string(index++);
                        mAutomationParamCombo.addItem(juce::String(fx.pluginName) + " - " + parameter->getName(64), pluginItem);
                        if (currentParamId == id) mAutomationParamCombo.setSelectedId(pluginItem, juce::dontSendNotification);
                        ++pluginItem;
                    }
                }
                continue;
            }
            std::string fxName;
            if (fx.type == EffectType::EQ) fxName = "EQ";
            else if (fx.type == EffectType::Compressor) fxName = "Comp";
            else if (fx.type == EffectType::Reverb) fxName = "Reverb";
            else if (fx.type == EffectType::Delay) fxName = "Delay";
            else if (fx.type == EffectType::Chorus) fxName = "Chorus";
            else if (fx.type == EffectType::Limiter) fxName = "Limiter";
            else fxName = fx.pluginName.empty() ? "VST3" : fx.pluginName;

            const auto& paramMetas = getEffectParamMetadata(fx.type);
            if (!paramMetas.empty()) {
                for (const auto& meta : paramMetas) {
                    std::string fullParamId = fx.id + ":" + meta.id;
                    std::string label = fxName + " - " + meta.name;
                    mAutomationParamCombo.addItem(juce::String(label), nextId);
                    if (currentParamId == fullParamId) {
                        mAutomationParamCombo.setSelectedId(nextId, juce::dontSendNotification);
                    }
                    nextId++;
                }
            } else {
                for (const auto& [pName, pVal] : fx.parameters) {
                    if (pName == "bypassed") continue;
                    std::string fullParamId = fx.id + ":" + pName;
                    std::string label = fxName + " - " + pName;
                    mAutomationParamCombo.addItem(juce::String(label), nextId);
                    if (currentParamId == fullParamId) {
                        mAutomationParamCombo.setSelectedId(nextId, juce::dontSendNotification);
                    }
                    nextId++;
                }
            }
        }
    }

    // F68: the master's own lane, edited on a row of its own below the tracks.
    mAutomationParamCombo.addSeparator();
    mAutomationParamCombo.addItem("Master Volume", kMasterLaneComboId);
    if (currentParamId == "volume" && mMasterLaneWasSelected) mAutomationParamCombo.setSelectedId(kMasterLaneComboId, juce::dontSendNotification);

    if (mAutomationParamCombo.getSelectedId() == 0) {
        mAutomationParamCombo.setSelectedId(1, juce::dontSendNotification);
    }
}

std::string MainComponent::getActiveAutomationParamId() const {
    int selectedId = mAutomationParamCombo.getSelectedId();
    if (selectedId == 1 || selectedId == kMasterLaneComboId) return "volume";
    if (selectedId == 2) return "pan";

    int nextId = 3, pluginItem = 10000;
    Track* activeTrack = findTrack(mProject, mActiveTrackId);
    if (activeTrack != nullptr) {
        for (const auto& fx : activeTrack->inserts) {
            if (fx.type == EffectType::VstPlugin) {
                if (auto* instance = mEngine.getPluginInstance(activeTrack->id, fx.id))
                    for (int index = 0; index < instance->getParameters().size(); ++index)
                        if (selectedId == pluginItem++) return "plugin_" + fx.id + "_" + std::to_string(index);
                continue;
            }
            const auto& paramMetas = getEffectParamMetadata(fx.type);
            if (!paramMetas.empty()) {
                for (const auto& meta : paramMetas) {
                    if (selectedId == nextId) {
                        return fx.id + ":" + meta.id;
                    }
                    nextId++;
                }
            } else {
                for (const auto& [pName, pVal] : fx.parameters) {
                    if (pName == "bypassed") continue;
                    if (selectedId == nextId) {
                        return fx.id + ":" + pName;
                    }
                    nextId++;
                }
            }
        }
    }
    return "volume";
}

void MainComponent::toggleAutomationMode(bool active) {
    if (mAutomationMode != active) {
        mAutomationMode = active;
        mAutomationButton.setToggleState(active, juce::dontSendNotification);
        mAutomationButton.setColour(juce::TextButton::buttonColourId, 
            mAutomationMode ? juce::Colour(0xfff59e0b).withAlpha(0.6f) : juce::Colour(0xff1f212a));
        if (mAutomationMode) {
            updateAutomationParamCombo();
        }
        mAutomationParamCombo.setVisible(mAutomationMode);
        resized();
        repaint();
    }
}

float MainComponent::getYForValue(float value, float yPos, const std::string& paramId) const {
    float normalized = 0.0f;
    if (paramId == "pan") {
        normalized = (value + 1.0f) / 2.0f;
    } else if (paramId == "volume") {
        normalized = (value - (-60.0f)) / 66.0f;
    } else {
        auto colonPos = paramId.find(':');
        if (colonPos != std::string::npos) {
            std::string actualParamName = paramId.substr(colonPos + 1);
            const ParamMeta* meta = nullptr;
            Track* activeTrack = findTrack(mProject, mActiveTrackId);
            if (activeTrack != nullptr) {
                std::string effectId = paramId.substr(0, colonPos);
                for (const auto& fx : activeTrack->inserts) {
                    if (fx.id == effectId) {
                        meta = findParamMeta(fx.type, actualParamName);
                        break;
                    }
                }
            }
            if (meta && meta->maxValue > meta->minValue) {
                normalized = (value - meta->minValue) / (meta->maxValue - meta->minValue);
            } else {
                normalized = value;
            }
        } else {
            normalized = value;
        }
    }
    normalized = std::clamp(normalized, 0.0f, 1.0f);
    return (yPos + 36.0f) - normalized * 32.0f;
}

float MainComponent::getValueForY(float y, float yPos, const std::string& paramId) const {
    float normalized = std::clamp((yPos + 36.0f - y) / 32.0f, 0.0f, 1.0f);
    if (paramId == "pan") {
        return -1.0f + normalized * 2.0f;
    } else if (paramId == "volume") {
        return -60.0f + normalized * 66.0f;
    } else {
        auto colonPos = paramId.find(':');
        if (colonPos != std::string::npos) {
            std::string actualParamName = paramId.substr(colonPos + 1);
            const ParamMeta* meta = nullptr;
            Track* activeTrack = findTrack(mProject, mActiveTrackId);
            if (activeTrack != nullptr) {
                std::string effectId = paramId.substr(0, colonPos);
                for (const auto& fx : activeTrack->inserts) {
                    if (fx.id == effectId) {
                        meta = findParamMeta(fx.type, actualParamName);
                        break;
                    }
                }
            }
            if (meta && meta->maxValue > meta->minValue) {
                return meta->minValue + normalized * (meta->maxValue - meta->minValue);
            } else {
                return normalized;
            }
        } else {
            return normalized;
        }
    }
}

void MainComponent::showPianoRoll(bool show) {
    if (mPianoRollEditor) {
        if (show && mScoreView) mScoreView->setVisible(false);
        if (show && mTimingEditor) mTimingEditor->setVisible(false);
        mPianoRollEditor->setVisible(show);
        setMainControlsVisible(!show);
        resized();
        repaint();
    }
}

void MainComponent::showHelpWindow() {
    if (mHelpWindow != nullptr) {
        mHelpWindow.reset();
    } else {
        mHelpWindow = std::make_unique<HelpWindow>("Tocco Help", [this] {
            juce::Component::SafePointer<MainComponent> safeThis(this);
            juce::MessageManager::callAsync([safeThis] {
                if (safeThis != nullptr) {
                    safeThis->mHelpWindow.reset();
                    if (safeThis->isShowing()) safeThis->grabKeyboardFocus();
                }
            });
        });
        auto* content = new HelpContentComponent();
        mHelpWindow->setContentOwned(content, true);
        mHelpWindow->centreWithSize(600, 530);
        mHelpWindow->setVisible(true);
        mHelpWindow->toFront(true);
        content->focusSearch();
    }
}

void MainComponent::openPluginEditor(const std::string& trackId, const std::string& pluginId) {
    auto key = trackId + ":" + pluginId;
    auto it = mPluginWindows.find(key);
    if (it != mPluginWindows.end() && it->second != nullptr) {
        it->second->toFront(true);
        return;
    }

    juce::AudioPluginInstance* instance = mEngine.getPluginInstance(trackId, pluginId);
    if (!instance) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Plugin Error",
            "Plugin instance is not active in engine.",
            "OK"
        );
        return;
    }

    // Capture the starting patch so native editor changes have a real Undo baseline.
    if (!mUndoStack.executeDirect(std::make_unique<CapturePluginStateCommand>(mEngine, trackId, pluginId), mProject)) return;
    std::string displayName = instance->getName().toStdString();
    if (displayName.empty()) displayName = pluginId;

    auto window = std::make_unique<PluginWindow>(juce::String(displayName), [this, trackId, pluginId] {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, trackId, pluginId] {
            if (safeThis != nullptr) {
                safeThis->closePluginEditor(trackId, pluginId);
            }
        });
    });

    if (instance->hasEditor()) {
        if (auto* editor = instance->createEditorIfNeeded()) {
            juce::Component::SafePointer<MainComponent> safe(this);
            const auto projectId = mProject.projectId;
            window->setContentOwned(new PluginDependenciesPanel(editor, [safe, projectId, trackId, pluginId](auto paths) {
                if (!safe || safe->mProject.projectId != projectId) return;
                safe->mUndoStack.executeCommand(std::make_unique<SetPluginDependenciesCommand>(trackId, pluginId, std::move(paths)), safe->mProject);
            }, [safe, projectId, trackId, pluginId, instance](bool programChanged) {
                if (!safe || safe->mProject.projectId != projectId
                    || safe->mEngine.getPluginInstance(trackId, pluginId) != instance) return;
                safe->commitPluginEditorChange(trackId, pluginId, programChanged);
            }), true);
        } else {
            auto* label = new juce::Label("", "Plugin provides no editor view.");
            label->setFont(juce::Font(14.0f));
            label->setJustificationType(juce::Justification::centred);
            window->setContentOwned(label, true);
        }
    } else {
        auto* label = new juce::Label("", "Plugin has no custom editor UI.");
        label->setFont(juce::Font(14.0f));
        label->setJustificationType(juce::Justification::centred);
        window->setContentOwned(label, true);
    }


    window->centreWithSize(640, 480);
    window->setVisible(true);
    window->toFront(true);
    mPluginWindows[key] = std::move(window);
}

void MainComponent::openBuiltInInsertEditor(const std::string& trackId, const std::string& insertId) {
    auto key = trackId + ":" + insertId;
    auto it = mPluginWindows.find(key);
    if (it != mPluginWindows.end() && it->second != nullptr) {
        it->second->toFront(true);
        return;
    }

    // F33c s1 rule 1: an insert on the master opens its editor the same way an
    // insert on a track does. The window title says "Master" instead of a name.
    std::vector<InsertEffect>* chain = resolveInsertChain(mProject, trackId);
    if (chain == nullptr) return;
    const std::string ownerName = insertDestinationDisplayName(mProject, trackId);

    const InsertEffect* fxPtr = nullptr;
    for (const auto& fx : *chain) {
        if (fx.id == insertId) {
            fxPtr = &fx;
            break;
        }
    }
    if (!fxPtr) return;

    std::string displayName = insertDisplayName(*fxPtr) + " - " + ownerName;

    auto window = std::make_unique<PluginWindow>(juce::String(displayName), [this, trackId, insertId] {
        juce::Component::SafePointer<MainComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis, trackId, insertId] {
            if (safeThis != nullptr) {
                safeThis->closePluginEditor(trackId, insertId);
            }
        });
    });

    auto editorPanel = std::make_unique<BuiltInInsertEditorPanel>(
        mEngine, mUndoStack, trackId, insertId, fxPtr->type, fxPtr->parameters, mProject, [this] {
            syncMixerUiToState();
        }
    );

    window->setContentOwned(editorPanel.release(), true);
    window->setVisible(true);
    window->toFront(true);
    mPluginWindows[key] = std::move(window);
}

void MainComponent::closePluginEditor(const std::string& trackId, const std::string& pluginId) {
    auto key = trackId + ":" + pluginId;
    auto it = mPluginWindows.find(key);
    if (it != mPluginWindows.end()) {
        if (it->second != nullptr) {
            if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*>(it->second->getContentComponent())) {
                if (auto* proc = &editor->processor) {
                    proc->editorBeingDeleted(editor);
                }
            }
            it->second->clearContentComponent();
        }
        mPluginWindows.erase(it);
    }
}

void MainComponent::closeAllPluginEditors() {
    for (auto& pair : mPluginWindows) {
        if (pair.second != nullptr) {
            if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*>(pair.second->getContentComponent())) {
                if (auto* proc = &editor->processor) {
                    proc->editorBeingDeleted(editor);
                }
            }
            pair.second->clearContentComponent();
        }
    }
    mPluginWindows.clear();
}

void MainComponent::closePluginEditorsForTrack(const std::string& trackId) {
    std::string prefix = trackId + ":";
    for (auto it = mPluginWindows.begin(); it != mPluginWindows.end(); ) {
        if (it->first.rfind(prefix, 0) == 0) {
            if (it->second != nullptr) {
                if (auto* editor = dynamic_cast<juce::AudioProcessorEditor*>(it->second->getContentComponent())) {
                    if (auto* proc = &editor->processor) {
                        proc->editorBeingDeleted(editor);
                    }
                }
                it->second->clearContentComponent();
            }
            it = mPluginWindows.erase(it);
        } else {
            ++it;
        }
    }
}


// "Licence Report"
void MainComponent::showLicenceReportWindow() {
    auto cmd = std::make_unique<AssetLicenceReportCommand>();
    cmd->execute(mProject);
    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        "Tocco Asset Licence Report",
        juce::String(cmd->getReportString()),
        "OK"
    );
}

// "Verify Loop Pack..."
//
// Runs on a background thread behind JUCE's progress window rather than on the
// message thread. It opens and transforms all 128 files -- roughly a tenth of a
// second each -- and a menu item that freezes the whole application for ten
// seconds with no explanation is indistinguishable from one that has crashed.
void MainComponent::showLoopPackVerificationWindow() {
    // launchThread(), not runThread(): the modal form is compiled out unless
    // JUCE_MODAL_LOOPS_PERMITTED is on, and it is not in this build. This runs the
    // measurement on its own thread, shows the progress window while it works, and
    // opens the report from threadComplete() on the message thread.
    class VerifyPass : public juce::ThreadWithProgressWindow {
    public:
        VerifyPass()
            : juce::ThreadWithProgressWindow("Verifying the loop pack...", true, false) {
            setStatusMessage("Listening to every loop. This takes a few seconds.");
        }

        void run() override {
            report = LoopPackVerifier::verify();
        }

        void threadComplete(bool /*userPressedCancel*/) override {
            juce::AlertWindow::showMessageBoxAsync(
                report.ran ? juce::AlertWindow::InfoIcon : juce::AlertWindow::WarningIcon,
                "Verify Loop Pack",
                juce::String(report.reportString()),
                "OK");
            delete this;
        }

        LoopPackReport report;
    };

    (new VerifyPass())->launchThread();
}

void MainComponent::showAboutWindow() {
    juce::String title = "About Tocco";
    juce::String message = "Tocco DAW - Version " + juce::String(getVersion()) + "\n\n"
                           "An open-source, AI-native Digital Audio Workstation (DAW) framework.\n\n"
                           "This software incorporates the Verovio Music Engraver library (LGPLv3).\n"
                           "Verovio is used to render music notation in the Score view.\n"
                           "Copyright (c) Laurent Pugin, RISM Digital Center, and contributors.\n\n"
                           "Default instrument sound sets are developed by FreePats:\n"
                           "- Piano, E-Piano, Bass, Strings: CC0 1.0 Universal\n"
                           "- ColomboADK Drum Kit: GNU GPLv2 or later (with Hydrogen sampling exception)\n\n"
                           "For more information and full third-party notices, please see the\n"
                           "THIRD-PARTY-NOTICES.txt file in the application directory.";
    
    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        title,
        message,
        "OK"
    );
}

// R20 s4. PitchEditorComponent compiled since F37 and was constructed nowhere
// in src/, so no person could open it without editing source. It follows the
// score view's pattern exactly: created on first use with the real project and
// the real undo stack, parented, given bounds in resized(), toggled from the
// File menu's "Pitch Editor...".
void MainComponent::togglePitchEditor() {
    if (!mPitchEditor) {
        mPitchEditor = std::make_unique<PitchEditorComponent>(
            mProject, mUndoStack, [this] { togglePitchEditor(); });
        addChildComponent(*mPitchEditor);
    }

    bool makeVisible = !mPitchEditor->isVisible();
    if (makeVisible) {
        // Open on the selected audio region if there is one; the editor draws
        // its own "select an audio region" message when there is not, rather
        // than opening blank with no explanation.
        if (!mActiveRegionId.empty()) {
            for (const auto& trk : mProject.tracks) {
                for (const auto& reg : trk.regions) {
                    if (reg.id == mActiveRegionId && reg.type == RegionType::Audio) {
                        mPitchEditor->setRegion(trk.id, reg.id);
                    }
                }
            }
        }
    }

    mPitchEditor->setVisible(makeVisible);
    if (makeVisible) {
        mPitchEditor->toFront(true);
        if (mTimingEditor) mTimingEditor->setVisible(false);
        if (mScoreView) mScoreView->setVisible(false);
        if (mPianoRollEditor) mPianoRollEditor->setVisible(false);
        setMainControlsVisible(false);
    } else {
        setMainControlsVisible(true);
    }

    resized();
    repaint();
}

// F48 s2. The Timing editor opens the way the piano roll does -- it takes the
// arrangement's place until it is closed -- on the selected audio region, from
// File > "Timing Editor..." or by double-clicking an audio region.
bool MainComponent::openTimingEditorForRegion(const std::string& regionId) {
    if (!mTimingEditor) {
        mTimingEditor = std::make_unique<TimingEditorComponent>(mProject, mEngine, mUndoStack, [this] { closeTimingEditor(); });
        addChildComponent(*mTimingEditor);
    }
    if (!regionId.empty()) mActiveRegionId = regionId;
    // With no region chosen the editor opens anyway and says how to choose one.
    mTimingEditor->setRegion(regionId);
    if (mScoreView) mScoreView->setVisible(false);
    if (mPianoRollEditor) mPianoRollEditor->setVisible(false);
    if (mPitchEditor) mPitchEditor->setVisible(false);
    setMainControlsVisible(false);
    mTimingEditor->setVisible(true);
    mTimingEditor->toFront(true);
    resized();
    mTimingEditor->grabKeyboardFocus();
    repaint();
    const auto [track, region] = findRegion(mProject, regionId);
    return region != nullptr && region->type == RegionType::Audio;
}

void MainComponent::closeTimingEditor() {
    if (!mTimingEditor || !mTimingEditor->isVisible()) return;
    mTimingEditor->setVisible(false);
    setMainControlsVisible(true);
    resized();
    repaint();
}

void MainComponent::toggleTimingEditor() {
    if (mTimingEditor && mTimingEditor->isVisible()) {
        closeTimingEditor();
        return;
    }
    const auto [track, region] = findRegion(mProject, mActiveRegionId);
    openTimingEditorForRegion(region != nullptr && region->type == RegionType::Audio ? mActiveRegionId : std::string());
}

void MainComponent::toggleScoreView() {
    if (!mScoreView) {
        // R20 s4: the real undo stack -- see the note at the print-score site.
        mScoreView = std::make_unique<ScoreView>(mProject, mUndoStack, [this] { toggleScoreView(); });
        // addChildComponent, NOT addAndMakeVisible: the latter makes the view
        // visible, so the toggle below read "already showing" and immediately hid
        // it again. The first click on View > Score View therefore created the
        // score, hid it, and restored the main controls -- which looked exactly
        // like the menu item opening the Loops panel. It took two clicks to show.
        addChildComponent(*mScoreView);
    }

    bool makeVisible = !mScoreView->isVisible();
    mScoreView->setVisible(makeVisible);
    
    if (makeVisible) {
        mScoreView->toFront(true);
        if (mPianoRollEditor) mPianoRollEditor->setVisible(false);
        setMainControlsVisible(false);
    } else {
        setMainControlsVisible(true);
    }
    
    resized();
    repaint();
}

float MainComponent::getTopBarHeight() const {
    // Every other call site (paint, hit-testing, arrange-row math, sidebar
    // layout) treats this as "how far down the body/arrange area starts", so
    // Task 7's always-visible menu-bar strip folds into it here rather than
    // each of those sites separately learning about the menu bar.
    return getMenuBarHeight() + toolbarRowHeight();
}

float MainComponent::toolbarRowHeight() const {
    // README toolbar: 62px content; 66 leaves room for the panel border.
    // Set to fixed 66px single row as adaptive toolbar collapses controls.
    return 66.0f;
}

float MainComponent::getMenuBarHeight() const {
    return 23.0f;
}

// --- Arrange-view band geometry -------------------------------------------
// One derivation of the arrange origin/right edge so every layout and paint
// site agrees. arrangeLeftX is the design's unified left column (230px);
// arrangeRightX preserves today's effective right edge (getWidth()-100) until
// Task 6 docks the real right column at kRightColumnW.
float MainComponent::arrangeLeftX() const {
    return Layout::kLeftColumnW;
}

bool MainComponent::rightColumnShown() const {
    // Task 6: the one docked right column is present when EITHER Loops or the
    // Mixer panel is selected (they are mutually exclusive). Both off = no
    // column, and the arrange band extends to the window edge.
    // The minimum supported window still has room for the dock. Hiding a
    // selected panel here made its menu/button appear to do nothing at 800px.
    return mLoopBrowserVisible || mMixerVisible;
}

float MainComponent::arrangeRightX() const {
    // The docked column is Layout::kRightColumnW (280) wide when shown; the
    // arrange band's right edge is the window edge minus that column and minus
    // the slide-out drawer (210) if visible.
    float drawerW = (mDrawer.isVisible() ? 210.0f : 0.0f);
    float rightX = static_cast<float>(getWidth()) - (rightColumnShown() ? Layout::kRightColumnW : 0.0f) - drawerW;
    return std::max(arrangeLeftX(), rightX);
}

void MainComponent::setMainControlsVisible(bool visible) {
    setSidebarVisible(visible);
    setParamsVisible(visible);
    setMixerControlsVisible(visible);
    if (mLoopBrowserPanel) {
        mLoopBrowserPanel->setVisible(visible && mLoopBrowserVisible);
    }
}

void MainComponent::setSidebarVisible(bool visible) {
    mAddTrackButton.setVisible(visible);
    mAddAudioTrackButton.setVisible(visible);
    mToggleControlsButton.setVisible(visible);
    
    bool bottomVisible = visible && mBottomControlsVisible;
    mImportButton.setVisible(bottomVisible);
    mGenerateButton.setVisible(bottomVisible);
    mExportButton.setVisible(bottomVisible);
    mAudioSettingsButton.setVisible(bottomVisible);
    mCalibrateButton.setVisible(bottomVisible);
    mVoiceLabel.setVisible(bottomVisible);
    mVoiceCombo.setVisible(bottomVisible);
}

void MainComponent::toggleBottomControls() {
    mBottomControlsVisible = !mBottomControlsVisible;
    mToggleControlsButton.setButtonText(mBottomControlsVisible ? "Hide Controls" : "Show Controls");
    setSidebarVisible(true);
    resized();
}

void MainComponent::setParamsVisible(bool visible) {
    mVolumeLabel.setVisible(visible);
    mVolumeSlider.setVisible(visible);
    if (!visible) {
        mInstrumentPickerLabel.setVisible(false);
        mInstrumentPickerCombo.setVisible(false);
        mPresetPickerLabel.setVisible(false);
        mPresetPickerCombo.setVisible(false);
        mWaveShapeLabel.setVisible(false);
        mWaveShapeCombo.setVisible(false);
        mAttackLabel.setVisible(false);
        mAttackSlider.setVisible(false);
        mDecayLabel.setVisible(false);
        mDecaySlider.setVisible(false);
        mSustainLabel.setVisible(false);
        mSustainSlider.setVisible(false);
        mReleaseLabel.setVisible(false);
        mReleaseSlider.setVisible(false);
    } else {
        updateParamsPanel();
    }
}

void MainComponent::setMixerControlsVisible(bool visible) {
    if (!visible && mMixerPanel) mMixerPanel->setVisible(false);
    for (auto& ctrl : mTrackMixerControls) {
        if (!visible) {
            if (ctrl.panSlider) ctrl.panSlider->setVisible(false);
            if (ctrl.insertList) ctrl.insertList->setVisible(false);
            if (ctrl.inputCombo) ctrl.inputCombo->setVisible(false);
        }
    }
}

void MainComponent::layoutTrackHeaderWidgets() {
    // Intentionally empty (M2.5 Task 3).
}

void MainComponent::drawModeBanner(juce::Graphics& g) {
    if (!mScissorsMode && !mAutomationMode) return;
    int bannerY = static_cast<int>(arrangeRowsTopY());
    int bannerH = 24;
    int startX = static_cast<int>(arrangeLeftX());
    int endX = static_cast<int>(arrangeRightX());
    int bannerW = endX - startX;
    juce::Rectangle<int> bannerRect(startX, bannerY, bannerW, bannerH);
    juce::Colour bg = mScissorsMode ? juce::Colour(0xffef4444).withAlpha(0.85f) 
                                    : juce::Colour(0xfff59e0b).withAlpha(0.85f);
    g.setColour(bg);
    g.fillRect(bannerRect);
    g.setColour(juce::Colours::white);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    juce::String text = mScissorsMode ? "SCISSORS MODE - Click a region to split it. Press ESC to exit."
                                      : "AUTOMATION MODE - Click a track timeline to add points. Press ESC to exit.";
    g.drawText(text, bannerRect, juce::Justification::centred, true);
}

void MainComponent::updateMusicalTypingButtonText() {
    mMusicalTypingButton.setToggleState(mMusicalTypingActive, juce::dontSendNotification);
    juce::String text = "Keys: ";
    if (mMusicalTypingActive) {
        text += "On (Oct " + juce::String(mBaseOctave) + ")";
    } else {
        text += "Off";
    }
    mMusicalTypingButton.setButtonText(text);
}

void MainComponent::promptTransposeProject() {
    // F32c s3: the engine has transposed MIDI and audio by this number since F32,
    // it is undoable and it is saved -- and the only caller in the whole
    // repository was a unit test. A finished feature only a test can reach is not
    // a feature.
    auto* aw = new juce::AlertWindow("Transpose Project",
                                     "Set one offset for the whole song, replacing transposition lane events. Drummer and fixed-pitch tracks stay unchanged.",
                                     juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("semitones", juce::String(mProject.projectTranspose), "Semitones:");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw](int res) {
        if (res == 1) {
            juce::String typed = aw->getTextEditorContents("semitones").trim();
            int semis = typed.getIntValue();
            // Two octaves either way. Past that a sampled instrument runs out of
            // pitches to shift to, so the control says no rather than producing
            // silence and calling it a transposition.
            if (typed.isNotEmpty() && semis >= -24 && semis <= 24) {
                mUndoStack.executeCommand(std::make_unique<SetProjectTransposeCommand>(semis), mProject);
                mEngine.syncProjectGlobalState(mProject);
                mStatusBar.setStatus("Project transposed " + std::string(semis >= 0 ? "+" : "")
                                     + std::to_string(semis) + " semitones.",
                                     MetalStatusBar::Severity::Ok);
                repaint();
            } else {
                mStatusBar.setStatus("Transpose needs a whole number of semitones between -24 and +24.",
                                     MetalStatusBar::Severity::Warn);
            }
        }
        delete aw;
    }));
}

void MainComponent::promptRenameTrack(const std::string& trackId) {
    auto* aw = new juce::AlertWindow("Rename Track", "Enter new name:", juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("name", "", "New name");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw, trackId](int res) {
        if (res == 1) {
            auto name = aw->getTextEditorContents("name").toStdString();
            if (!name.empty()) {
                mUndoStack.executeCommand(std::make_unique<RenameTrackCommand>(trackId, name), mProject);
                repaint();
            }
        }
        delete aw;
    }));
}

void MainComponent::showRegionContextMenu(Region& r, Track& track, juce::Point<float> pos) {
    juce::PopupMenu menu;
    menu.addItem(1, "Cut");
    menu.addItem(2, "Copy");
    menu.addItem(3, "Paste", ClipboardManager::getInstance().hasRegions());
    menu.addItem(4, "Duplicate");
    menu.addItem(5, "Delete");
    menu.addItem(6, "Split at Playhead");
    menu.addItem(7, "Rename...");
    juce::PopupMenu nudgeMenu;
    nudgeMenu.addItem(15, "Left");
    nudgeMenu.addItem(16, "Right");
    menu.addSubMenu("Nudge Selection", nudgeMenu);

    if (r.type == RegionType::Audio) {
        menu.addItem(13, "Join Regions (Audio join unavailable)", false);
    } else {
        Region* adjRegion = nullptr;
        for (const auto& other : track.regions) {
            if (other.id != r.id && other.type == r.type) {
                if (std::abs(other.startBeat - (r.startBeat + r.lengthBeats)) < 0.01 ||
                    std::abs(r.startBeat - (other.startBeat + other.lengthBeats)) < 0.01) {
                    adjRegion = const_cast<Region*>(&other);
                    break;
                }
            }
        }
        if (adjRegion) {
            menu.addItem(13, "Join Regions", true);
        } else {
            menu.addItem(13, "Join Regions (No adjacent region)", false);
        }
    }
    
    if (r.type == RegionType::Audio && r.isGenerated) {
        menu.addSeparator();
        menu.addItem(8, "Regenerate (as recorded)");
        bool hasMidi = false;
        if (!r.sourceMidiTrackId.empty() && !r.sourceMidiRegionId.empty()) {
            for (const auto& t : mProject.tracks) {
                if (t.id == r.sourceMidiTrackId) {
                    for (const auto& mr : t.regions) {
                        if (mr.id == r.sourceMidiRegionId) {
                            hasMidi = true;
                            break;
                        }
                    }
                    break;
                }
            }
        }
        menu.addItem(9, "Regenerate (from current notes)", hasMidi);
    }
    
    if (r.type == RegionType::Midi) {
        menu.addSeparator();
        menu.addItem(10, "Generate Voice from This Region...");
        menu.addItem(12, "Distribute Lyrics...");
        menu.addItem(19, "Check Fit Against a Recording...");   // Hearing H5d: the part against a vocal
    } else if (r.type == RegionType::Audio) {
        menu.addSeparator();
        menu.addItem(14, "Tune Take (True Pitch)...");
        menu.addItem(17, "Words...");   // Hearing H2: read, correct and put in this recording's words
        menu.addItem(18, "Musical Ideas Heard...");   // Hearing H5b: the ideas Tocco hears in these notes
        if (r.loopOriginalBpm > 0.0) {
            menu.addItem(11, "Clear loop tempo (play at native speed)");
        }
    }
    
    menu.addItem(191, "Add Another Region as a Take...");
    if (!r.takes.empty()) {
        menu.addSeparator();
        juce::PopupMenu takesSubMenu, auditionSubMenu;
        for (size_t ti = 0; ti < r.takes.size(); ++ti) {
            const auto& tk = r.takes[ti];
            bool isActive = (tk.takeId == r.activeTakeId);
            juce::String takeLabel = "Take " + juce::String(ti + 1);
            if (!tk.label.empty()) takeLabel += ": " + juce::String(tk.label);
            takesSubMenu.addItem(200 + static_cast<int>(ti), takeLabel, true, isActive);
            auditionSubMenu.addItem(400 + static_cast<int>(ti), takeLabel);
        }
        takesSubMenu.addSeparator();
        takesSubMenu.addItem(197, "Splice Takes...");
        menu.addSubMenu("Select Take", takesSubMenu);
        menu.addSubMenu("Audition Take (selection unchanged)", auditionSubMenu);
        menu.addItem(192, "Inspect Protected Take Sources");
        menu.addItem(199, r.takesExpanded ? "Hide Take Lanes" : "Show Take Lanes");
        menu.addItem(198, "Remove Active Take Choice (Undo available)", r.takes.size() > 1);
        menu.addItem(193, "Rename Active Take...");
        menu.addItem(194, "Audition Active Take");
    }
    
    if (r.type == RegionType::Midi) {
        menu.addItem(195, "MIDI recording: Replace interval", !mEngine.isRecording(), !mProject.midiOverdub);
        menu.addItem(196, "MIDI recording: Overdub", !mEngine.isRecording(), mProject.midiOverdub);
    }
    juce::PopupMenu suggestSubMenu;
    suggestSubMenu.addItem(301, aiMenuLabel("Suggest Part (AI)", "suggest_part"), aiCapabilityRefusal("suggest_part").empty());
    suggestSubMenu.addItem(302, aiMenuLabel("Critique Range (AI)", "critique_range"), aiCapabilityRefusal("critique_range").empty());
    if (r.isGenerated) {
        suggestSubMenu.addItem(303, "Keep Proposal");
    }
    suggestSubMenu.addItem(304, "Assistance Budget...");
    menu.addSubMenu("Suggest", suggestSubMenu);
    menu.addSeparator();
    menu.addItem(305, "Discuss this selection...");
    menu.addItem(306, "Review musical options...");
    menu.addItem(307, "Explore musical options...");
    menu.addSeparator();
    menu.addItem(308, "Lock Edits on This Track", true, track.editLocked); // F59: where people right-click

    juce::PopupMenu subMenu;
    std::vector<std::string> moveTargetTrackIds;
    for (int i = 0; i < (int)mProject.tracks.size(); ++i) {
        auto& t = mProject.tracks[i];
        if (t.id != track.id && isCompatible(t.type, r.type)) {
            subMenu.addItem(100 + static_cast<int>(moveTargetTrackIds.size()), t.name);
            moveTargetTrackIds.push_back(t.id);
        }
    }
    menu.addSubMenu("Move to Track", subMenu);
    
    menu.showMenuAsync(juce::PopupMenu::Options(), [this, rId = r.id, trackId = track.id, moveTargetTrackIds](int result) {
        handleRegionMenuResult(result, rId, trackId, moveTargetTrackIds);
    });
}

void MainComponent::handleRegionMenuResult(int result, const std::string& rId, const std::string& trackId, const std::vector<std::string>& moveTargetTrackIds) {
    if (result == 0) return;
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track) return;
    const auto ids = regionIdsForAction();
    if (result == 1) {
        if (executeCommandWithGUIFeedback(std::make_unique<CopyRegionsCommand>("", ids)))
            executeCommandWithGUIFeedback(std::make_unique<DeleteRegionsCommand>(ids));
    } else if (result == 2) {
        executeCommandWithGUIFeedback(std::make_unique<CopyRegionsCommand>("", ids));
    } else if (result == 3) {
        double playhead = mEngine.getPlayheadBeats();
        executeCommandWithGUIFeedback(std::make_unique<PasteRegionsCommand>(trackId, playhead));
    } else if (result == 4) {
        double first = std::numeric_limits<double>::max(), end = 0.0;
        for (const auto& id : ids) if (auto [owner, selected] = findRegion(mProject, id); selected) {
            first = std::min(first, selected->startBeat); end = std::max(end, selected->startBeat + selected->lengthBeats);
        }
        executeCommandWithGUIFeedback(std::make_unique<DuplicateRegionsCommand>(ids, std::max(0.25, end - first)));
    } else if (result == 5) {
        executeCommandWithGUIFeedback(std::make_unique<DeleteRegionsCommand>(ids));
    } else {
        handleRegionMenuResultExtended(result, rId, trackId, region, moveTargetTrackIds);
    }
    repaint();
}

void MainComponent::handleRegionMenuResultExtended(int result, const std::string& rId, const std::string& trackId, Region* region, const std::vector<std::string>& moveTargetTrackIds) {
    if (result == 305) {
        promptCollaborationContext();
    } else if (result == 306) {
        showCollaborationWindow();
    } else if (result == 307) {
        showExploreWindow();
    } else if (result == 13) {
        Track* targetTrack = findTrack(mProject, trackId);
        // F59 s1: audio joins too (JoinRegionsCommand says when it cannot).
        if (region && targetTrack) {
            const Region* adjRegion = nullptr;
            for (const auto& other : targetTrack->regions) {
                if (other.id != region->id && other.type == region->type) {
                    if (std::abs(other.startBeat - (region->startBeat + region->lengthBeats)) < 0.01 ||
                        std::abs(region->startBeat - (other.startBeat + other.lengthBeats)) < 0.01) {
                        adjRegion = &other;
                        break;
                    }
                }
            }
            if (adjRegion) {
                std::string r1 = region->startBeat < adjRegion->startBeat ? region->id : adjRegion->id;
                std::string r2 = region->startBeat < adjRegion->startBeat ? adjRegion->id : region->id;
                executeCommandWithGUIFeedback(std::make_unique<JoinRegionsCommand>(targetTrack->id, r1, r2));
            } else {
                flashWarning("Join needs a neighbour: no region of the same kind starts or ends right against this one.");
            }
        }
    } else if (result == 6) {
        double playhead = mEngine.getPlayheadBeats();
        if (playhead > region->startBeat && playhead < region->startBeat + region->lengthBeats) {
            executeCommandWithGUIFeedback(std::make_unique<SplitRegionCommand>(rId, playhead));
        }
    } else if (result == 7) {
        askToRenameRegion(rId);
    } else if (result == 8) {
        regenerateVocalTake(rId, false);
    } else if (result == 9) {
        regenerateVocalTake(rId, true);
    } else if (result == 10) {
        askToGenerateVoiceFromRegion(rId);
    } else if (result == 11) {
        mUndoStack.executeCommand(std::make_unique<ClearLoopTempoCommand>(rId), mProject);
    } else if (result == 12) {
        showDistributeLyricsDialog(rId);
    } else if (result == 14) {
        showTuneTakeDialog(rId);
    } else if (result == 17) {
        showRecordingWords(rId);
    } else if (result == 18) {
        showIdeasHeard(rId);
    } else if (result == 19) {
        showFitCheck(rId);
    } else if (result == 15 || result == 16) {
        const double nudge = mSnapCombo.getSelectedId() == 1 ? 4.0
            : (mSnapCombo.getSelectedId() == 2 ? 1.0
            : (mSnapCombo.getSelectedId() == 3 ? 0.25 : 1.0));
        moveSelectedRegions(result == 15 ? -nudge : nudge);
    } else if (result == 197) {
        // Splice Takes: region context menu item -> SpliceTakeCommand
        askToSpliceTake(rId);
    } else if (result == 191) {
        askToAddRegionAsTake(rId);
    } else if (result == 192) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Protected Take Sources",
            juce::JSON::toString(protectedTakeSources(mProject, mUndoStack), true));
    } else if (result >= 400 && result < 500) {
        const auto index = static_cast<size_t>(result - 400);
        if (region && index < region->takes.size()) auditionTake(rId, region->takes[index].takeId);
    } else if (result == 193) {
        askToRenameTake(rId);
    } else if (result == 194) {
        auditionActiveTake(rId);
    } else if (result == 195 || result == 196) {
        if (mEngine.isRecording()) sayAboutVersions("Stop recording before changing MIDI recording mode.", false);
        else executeCommandWithGUIFeedback(std::make_unique<SetMidiOverdubCommand>(result == 196));
    } else if (result == 199) {
        mUndoStack.executeCommand(std::make_unique<ToggleTakeLanesCommand>(rId), mProject);
    } else if (result == 198) {
        if (region && !region->activeTakeId.empty()) {
            mEngine.previews().stopAll();
            executeCommandWithGUIFeedback(std::make_unique<DeleteTakeCommand>(rId, region->activeTakeId, true));
        }
    } else if (result == 308) {
        toggleTrackEditLock(trackId);
    } else if (result == 301) {
        executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "suggest_part", trackId, 0.0, 16.0));
    } else if (result == 302) {
        executeCommandWithGUIFeedback(std::make_unique<RequestServiceCapabilityCommand>("singing_voice", "critique_range", trackId, 0.0, 16.0));
    } else if (result == 303) {
        // "Keep suggestion"
        executeCommandWithGUIFeedback(std::make_unique<AcceptProposalCommand>(trackId, rId));
    } else if (result == 304) {
        promptServiceBudgetDialog();
    } else if (result >= 200 && result < 300) {
        int takeIdx = result - 200;
        if (region && takeIdx >= 0 && takeIdx < (int)region->takes.size()) {
            mEngine.previews().stopAll();
            executeCommandWithGUIFeedback(std::make_unique<SelectTakeCommand>(rId, region->takes[static_cast<size_t>(takeIdx)].takeId, true));
        }
    } else if (result >= 100) {
        int trackIdx = result - 100;
        if (trackIdx >= 0 && trackIdx < (int)moveTargetTrackIds.size()) {
            mUndoStack.executeCommand(std::make_unique<MoveRegionCommand>(rId, moveTargetTrackIds[static_cast<size_t>(trackIdx)], region->startBeat), mProject);
        }
    }
}

/** Existing Import Audio creates the donor; this choice retains that region and its original. */
void MainComponent::askToAddRegionAsTake(const std::string& regionId) {
    auto [track, target] = findRegion(mProject, regionId);
    if (!target) return;
    juce::StringArray names; std::vector<std::string> ids;
    for (const auto& t : mProject.tracks) for (const auto& r : t.regions)
        if (r.id != regionId && r.type == target->type) { names.add(t.name + ": " + r.name + " (" + r.id + ")"); ids.push_back(r.id); }
    if (ids.empty()) { sayAboutVersions("Import another audio clip (Ctrl+I), or record another region, then add it as a take here.", false); return; }
    auto* dialog = new juce::AlertWindow("Add Another Take", "Choose an imported or recorded region. Both originals are retained.", juce::AlertWindow::QuestionIcon);
    dialog->addComboBox("source", names, "Source region");
    dialog->addButton("Add as take", 1); dialog->addButton("Cancel", 0);
    const auto session = currentSongSession(); juce::Component::SafePointer<MainComponent> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, regionId, ids, session](int answer) {
        if (safe && answer == 1 && currentSongSession() == session) {
            const auto index = dialog->getComboBoxComponent("source")->getSelectedItemIndex();
            if (index >= 0 && index < static_cast<int>(ids.size())) {
                safe->mEngine.previews().stopAll();
                safe->executeCommandWithGUIFeedback(std::make_unique<AddRegionAsTakeCommand>(regionId, ids[index]));
            }
        }
        delete dialog;
    }));
}

/** F58: labels are independent of disk filenames and Undoable. */
void MainComponent::askToRenameTake(const std::string& regionId) {
    auto [track, region] = findRegion(mProject, regionId);
    if (!region) return;
    const auto* take = takeById(*region, region->activeTakeId);
    if (!take) return;
    auto* dialog = new juce::AlertWindow("Rename Take", "Name this performance:", juce::AlertWindow::QuestionIcon);
    dialog->addTextEditor("label", take->label, "Take name");
    dialog->addButton("Rename", 1); dialog->addButton("Cancel", 0);
    const auto session = currentSongSession();
    const auto id = take->takeId;
    juce::Component::SafePointer<MainComponent> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, regionId, id, session](int answer) {
        if (safe && answer == 1 && currentSongSession() == session)
            safe->executeCommandWithGUIFeedback(std::make_unique<RenameTakeCommand>(regionId, id, dialog->getTextEditorContents("label").toStdString()));
        delete dialog;
    }));
}

/** F58: explicitly pick one phrase; nothing outside the range is replaced. */
void MainComponent::askToSpliceTake(const std::string& regionId) {
    auto [track, region] = findRegion(mProject, regionId);
    if (!region || region->takes.empty()) return;
    auto* dialog = new juce::AlertWindow("Splice a Phrase", "Beats are relative to this region. Originals stay in the take lanes. "
        "Crossfade overlap stays inside the chosen interval.", juce::AlertWindow::QuestionIcon);
    juce::StringArray names; std::vector<std::string> ids;
    for (const auto& take : region->takes) { names.add(take.label); ids.push_back(take.takeId); }
    dialog->addComboBox("take", names, "Use take");
    dialog->addTextEditor("start", "0", "From beat");
    dialog->addTextEditor("end", juce::String(region->lengthBeats), "To beat (exclusive)");
    dialog->addTextEditor("fade", "0.05", "Crossfade beats (0 to 1)");
    dialog->addButton("Splice phrase", 1); dialog->addButton("Cancel", 0);
    const auto session = currentSongSession(); juce::Component::SafePointer<MainComponent> safe(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([safe, dialog, regionId, ids, session](int answer) {
        if (safe && answer == 1 && currentSongSession() == session)
            safe->spliceTakeFromDialog(*dialog, regionId, ids);
        delete dialog;
    }));
}

/** Reject incomplete numeric text rather than silently interpreting it as beat zero. */
void MainComponent::spliceTakeFromDialog(juce::AlertWindow& dialog, const std::string& regionId,
                                       const std::vector<std::string>& ids) {
    const auto index = dialog.getComboBoxComponent("take")->getSelectedItemIndex();
    if (index < 0 || index >= static_cast<int>(ids.size())) return;
    auto number = [&](const char* field) {
        const auto text = dialog.getTextEditorContents(field).trim().toStdString();
        size_t consumed = 0;
        const double value = std::stod(text, &consumed);
        if (consumed != text.size() || !std::isfinite(value)) throw std::invalid_argument("invalid beat");
        return value;
    };
    try {
        const double start = number("start"), end = number("end"), fade = number("fade");
        mEngine.previews().stopAll();
        executeCommandWithGUIFeedback(std::make_unique<SpliceTakeCommand>(regionId,
            std::vector<TakeSpliceChoice>{{start, ids[index]}}, end, fade, true));
    } catch (const std::exception&) {
        sayAboutVersions("Enter a number for each phrase boundary and crossfade extent.", false);
    }
}

/** Audition does not select a take or consume an Undo action. */
void MainComponent::auditionActiveTake(const std::string& regionId) {
    auto [track, region] = findRegion(mProject, regionId);
    if (!region) return;
    auditionTake(regionId, region->activeTakeId);
}

void MainComponent::auditionTake(const std::string& regionId, const std::string& takeId) {
    if (mEngine.isRecording()) { sayAboutVersions("Stop recording before auditioning a take.", false); return; }
    AuditionTakeCommand command(regionId, takeId, &mEngine.previews());
    const bool ok = command.execute(mProject);
    sayAboutVersions(ok ? command.getResultMessage() : command.getErrorMessage(), ok);
}

void MainComponent::askToRenameRegion(const std::string& rId) {
    auto* aw = new juce::AlertWindow("Rename Region", "Enter new name:", juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("name", "", "New name");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw, rId](int res) {
        if (res == 1) {
            auto name = aw->getTextEditorContents("name").toStdString();
            if (!name.empty()) {
                mUndoStack.executeCommand(std::make_unique<RenameRegionCommand>(rId, name), mProject);
                repaint();
            }
        }
        delete aw;
    }));
}

/** Hearing H2 part 2: opens the Words window for one recording. Reading and putting in go through the same
 *  job and command an AI uses (hear_words, set_recording_words), so both doors do the same thing. */
void MainComponent::showRecordingWords(const std::string& rId) {
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track || region->type != RegionType::Audio) return;
    RecordingWordsWindowSetup setup;
    setup.regionId = rId;
    setup.title = "\"" + track->name + "\", region " + rId;
    setup.takeId = region->activeTakeId;
    setup.words = region->lyrics;
    setup.source = region->lyricsSource;
    juce::Component::SafePointer<MainComponent> safe(this);
    setup.startReading = [safe, rId](std::function<void(const Job&)> done, std::string& error) -> std::string {
        if (!safe) { error = "Tocco's window is closing."; return {}; }
        if (!installedSpeechModel()) {   // said to the person; the job's own refusal is worded for an AI
            error = "No speech reader is installed yet. Choose Help > Install Speech Reader, then press Read the Words again.";
            return {};
        }
        return enqueueWordsReading(safe->mProject, rId, "", std::move(done), error);
    };
    setup.putIn = [safe, rId](const std::string& words, const std::string& source) -> std::string {
        if (!safe) return "Tocco's window is closing.";
        if (!safe->mUndoStack.executeCommand(std::make_unique<SetRecordingWordsCommand>(rId, words, source), safe->mProject))
            return safe->mUndoStack.getLastErrorMsg();
        safe->repaint();
        return "";
    };
    showRecordingWordsWindow(std::move(setup));
}

/** Hearing H5b: opens the Musical Ideas Heard window for one recording. Listening runs the same job an AI's
 *  spot_musical_ideas runs, so both doors see the same words. */
void MainComponent::showIdeasHeard(const std::string& rId) {
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track || region->type != RegionType::Audio) return;
    IdeasHeardWindowSetup setup;
    setup.title = "\"" + track->name + "\", region " + rId;
    juce::Component::SafePointer<MainComponent> safe(this);
    setup.startListening = [safe, rId](std::function<void(const Job&)> done, std::string& error) -> std::string {
        if (!safe) { error = "Tocco's window is closing."; return {}; }
        return enqueueIdeaSpotting(safe->mProject, rId, "", std::move(done), error);
    };
    setup.openCatalogue = [] { showMusicalIdeasWindow(); };
    showIdeasHeardWindow(std::move(setup));
}

/** Hearing H5d: opens the fit checks for one part. Checking runs the same job an AI's check_part_fit runs. */
void MainComponent::showFitCheck(const std::string& rId) {
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track || region->type != RegionType::Midi) return;
    FitCheckWindowSetup setup;
    setup.title = "\"" + track->name + "\", region " + rId;
    for (const auto& t : mProject.tracks)
        for (const auto& r : t.regions)
            if (r.type == RegionType::Audio) setup.recordings.push_back({r.id, "\"" + t.name + "\", region " + r.id});
    juce::Component::SafePointer<MainComponent> safe(this);
    setup.startCheck = [safe, rId](const std::string& vocal, std::function<void(const Job&)> done, std::string& error) -> std::string {
        if (!safe) { error = "Tocco's window is closing."; return {}; }
        return enqueueFitCheck(safe->mProject, vocal, rId, std::move(done), error);
    };
    showFitCheckWindow(std::move(setup));
}

void MainComponent::showDistributeLyricsDialog(const std::string& rId) {
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track || region->type != RegionType::Midi) return;

    std::vector<tocco::NoteRef> noteRefs;
    for (const auto& n : region->midiNotes) {
        tocco::NoteRef nr;
        nr.id = n.id;
        nr.startBeat = n.startBeat;
        nr.pitch = n.pitch;
        nr.currentLyric = n.lyric;
        nr.currentIsMelisma = n.isMelisma;
        noteRefs.push_back(nr);
    }

    auto dialog = std::make_unique<tocco::DistributeLyricsDialog>(noteRefs);
    auto* rawDialog = dialog.get();

    juce::CallOutBox::launchAsynchronously(
        std::move(dialog),
        getScreenBounds().withSize(450, 260),
        nullptr
    );

    rawDialog->onApply = [this, rId, rawDialog](const std::vector<std::string>& syllables) {
        mUndoStack.executeCommand(std::make_unique<DistributeLyricsCommand>(rId, syllables), mProject);
        if (auto* cob = rawDialog->findParentComponentOfClass<juce::CallOutBox>()) {
            cob->dismiss();
        }
        repaint();
    };

    rawDialog->onCancel = [rawDialog]() {
        if (auto* cob = rawDialog->findParentComponentOfClass<juce::CallOutBox>()) {
            cob->dismiss();
        }
    };
}

void MainComponent::showEmptySpaceContextMenu(Track& track, double clickBeat) {
    juce::PopupMenu menu;
    menu.addItem(1, "Paste", ClipboardManager::getInstance().hasRegions());
    if (track.type == TrackType::Midi) {
        menu.addItem(2, "Create Empty MIDI Region");
    } else if (track.type == TrackType::Drummer) {
        menu.addItem(3, "Generate Drummer Pattern");
    }
    menu.showMenuAsync(juce::PopupMenu::Options(), [this, trackId = track.id, clickBeat](int result) {
        if (result == 1) {
            executeCommandWithGUIFeedback(std::make_unique<PasteRegionsCommand>(trackId, clickBeat));
        } else if (result == 2) {
            double snapBeatVal = snapBeat(clickBeat);
            mUndoStack.executeCommand(std::make_unique<CreateMidiRegionCommand>(trackId, snapBeatVal, 4.0, ""), mProject);
        } else if (result == 3) {
            double snapBeatVal = snapBeat(clickBeat);
            mUndoStack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(&mEngine, trackId, "", snapBeatVal, 4.0), mProject);
        }
        repaint();
    });
}
int MainComponent::getTrackIndex(const std::string& trackId) const {
    for (int i = 0; i < static_cast<int>(mProject.tracks.size()); ++i) {
        if (mProject.tracks[i].id == trackId) return i;
    }
    return -1;
}

/** Preparing a patch never changes the selected track, dirty flag or Undo. */
void MainComponent::previewInstrument(const std::string& preset, bool bypass) {
    std::weak_ptr<int> alive = mAliveToken;
    AuditionInstrumentCommand command(preset, mEngine.previews().outputRate(), bypass,
        [alive, self = this](const Job& job, std::shared_ptr<const InstrumentAuditionResult> result) {
            if (!alive.lock()) return;
            const bool ok = job.status == JobStatus::Done && result->ok;
            auto text = ok ? "Preview only: " + result->name + "; trim "
                + juce::String(double(result->metadata["applied_trim_db"]), 1).toStdString()
                + " dB over the -9 dB audition fader. Insertion level is unchanged."
                : "Could not preview: " + (result->error.empty() ? job.error : result->error);
            self->showFlash(text, ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Error);
        }, &mEngine.previews());
    const bool ok = command.execute(mProject);
    showFlash(ok ? command.getResultMessage() : command.getErrorMessage(),
              ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Error);
}

void MainComponent::cachePresets() {
    mPresetCache.clear();
    // F64: every page, not the first 100 -- the shelf alone is 101 patches, and the
    // ones that sorted last used to be missing from the menu without a word.
    const auto rows = collectAllCatalogRows([](int offset, int limit) {
        return instrumentAuditionCatalog(offset, limit);
    });
    for (const auto& row : rows) {
        PresetCacheEntry entry;
        entry.name = row["name"].toString().toStdString();
        entry.presetKey = row["preset"].toString().toStdString();
        entry.category = row["category"].toString().toStdString();
        entry.sfzPath = row["sfz_path"].toString().toStdString();
        if (const auto* fx = row["inserts"].getArray()) entry.bringsEffects = !fx->isEmpty();
        entry.available = bool(row["available"]) || row["type"].toString() == "vst";
        entry.previewReady = bool(row["preview_ready"]);
        entry.unavailableReason = row["unavailable_reason"].toString().toStdString();
        entry.waveShape = int(row.getProperty("wave_shape", row.getProperty("waveShape", 0)));
        entry.attack = float(row.getProperty("attack", .004)); entry.decay = float(row.getProperty("decay", .1));
        entry.sustain = float(row.getProperty("sustain", .65)); entry.release = float(row.getProperty("release", .15));
        mPresetCache.push_back(entry);
    }
}

std::string MainComponent::getInstrumentNameForTrack(const Track& track) const {
    if (track.type == TrackType::Audio) return "Audio";
    if (track.type == TrackType::Drummer) return "Drummer";
    
    // Check for VST3 instrument
    for (const auto& fx : track.inserts) {
        if (fx.type == EffectType::VstPlugin && fx.isInstrument) {
            return fx.pluginName;
        }
    }
    
    if (!track.sfzPath.empty()) {
        for (const auto& p : mPresetCache) {
            if (!p.sfzPath.empty() && 
                (p.sfzPath == track.sfzPath || 
                 juce::File(p.sfzPath).getFileName() == juce::File(track.sfzPath).getFileName())) {
                return p.name;
            }
        }
        return juce::File(track.sfzPath).getFileNameWithoutExtension().toStdString();
    }
    
    // Check preset cache
    for (const auto& p : mPresetCache) {
        if (p.sfzPath.empty() &&
            p.waveShape == track.synthWaveShape &&
            std::abs(p.attack - track.synthAttack) < 1e-4f &&
            std::abs(p.decay - track.synthDecay) < 1e-4f &&
            std::abs(p.sustain - track.synthSustain) < 1e-4f &&
            std::abs(p.release - track.synthRelease) < 1e-4f) {
            return p.name;
        }
    }
    
    // Fallback to wave shape name
    switch (track.synthWaveShape) {
        case 0: return "Sine";
        case 1: return "Square";
        case 2: return "Triangle";
        case 3: return "Sawtooth";
        case 4: return "Default Piano";
        default: return "Built-in Synth";
    }
}

void MainComponent::showInstrumentPickerMenu(const std::string& trackId, juce::Component* targetComponent) {
    auto* track = findTrack(mProject, trackId);
    if (!track) return;

    juce::PopupMenu menu;

    // F64: type to find one among ~115, and keep a sound you shaped for later.
    menu.addItem(60, "Find an instrument...");
    menu.addItem(61, "Save this sound as my patch...", track->type == TrackType::Midi || track->type == TrackType::Drummer);
    menu.addSeparator();

    // 1. Built-in Synths sub-menu
    juce::PopupMenu synthMenu;
    synthMenu.addItem(1000, "Sine", true, track->synthWaveShape == 0 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1001, "Square", true, track->synthWaveShape == 1 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1002, "Triangle", true, track->synthWaveShape == 2 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1003, "Sawtooth", true, track->synthWaveShape == 3 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1004, "Default Piano", true, track->synthWaveShape == 4 && track->inserts.empty() && track->sfzPath.empty());
    menu.addSubMenu("Built-in Synth", synthMenu);

    // 2. Presets sub-menu grouped by category with audition buttons
    juce::PopupMenu presetSubMenu;
    std::map<std::string, std::vector<size_t>> categorizedPresets;
    for (size_t i = 0; i < mPresetCache.size(); ++i) {
        std::string cat = mPresetCache[i].category.empty() ? "Uncategorized" : mPresetCache[i].category;
        categorizedPresets[cat].push_back(i);
    }

    int itemBaseId = 2000;
    for (const auto& pair : categorizedPresets) {
        juce::PopupMenu catMenu;
        for (size_t idx : pair.second) {
            const auto& preset = mPresetCache[idx];
            bool matches = false;
            // F64: variants share one recording (Grand / Bright Grand / Felt), so the
            // sound alone cannot say which patch is on the track; its effects can.
            const bool effectsMatch = patchEffectsMatch(preset.name, preset.bringsEffects, *track);
            if (!effectsMatch) {
                matches = false;
            } else if (!track->sfzPath.empty()) {
                matches = (!preset.sfzPath.empty() && 
                           (preset.sfzPath == track->sfzPath || 
                            juce::File(preset.sfzPath).getFileName() == juce::File(track->sfzPath).getFileName()));
            } else {
                matches = (preset.sfzPath.empty() &&
                           track->synthWaveShape == preset.waveShape &&
                           std::abs(track->synthAttack - preset.attack) < 1e-4f &&
                           std::abs(track->synthDecay - preset.decay) < 1e-4f &&
                           std::abs(track->synthSustain - preset.sustain) < 1e-4f &&
                           std::abs(track->synthRelease - preset.release) < 1e-4f &&
                           std::none_of(track->inserts.begin(), track->inserts.end(),
                               [](const InsertEffect& fx) { return fx.type == EffectType::VstPlugin && fx.isInstrument; }));
            }
            juce::PopupMenu patchMenu;
            if (!preset.unavailableReason.empty()) patchMenu.addItem(0, juce::String(preset.unavailableReason), false);
            patchMenu.addItem(4000 + static_cast<int>(idx), "Preview at measured level", preset.previewReady);
            patchMenu.addItem(5000 + static_cast<int>(idx), "Bypass preview level trim", preset.previewReady);
            patchMenu.addItem(4000 + static_cast<int>(idx), "Reset preview to measured level", preset.previewReady);
            patchMenu.addSeparator();
            // F64: the patch now brings its own measured level trim, so "original level"
            // would no longer be true; the preview level is still disclosed above.
            patchMenu.addItem(itemBaseId + static_cast<int>(idx), "Use on track", preset.available, matches);
            catMenu.addSubMenu(juce::String(preset.name), patchMenu, true, nullptr, matches);
        }
        presetSubMenu.addSubMenu(pair.first, catMenu);
    }
    menu.addSubMenu("Sampled (SFZ & Presets)", presetSubMenu);

    // 3. VST Instruments sub-menu
    juce::PopupMenu vstMenu;
    auto scannedPlugins = mEngine.getScannedPluginsVar();
    int vstId = 3000;
    std::string activePluginPath;
    std::string activePluginId;
    std::string activePluginName;

    for (const auto& fx : track->inserts) {
        if (fx.type == EffectType::VstPlugin && fx.isInstrument) {
            activePluginPath = fx.pluginPath;
            activePluginId = fx.id;
            activePluginName = fx.pluginName.empty() ? fx.pluginPath : fx.pluginName;
            break;
        }
    }
    
    std::vector<std::pair<std::string, std::string>> vsts;
    for (const auto& var : scannedPlugins) {
        if (auto* obj = var.getDynamicObject()) {
            bool isInst = static_cast<bool>(obj->getProperty("is_instrument"));
            if (isInst && shouldShowPlugin(var)) {
                std::string name = obj->getProperty("name").toString().toStdString();
                std::string path = obj->getProperty("path").toString().toStdString();
                vsts.push_back({name, path});
            }
        }
    }
    
    for (size_t i = 0; i < vsts.size(); ++i) {
        bool matches = (!activePluginPath.empty() && (vsts[i].second == activePluginPath || vsts[i].first == activePluginPath));
        vstMenu.addItem(vstId++, vsts[i].first, true, matches);
    }
    menu.addSubMenu("VST3 Instruments", vstMenu);

    if (!activePluginId.empty()) {
        menu.addSeparator();
        menu.addItem(50, "Open Plugin Window (" + activePluginName + ")", true);
    }

    menu.addSeparator();

    // 4. Scan option
    bool isScanning = (mEngine.getPluginScanStatus() == "scanning");
    if (isScanning) {
        menu.addItem(100, "Scanning Plugins...", false);
    } else {
        menu.addItem(100, "Scan for Plugins", true);
    }

    // Show menu
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(targetComponent),
                       [this, trackId, activePluginId, vsts](int result) {
                           if (result == 0) return;
                           
                           auto* t = findTrack(mProject, trackId);
                           if (!t) return;
                           
                           if (result >= 4000 && result < 5000 + static_cast<int>(mPresetCache.size())) {
                               const bool bypass = result >= 5000;
                               const int index = result - (bypass ? 5000 : 4000);
                               if (index >= 0 && index < static_cast<int>(mPresetCache.size()))
                                   previewInstrument(mPresetCache[index].presetKey, bypass);
                               return;
                           }
                           if (result == 50 && !activePluginId.empty()) {
                               openPluginEditor(trackId, activePluginId);
                               return;
                           }
                           if (result == 60) { showInstrumentFinder(trackId); return; }
                           if (result == 61) { promptSaveTrackPatch(trackId); return; }

                           if (result == 100) {
                               mUndoStack.executeCommand(std::make_unique<ScanPluginsCommand>(mEngine), mProject);
                               return;
                           }

                           
                           if (result >= 1000 && result <= 1004) {
                                int shape = result - 1000;
                                closePluginEditorsForTrack(trackId);
                                if (!mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                                    &mEngine, trackId, 0.1f, 0.1f, 0.8f, 0.3f, shape
                                ), mProject)) {
                                    juce::AlertWindow::showMessageBoxAsync(
                                        juce::AlertWindow::WarningIcon,
                                        "Instrument Load Error",
                                        juce::String(mUndoStack.getLastErrorMsg())
                                    );
                                } else {
                                    // F64: say what changed -- which effects were swapped, which kept.
                                    showFlash(mUndoStack.getLastResultMessage(), MetalStatusBar::Severity::Ok);
                                }
                            } else if (result >= 2000 && result < 2000 + (int)mPresetCache.size()) {
                                int idx = result - 2000;
                                if (idx >= 0 && idx < (int)mPresetCache.size())
                                    useInstrumentPreset(trackId, mPresetCache[idx].presetKey);
                            } else if (result >= 3000 && result < 3000 + (int)vsts.size()) {
                                int idx = result - 3000;
                                if (idx >= 0 && idx < (int)vsts.size()) {
                                    closePluginEditorsForTrack(trackId);
                                    if (!mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                                        &mEngine, trackId, vsts[idx].first, vsts[idx].second
                                    ), mProject)) {
                                        juce::AlertWindow::showMessageBoxAsync(
                                            juce::AlertWindow::WarningIcon,
                                            "Instrument Load Error",
                                            juce::String(mUndoStack.getLastErrorMsg())
                                        );
                                    } else {
                                        // F64: say what changed -- which effects were swapped, which kept.
                                        showFlash(mUndoStack.getLastResultMessage(), MetalStatusBar::Severity::Ok);
                                    }
                                }
                            }

                       });
}

void MainComponent::useInstrumentPreset(const std::string& trackId, const std::string& presetKey) {
    // One door for the menu and the Find window: the same command, one Undo, and a
    // status line naming which effects were swapped and which were kept (F64).
    closePluginEditorsForTrack(trackId);
    if (!mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(&mEngine, trackId, presetKey), mProject)) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Instrument Load Error",
                                               juce::String(mUndoStack.getLastErrorMsg()));
    } else {
        showFlash(mUndoStack.getLastResultMessage(), MetalStatusBar::Severity::Ok);
    }
    mEngine.previews().stopAll();
}

void MainComponent::showInstrumentFinder(const std::string& trackId) {
    // A finder already open belongs to another track: close it (launchAsync windows
    // delete themselves when dismissed -- deleting here too would delete twice).
    if (auto* open = mInstrumentFinder.getComponent())
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->exitModalState(0);
    const auto* track = findTrack(mProject, trackId);
    if (track == nullptr) return;
    cachePresets();   // a patch saved a moment ago must be findable
    juce::Array<juce::var> rows = collectAllCatalogRows([](int offset, int limit) { return instrumentAuditionCatalog(offset, limit); });
    juce::Component::SafePointer<MainComponent> self(this);
    auto* panel = new InstrumentFinderPanel(rows, juce::String(track->name.empty() ? track->id : track->name), {
        [self](const std::string& key) { if (self != nullptr) self->previewInstrument(key, false); },
        [self, trackId](const std::string& key) { if (self != nullptr) self->useInstrumentPreset(trackId, key); }});
    panel->setSize(680, 620);
    mInstrumentFinder = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Find an Instrument";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::promptSaveTrackPatch(const std::string& trackId) {
    const auto* track = findTrack(mProject, trackId);
    if (track == nullptr) return;
    auto* aw = new juce::AlertWindow("Save as My Patch",
        "Saves this track's instrument, its envelope and every built-in effect on it, in order, "
        "to My Patches. Choose it later from the instrument menu or Find an instrument.",
        juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("name", juce::String(getInstrumentNameForTrack(*track)) + " (mine)", "Name:");
    aw->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Replace if it exists", 2);
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    juce::Component::SafePointer<MainComponent> self(this);
    // One owner: the callback deletes the window (the F59 double-delete crash came
    // from handing it to two owners).
    aw->enterModalState(true, juce::ModalCallbackFunction::create([self, aw, trackId](int choice) {
        const auto name = aw->getTextEditorContents("name").toStdString();
        delete aw;
        if (choice == 0 || self == nullptr) return;
        const auto* t = findTrack(self->mProject, trackId);
        if (t == nullptr) return;
        const auto saved = saveTrackAsPatch(*t, self->mProject, name, choice == 2);
        self->showFlash(saved.ok ? saved.message : saved.error,
                        saved.ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
        if (saved.ok) self->cachePresets();
    }));
}

void MainComponent::initLcdCallbacks() {
    mLcd.onSigClicked = [this] { handleLcdSigClick(); };
    mLcd.onKeyClicked = [this] { showSetProjectKeyMenu(); };
    mLcd.onBpmClicked = [this] { handleLcdBpmClick(); };
}

void MainComponent::handleLcdSigClick() {
    juce::PopupMenu menu;
    menu.addItem(1, "4/4");
    menu.addItem(2, "3/4");
    menu.addItem(3, "6/8");
    menu.addItem(4, "2/4");
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mLcd), [this](int result) {
        if (result == 1) mUndoStack.executeCommand(std::make_unique<SetTimeSignatureCommand>(mEngine, 4, 4), mProject);
        else if (result == 2) mUndoStack.executeCommand(std::make_unique<SetTimeSignatureCommand>(mEngine, 3, 4), mProject);
        else if (result == 3) mUndoStack.executeCommand(std::make_unique<SetTimeSignatureCommand>(mEngine, 6, 8), mProject);
        else if (result == 4) mUndoStack.executeCommand(std::make_unique<SetTimeSignatureCommand>(mEngine, 2, 4), mProject);
        repaint();
    });
}

void MainComponent::handleLcdBpmClick() {
    auto* aw = new juce::AlertWindow("Set BPM", "Enter new tempo (BPM):", juce::AlertWindow::QuestionIcon);
    aw->addTextEditor("bpm", juce::String(mProject.bpm, 1), "BPM");
    aw->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw](int res) {
        if (res == 1) {
            double val = aw->getTextEditorContents("bpm").getDoubleValue();
            if (val >= 20.0 && val <= 300.0) {
                mUndoStack.executeCommand(std::make_unique<SetTempoCommand>(mEngine, val), mProject);
                repaint();
            }
        }
        delete aw;
    }));
}

void MainComponent::regenerateVocalTake(const std::string& regionId, bool fromCurrentNotes)
{
    auto* client = GuestServiceClient::getActiveInstance();
    if (!client) return;

    if (client->hasActiveJob()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "SVS Engine Busy",
            "A vocal generation job is already running. Please wait for it to finish or cancel it first.",
            "OK"
        );
        return;
    }

    auto [track, region] = findRegion(mProject, regionId);
    if (!region || !track) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Error",
            "Target vocal region not found.",
            "OK"
        );
        return;
    }

    std::string payloadJson;
    const std::string voice = resolveEffectiveVoice(
        mProject, track->id, region->sourceMidiRegionId, region->voiceId,
        client->getAvailableVoices());

    if (fromCurrentNotes) {
        bool hasMidi = false;
        if (!region->sourceMidiTrackId.empty() && !region->sourceMidiRegionId.empty()) {
            for (const auto& t : mProject.tracks) {
                if (t.id == region->sourceMidiTrackId) {
                    for (const auto& mr : t.regions) {
                        if (mr.id == region->sourceMidiRegionId) {
                            hasMidi = true;
                            break;
                        }
                    }
                    break;
                }
            }
        }

        if (!hasMidi) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon,
                "Regeneration Failed",
                "Source MIDI region was deleted or moved. Cannot regenerate from current notes.",
                "OK"
            );
            return;
        }

        juce::File dummyFile("");
        juce::var newPayload = client->createSingingPayload(mProject, region->sourceMidiTrackId, region->sourceMidiRegionId, region->startBeat, region->lengthBeats, dummyFile, 44100);
        payloadJson = juce::JSON::toString(newPayload).toStdString();
    } else {
        payloadJson = region->singingRequestPayload;
    }

    if (payloadJson.empty()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Regeneration Failed",
            "Vocal region has no stored provenance payload.",
            "OK"
        );
        return;
    }

    const auto context = makeProjectJobContext({ track->id, regionId });
    std::string jobId = client->submitRegenerateJob(regionId, track->id, region->startBeat,
        region->lengthBeats, voice, payloadJson, context);
    if (jobId.empty()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "SVS Error",
            "Could not submit regeneration job.",
            "OK"
        );
        return;
    }

    mProgressFraction = 0.0;
}

void MainComponent::checkTruncationAndGenerate(const std::string& audioTrackId, double sb, double lb, int p, const std::string& midiTrackId, const std::string& midiRegionId) {
    auto [midiTrack, midiRegion] = findRegion(mProject, midiRegionId);
    if (!midiTrack || !midiRegion) return;
    
    auto [excludedCount, clippedCount] = MusiqueBox::GuestServiceClient::countTruncatedNotes(*midiRegion, sb, lb);
    if (excludedCount > 0 || clippedCount > 0) {
        std::string warnMsg = "";
        if (excludedCount > 0) {
            warnMsg = std::to_string(excludedCount) + " notes (and their lyrics) outside the requested range will not be sung.";
            if (clippedCount > 0) {
                warnMsg += " " + std::to_string(clippedCount) + " notes will be clipped to fit the requested range.";
            }
        } else {
            warnMsg = std::to_string(clippedCount) + " notes will be clipped to fit the requested range.";
        }
        juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::WarningIcon, 
            "Note Truncation Warning", 
            juce::String(warnMsg) + "\n\nDo you want to proceed?", 
            "Proceed", 
            "Cancel", 
            this,
            juce::ModalCallbackFunction::create([this, audioTrackId, sb, lb, p, midiTrackId, midiRegionId](int result) {
                if (result == 1) {
                    startSvsGenerationExplicit(audioTrackId, sb, lb, p, midiTrackId, midiRegionId);
                }
            })
        );
    } else {
        startSvsGenerationExplicit(audioTrackId, sb, lb, p, midiTrackId, midiRegionId);
    }
}

bool MainComponent::executeCommandWithGUIFeedback(std::unique_ptr<Command> cmd, std::string* outCreatedId) {
    if (mUndoStack.executeCommand(std::move(cmd), mProject, outCreatedId)) {
        juce::String msg = mUndoStack.getLastResultMessage();
        if (msg.isNotEmpty()) {
            if (msg.contains("warning") || msg.contains("Warning") || msg.contains("drift") || msg.contains("suggests")) {
                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    "Warning",
                    msg,
                    "OK"
                );
            } else {
                mFlashMessage = msg;
                mFlashMessageSeverity = MetalStatusBar::Severity::Ok;
                mFlashMessageTicks = 30; // 3 seconds
            }
        }
        return true;
    }
    // F33c s3: a refusal used to be silent here -- the command wrote an error
    // message, this function dropped it, and the user saw a button that did
    // nothing and said nothing. Flashed rather than shown in a modal, because a
    // refusal is information and not an interruption.
    juce::String failure = mUndoStack.getLastErrorMsg();
    if (failure.isNotEmpty()) flashWarning(failure.toStdString());
    return false;
}

/**
 * Shows a refusal in the status bar. Warn, not Ok: painting a refusal in the
 * success colour tells the user the opposite of what happened, and it is the
 * only explanation they get -- so it holds for eight seconds rather than three.
 * Side effects: sets the flash fields the timer paints and counts down.
 */
bool MainComponent::arrangeGestureLive() const {
    return mIsDraggingRegion || mIsTrimmingLeft || mIsTrimmingRight || mIsDraggingFadeIn || mIsDraggingFadeOut
        || mIsDraggingRegionGain || mIsDraggingLoopHandle || mIsDraggingAutomationPoint || mIsRubberBandSelecting
        || mIsCreatingSection || mIsMovingSection || mIsResizingSectionStart || mIsResizingSectionEnd;
}

void MainComponent::revertDraggedRegionIn(ProjectState& song) const {
    // Wherever the drag has carried the region (even onto another track), take
    // it out and put the copy taken at mouse-down back on its original track.
    for (auto& track : song.tracks)
        std::erase_if(track.regions, [this](const Region& r) { return r.id == mDragRegionId; });
    if (auto* startTrack = findTrack(song, mDragStartTrackId)) startTrack->regions.push_back(mDragStartRegionState);
    std::string ignored; // a song that was valid at mouse-down stays valid; only the order matters here
    canonicalizeArrangementState(song, ignored);
}

void MainComponent::revertLiveGestureIn(ProjectState& song) const {
    if (mIsRubberBandSelecting) song.selection = mSelectionBeforeRubberBand;
    if (mIsDraggingAutomationPoint)
        if (auto* lanes = automationTargetFor(song, mDragTrackId).lanes)   // F68: a track or the master
            for (auto& lane : *lanes) for (auto& point : lane.points)
                if (point.id == mDragPointId) { point.beat = mDragPointStartBeat; point.value = mDragPointStartValue; }
    if (mIsDraggingRegion && mIsDraggingSelection) {
        for (const auto& [id, original] : mSelectionDragStarts)
            if (auto [track, region] = findRegion(song, id); region) region->startBeat = original;
        return;
    }
    const bool regionGesture = mIsDraggingRegion || mIsTrimmingLeft || mIsTrimmingRight || mIsDraggingFadeIn
        || mIsDraggingFadeOut || mIsDraggingRegionGain || mIsDraggingLoopHandle;
    if (regionGesture) revertDraggedRegionIn(song);
    // Section gestures only draw a preview; there is nothing in the song to undo.
}

void MainComponent::endArrangeGestureFlags() {
    mIsDraggingRegion = mIsTrimmingLeft = mIsTrimmingRight = mEdgeDragStretches = false;
    mAutoscrollArmed = false; // the gesture is over, so autoscroll is too
    mIsDraggingFadeIn = mIsDraggingFadeOut = mIsDraggingRegionGain = mIsDraggingLoopHandle = false;
    mIsDraggingAutomationPoint = mIsRubberBandSelecting = mIsDraggingSelection = false;
    mIsCreatingSection = mIsMovingSection = mIsResizingSectionStart = mIsResizingSectionEnd = false;
    mShowDragPreview = false;
    mSelectionDragStarts.clear();
}

void MainComponent::tickDragAutoscroll() {
    if (!mAutoscrollArmed) return;
    // A release clears the flags without passing through here, so check the
    // gesture itself: no gesture, no scrolling, ever.
    if (!(mIsDraggingRegion || mIsTrimmingLeft || mIsTrimmingRight || mIsRubberBandSelecting)) {
        mAutoscrollArmed = false;
        return;
    }
    const float step = autoscrollStepPixels(mLastDragPos.x, mTimelineTransform.timelineStartX, arrangeRightX());
    const float before = mTimelineTransform.scrollX;
    mTimelineTransform.scrollX = std::max(0.0f, before + step);
    if (mTimelineTransform.scrollX != before) replayDragAt(mLastDragPos);
}

void MainComponent::replayDragAt(juce::Point<float> pos) {
    // The view moved under a still pointer, so the beat under it changed: run the
    // same drag step again so the region keeps following the hand.
    if (mIsDraggingRegion) handleDragMovingRegion(pos, mLastDragCtrl);
    else if (mIsTrimmingLeft) handleDragTrimmingLeft(pos);
    else if (mIsTrimmingRight) handleDragTrimmingRight(pos);
    else if (mIsRubberBandSelecting) { mRubberBandCurrent = pos; updateRubberBandSelection(); }
    repaint();
}

bool MainComponent::cancelArrangeGesture() {
    if (!arrangeGestureLive()) return false;
    revertLiveGestureIn(mProject);
    endArrangeGestureFlags();
    mUndoStack.setDirty(); // the engine heard the preview; make it hear the original again
    repaint();
    return true;
}

/** F59: one lock toggle for the track menu, the region menu and the lane menu. */
void MainComponent::toggleTrackEditLock(const std::string& trackId) {
    if (auto* track = findTrack(mProject, trackId))
        executeCommandWithGUIFeedback(std::make_unique<SetTrackEditLockCommand>(trackId, !track->editLocked));
    syncTrackHeaders(); // the LOCKED label on the track tile follows at once
    repaint();
}

/** "Suggest Part (AI)", or "Suggest Part (AI) - no AI service offers this yet" when greyed. */
juce::String MainComponent::aiMenuLabel(const char* label, const std::string& capability) {
    return aiCapabilityRefusal(capability).empty() ? juce::String(label)
                                                   : juce::String(label) + " - no AI service offers this yet";
}

void MainComponent::flashWarning(const std::string& message) {
    mFlashMessage = message;
    mFlashMessageSeverity = MetalStatusBar::Severity::Warn;
    mFlashMessageTicks = 80;
}

static std::string findDefaultAudioTrack(const ProjectState& project, const std::string& activeTrackId) {
    for (const auto& t : project.tracks) {
        if (t.id == activeTrackId && t.type == TrackType::Audio) return t.id;
    }
    for (const auto& t : project.tracks) {
        if (t.type == TrackType::Audio) return t.id;
    }
    return "";
}

void MainComponent::gatherSvsOptions(std::vector<std::pair<std::string, std::string>>& midiOptions, std::vector<std::string>& audioTrackIds, juce::StringArray& audioItems) {
    // F32c s3: the same bar counter the ruler and the LCD use, so a region that
    // spans a signature change is named by the bars it is actually in.
    auto barOf = [this](double beat) {
        return mProject.timeSignatureMap.barAtBeat(
            beat, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator).bar;
    };
    for (const auto& track : mProject.tracks) {
        if (track.type == TrackType::Midi) {
            for (const auto& region : track.regions) {
                int sB = barOf(region.startBeat);
                int eB = barOf(region.startBeat + region.lengthBeats);
                midiOptions.push_back({track.name + ": " + region.name + " [Bar " + std::to_string(sB) + "-" + std::to_string(eB) + "]", region.id});
            }
        } else if (track.type == TrackType::Audio) {
            audioItems.add(track.name);
            audioTrackIds.push_back(track.id);
        }
    }
}

void MainComponent::startSvsGenerationExplicit(const std::string& trackId, double startBeat, double lengthBeats, int pitch, const std::string& sourceMidiTrackId, const std::string& sourceMidiRegionId) {
    auto [mt, mr] = findRegion(mProject, sourceMidiRegionId);
    if (!mt || !mr) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Error", "The source MIDI region has been modified or deleted.", "OK");
        return;
    }

    auto* client = GuestServiceClient::getActiveInstance();
    if (!client) return;

    if (client->hasActiveJob()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "SVS Engine Busy",
            "A vocal generation job is already running. Please wait for it to finish or cancel it first.",
            "OK"
        );
        return;
    }

    if (!client->isGuestAlive() || !client->isHandshakeCompleted()) {
        if (!client->startGuest()) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "SVS Error", "Failed to start SVS guest helper process.", "OK");
            return;
        }
        if (!client->waitForHandshake(3000)) {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "SVS Error", "Guest process started but handshake did not complete in time.", "OK");
            return;
        }
    }

    const auto context = makeProjectJobContext({ trackId, sourceMidiTrackId, sourceMidiRegionId });
    std::string jobId = client->submitJob(trackId, startBeat, lengthBeats, pitch, "",
        sourceMidiTrackId, sourceMidiRegionId, context);
    if (jobId.empty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "SVS Error", "Could not submit generation job.", "OK");
        return;
    }
    mProgressFraction = 0.0;
}

void MainComponent::askToGenerateVoiceFromRegion(const std::string& sourceMidiRegionId) {
    auto [midiTrack, midiRegion] = findRegion(mProject, sourceMidiRegionId);
    if (!midiTrack || !midiRegion) return;
    std::string audioTrackId = findDefaultAudioTrack(mProject, mActiveTrackId);
    if (audioTrackId.empty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "No Audio Track", "Create an audio track first.", "OK");
        return;
    }
    checkTruncationAndGenerate(audioTrackId, midiRegion->startBeat, midiRegion->lengthBeats, 69, midiTrack->id, sourceMidiRegionId);
}

void MainComponent::showToolbarGenerateDialog() {
    auto* client = GuestServiceClient::getActiveInstance();
    if (!client || (!client->isGuestAlive() && !client->startGuest())) return;
    std::vector<std::pair<std::string, std::string>> midiOptions;
    std::vector<std::string> audioTrackIds;
    juce::StringArray audioItems;
    gatherSvsOptions(midiOptions, audioTrackIds, audioItems);
    if (midiOptions.empty() || audioTrackIds.empty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Cannot Generate", midiOptions.empty() ? "No MIDI regions found." : "No Audio tracks found.", "OK");
        return;
    }
    auto* aw = new juce::AlertWindow("Generate Audio", "Specify parameters for synthesis:", juce::AlertWindow::QuestionIcon);
    juce::StringArray midiItems;
    for (const auto& opt : midiOptions) midiItems.add(opt.first);
    aw->addComboBox("midiRegion", midiItems, "Source MIDI Region");
    aw->addComboBox("audioTrack", audioItems, "Target Audio Track");
    double defStart = 0.0, defLen = 4.0;
    if (auto [t, r] = findRegion(mProject, midiOptions[0].second); r) {
        defStart = r->startBeat;
        defLen = r->lengthBeats;
    }
    aw->addTextEditor("startBeat", juce::String(defStart), "Start Beat");
    aw->addTextEditor("lengthBeats", juce::String(defLen), "Length in Beats");
    aw->addTextEditor("pitch", "69", "MIDI Pitch (e.g. 60=C4, 69=A4)");
    aw->addButton("Generate", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));

    auto* combo = aw->getComboBoxComponent("midiRegion");
    if (combo != nullptr) {
        combo->onChange = [this, aw, combo, midiOptions]() {
            int idx = combo->getSelectedItemIndex();
            if (idx >= 0 && idx < (int)midiOptions.size()) {
                if (auto [t, r] = findRegion(mProject, midiOptions[idx].second); r) {
                    if (auto* startEd = aw->getTextEditor("startBeat")) {
                        startEd->setText(juce::String(r->startBeat), false);
                    }
                    if (auto* lenEd = aw->getTextEditor("lengthBeats")) {
                        lenEd->setText(juce::String(r->lengthBeats), false);
                    }
                }
            }
        };
    }

    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, aw, midiOptions, audioTrackIds](int res) {
        if (res == 1) {
            int midiIdx = aw->getComboBoxComponent("midiRegion")->getSelectedItemIndex();
            int audioIdx = aw->getComboBoxComponent("audioTrack")->getSelectedItemIndex();
            double sb = aw->getTextEditorContents("startBeat").getDoubleValue();
            double lb = aw->getTextEditorContents("lengthBeats").getDoubleValue();
            int p = aw->getTextEditorContents("pitch").getIntValue();
            delete aw;
            std::string mId = (midiIdx >= 0 && midiIdx < (int)midiOptions.size()) ? midiOptions[midiIdx].second : "";
            std::string aId = (audioIdx >= 0 && audioIdx < (int)audioTrackIds.size()) ? audioTrackIds[audioIdx] : "";
            if (!mId.empty() && !aId.empty()) {
                if (auto [mt, mr] = findRegion(mProject, mId); mr) {
                    checkTruncationAndGenerate(aId, sb, lb, p, mt->id, mId);
                }
            }
        } else {
            delete aw;
        }
    }));
}

void MainComponent::onJobProgress(const std::string& jobId, float fraction, const std::string& stage)
{
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, fraction, stage]() {
        if (safeThis == nullptr) return;
        safeThis->mProgressFraction = static_cast<double>(fraction);
        if (safeThis->mProgressWindow != nullptr) {
            safeThis->mProgressWindow->setMessage(fraction < 0.0f
                ? "Stage: " + juce::String(stage)
                : "Stage: " + juce::String(stage) + " (" + juce::String(int(fraction * 100)) + "%)");
        }
    });
}

void MainComponent::onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats)
{
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, jobId, audioFile, trackId, startBeat, lengthBeats]() {
        if (safeThis == nullptr) return;
        if (safeThis->mProgressWindow != nullptr) {
            safeThis->mProgressWindow->exitModalState(1);
        }

        bool isRegen = false;
        std::string regenRegionId;
        std::string voice;
        std::string modelVer;
        std::string payloadJson;
        std::string sourceMidiTrackId;
        std::string sourceMidiRegionId;
        double requestBpm = safeThis->mProject.bpm;
        ProjectJobContext jobContext;
        if (auto* client = GuestServiceClient::getActiveInstance()) {
            for (const auto& job : client->getJobs()) {
                if (job.jobId == jobId) {
                    if (!job.regenerateRegionId.empty()) {
                        isRegen = true;
                        regenRegionId = job.regenerateRegionId;
                    }
                    voice = job.voice;
                    modelVer = job.modelVersion;
                    payloadJson = job.singingRequestPayload;
                    sourceMidiTrackId = job.sourceMidiTrackId;
                    sourceMidiRegionId = job.sourceMidiRegionId;
                    requestBpm = job.requestBpm;
                    jobContext.projectId = job.projectId;
                    jobContext.sessionGeneration = job.sessionGeneration;
                    jobContext.sourceRevision = job.sourceRevision;
                    jobContext.affectedIds = job.affectedIds;
                    jobContext.outputGeneration = job.outputGeneration;
                    break;
                }
            }
            // Generation zero is reserved for an MCP-owned request; its listener
            // performs the one project commit and this GUI only observes it.
            if (jobContext.sessionGeneration == 0) return;
            ProjectJobContext current = jobContext;
            current.projectId = safeThis->mProject.projectId;
            current.sessionGeneration = currentSongSession();
            current.sourceRevision = safeThis->mUndoStack.getVersion();
            std::string claimError;
            if (!client->claimJobImport(jobId, current, claimError)) {
                safeThis->mStatusBar.setStatus("Generated-audio result is stale and was not applied: " + claimError,
                                               MetalStatusBar::Severity::Warn);
                return;
            }
        }

        std::unique_ptr<DescriptiveCommand> cmd;
        if (isRegen) {
            auto [t, r] = findRegion(safeThis->mProject, regenRegionId);
            double fIn = r ? r->fadeInBeats : 0.0;
            double fOut = r ? r->fadeOutBeats : 0.0;
            cmd = std::make_unique<RegenerateVocalTakeCommand>(regenRegionId, audioFile, fIn, fOut, voice, modelVer, payloadJson, startBeat, lengthBeats);
        } else {
            cmd = std::make_unique<ImportAudioFileCommand>(trackId, audioFile, startBeat, "", requestBpm, "", true, voice, modelVer, payloadJson, sourceMidiTrackId, sourceMidiRegionId, lengthBeats);
        }

        if (!safeThis->executeCommandWithGUIFeedback(std::move(cmd))) {
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon,
                isRegen ? "Regeneration Failed" : "Import Failed",
                "Could not process generated audio file: " + juce::String(safeThis->mUndoStack.getLastErrorMsg()),
                "OK"
            );
        }
    });
}

void MainComponent::onJobFailed(const std::string& jobId, const std::string& reason)
{
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, jobId, reason]() {
        if (safeThis == nullptr) return;
        if (safeThis->mProgressWindow != nullptr) {
            safeThis->mProgressWindow->exitModalState(2);
        }

        // Suppress failure alert modal if job was cancelled intentionally
        if (reason == "cancelled" || reason.find("cancel") != std::string::npos || reason.find("Cancel") != std::string::npos) {
            return;
        }

        // R36 (0.1.3 retest N2): an AI started this, and the AI reads the failure from get_job.
        // The musician gets a line in the status bar, not a pop-up to clear from their work.
        auto* client = GuestServiceClient::getActiveInstance();
        if (client != nullptr && client->isAgentJob(jobId)) {
            safeThis->flashWarning("An AI's job did not finish: " + reason);
            return;
        }

        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "The AI Job Did Not Finish",
            juce::String(formatJobFailure(jobId, reason, "")),
            "OK"
        );
    });
}

void MainComponent::onJobCancelled(const std::string& jobId)
{
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr) return;
        if (safeThis->mProgressWindow != nullptr) {
            safeThis->mProgressWindow->exitModalState(0);
        }
    });
}

void MainComponent::onGuestStatusChanged(bool isAlive)
{
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, isAlive]() {
        if (safeThis == nullptr) return;
        if (isAlive) {
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                auto voices = client->getAvailableVoices();
                safeThis->mVoiceCombo.clear(juce::dontSendNotification);
                if (!voices.empty()) {
                    int idx = 1;
                    for (const auto& voice : voices) {
                        safeThis->mVoiceCombo.addItem(juce::String(voice), idx++);
                    }
                    safeThis->mVoiceCombo.setSelectedId(1, juce::dontSendNotification);
                } else {
                    safeThis->mVoiceCombo.addItem("Start voice service", 1);
                    safeThis->mVoiceCombo.setTextWhenNothingSelected("Start voice service");
                }
            }
        } else {
            safeThis->mVoiceCombo.clear(juce::dontSendNotification);
            safeThis->mVoiceCombo.addItem("Start voice service", 1);
            safeThis->mVoiceCombo.setTextWhenNothingSelected("Start voice service");
            if (safeThis->mProgressWindow != nullptr) {
                safeThis->mProgressWindow->exitModalState(3);

                juce::AlertWindow::showMessageBoxAsync(
                    juce::AlertWindow::WarningIcon,
                    "SVS Connection Lost",
                    "The guest helper process has terminated unexpectedly.",
                    "OK"
                );
            }
        }
    });
}

void MainComponent::auditionVoice(const std::string& voiceId) {
    if (voiceId.empty()) return;

    juce::File cacheDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_voice_auditions");
    if (!cacheDir.exists()) cacheDir.createDirectory();

    juce::File auditionFile = cacheDir.getChildFile(voiceId + "_audition.wav");
    
    if (auditionFile.existsAsFile() && auditionFile.getSize() > 100) {
        if (mLoopBrowserPanel) {
            mLoopBrowserPanel->previewLoop(auditionFile, PreviewKind::Voice);
        }
        return;
    }

    juce::Component::SafePointer<MainComponent> safeThis(this);
    JobQueue::getSharedJobQueue().enqueue(
        "svs_audition",
        "Audition Voice: " + voiceId,
        2,
        [voiceId, auditionFile](std::function<bool()> isCancelled, std::function<void(float)> updateProgress, std::string& outErr, std::string& outRef) -> bool {
            if (isCancelled && isCancelled()) return false;
            auto* client = MusiqueBox::GuestServiceClient::getActiveInstance();
            if (client && (client->isGuestAlive() || client->startGuest())) {
                std::string jobId = client->submitJob("audition_trk", 0.0, 4.0, 60, voiceId);
                if (!jobId.empty()) {
                    auto start = std::chrono::steady_clock::now();
                    while (std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
                        if (isCancelled && isCancelled()) return false;
                        if (auditionFile.existsAsFile() && auditionFile.getSize() > 100) {
                            outRef = auditionFile.getFullPathName().toStdString();
                            return true;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    }
                }
            }

            juce::WavAudioFormat wavFormat;
            auditionFile.deleteFile();
            std::unique_ptr<juce::FileOutputStream> outStream(auditionFile.createOutputStream());
            if (outStream) {
                std::unique_ptr<juce::AudioFormatWriter> writer(wavFormat.createWriterFor(outStream.release(), 44100.0, 1, 16, {}, 0));
                if (writer) {
                    juce::AudioBuffer<float> buf(1, 44100 * 2);
                    buf.clear();
                    float* p = buf.getWritePointer(0);
                    for (int i = 0; i < buf.getNumSamples(); ++i) {
                        float t = static_cast<float>(i) / 44100.0f;
                        float freq = (t < 0.5f) ? 261.63f : (t < 1.0f) ? 329.63f : (t < 1.5f) ? 392.0f : 523.25f;
                        p[i] = 0.3f * std::sin(2.0f * juce::MathConstants<float>::pi * freq * t) * (1.0f - (t / 2.0f));
                    }
                    writer->writeFromAudioSampleBuffer(buf, 0, buf.getNumSamples());
                }
            }
            outRef = auditionFile.getFullPathName().toStdString();
            return true;
        },
        [safeThis, auditionFile](const Job& job) {
            if (job.status == JobStatus::Done && safeThis != nullptr && safeThis->mLoopBrowserPanel) {
                juce::MessageManager::callAsync([safeThis, auditionFile]() {
                    if (safeThis != nullptr && safeThis->mLoopBrowserPanel) {
                        safeThis->mLoopBrowserPanel->previewLoop(auditionFile, PreviewKind::Voice);
                    }
                });
            }
        }
    );
}

void MainComponent::showTuneTakeDialog(const std::string& regionId) {
    auto [track, region] = findRegion(mProject, regionId);
    if (!region) return;

    juce::String tuningName = juce::String(mProject.projectTuning.empty() ? "equal_temperament" : mProject.projectTuning);
    
    // Say which recording the tune starts from: since 2026-10-06 it is always the
    // original, so a second Apply at another strength is a fresh try (Sowily's choice).
    const std::string fromId = originalTakeOf(*region, region->activeTakeId);
    juce::String fromLabel = juce::String(fromId);
    for (const auto& t : region->takes) if (t.takeId == fromId && !t.label.empty()) fromLabel = juce::String(t.label);
    auto* aw = new juce::AlertWindow("Tune Take (True Pitch)",
        "Starts from your original recording: " + fromLabel + "\nTarget Tuning: " + tuningName
        + "\nEnter correction strength % (0 - 100):", juce::AlertWindow::InfoIcon);
    aw->addTextEditor("strength", "80", "Strength %");
    aw->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey, 0, 0));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));

    juce::Component::SafePointer<MainComponent> safeThis(this);
    aw->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, aw, rId = regionId](int res) {
        if (res == 1 && safeThis != nullptr) {
            float strength = static_cast<float>(std::atof(aw->getTextEditorContents("strength").toStdString().c_str()));
            strength = std::clamp(strength, 0.0f, 100.0f);
            auto [t, r] = findRegion(safeThis->mProject, rId);
            std::string takeId = r ? r->activeTakeId : "";
            // "Tune Take..."
            // F59 s3: a refusal (say the region was deleted meanwhile) is said, not swallowed.
            safeThis->executeCommandWithGUIFeedback(std::make_unique<TuneTakeCommand>(rId, takeId, strength));
            safeThis->repaint();
        }
        // The window must go whichever button was pressed. It used to stay on
        // screen after Apply -- no longer modal, so its buttons did nothing and
        // it looked as if the tune had not happened (Sowily, 2026-10-06). Every
        // sibling dialog in this file deletes itself the same way.
        delete aw;
    }));
}

/**
 * The templates Tocco promises to ship, by file name.
 *
 * These names used to BE the dialog's row array, which is why "Cinematic" could
 * be offered with no file behind it. They are kept for the opposite job: the
 * rows are discovered from the folder now, so a promised template that is not
 * installed would simply not appear and nobody would know. R18 promised
 * "File > New > Songwriter" to a person; if it is gone, the dialog has to say so
 * rather than quietly shorten its list. (Rule 27-A: the door is named here,
 * where the manifest says it lives.)
 */
static std::vector<std::string> promisedTemplateIds() {
    return {"Acoustic Song", "Band Arrangement", "Beat Maker", "Demo Song",
            "Electronic Groove", "Empty Project", "Songwriter", "Vocal Take"};
}

void MainComponent::showTemplatePickerDialog(std::function<void(const std::string&)> onTemplateChosen) {
    auto* dialog = new TemplatePickerComponent(mLoopBrowserPanel.get(),
                                               promisedTemplateIds(), onTemplateChosen);
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(dialog);
    options.dialogTitle = "Choose Project Template";
    options.dialogBackgroundColour = juce::Colour(0xff12131c);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.launchAsync();
}

void MainComponent::performAutosave() {
    if (!mUndoStack.hasUnsavedChanges()) return;
    if (mProject.projectFilePath.empty()) return;

    juce::File autoSaveFile(mProject.projectFilePath + ".tocco.autosave");

    // F59 s1: autosave runs on a timer and may fire mid-drag. Save a copy with
    // the drag put back, never the uncommitted preview -- and do not interrupt
    // the hand that is still dragging.
    ProjectState committed = mProject;
    if (arrangeGestureLive()) revertLiveGestureIn(committed);
    std::string projectJson = serializeProject(
        committed,
        mEngine.getPlayheadBeats(),
        mEngine.isPlaying(),
        mEngine.isRecording(),
        mEngine.getManualLatencyOffsetMs(),
        mEngine.getInputLatency(),
        mEngine.getOutputLatency(),
        mActiveTrackId,
        mActiveRegionId
    );

    juce::File tempFile = autoSaveFile.withFileExtension("tmp");
    if (tempFile.replaceWithText(projectJson)) {
        tempFile.moveFileTo(autoSaveFile);
    }
}

void MainComponent::checkForCrashRecovery() {
    juce::File autoSaveFile;
    if (!mCurrentProjectPath.empty()) {
        autoSaveFile = juce::File(mCurrentProjectPath + ".tocco.autosave");
    } else {
        juce::File appData = toccoApplicationDataDirectory();
        autoSaveFile = appData.getChildFile("unsaved.tocco.autosave");
    }

    if (!autoSaveFile.existsAsFile()) return;

    if (!mCurrentProjectPath.empty()) {
        juce::File origFile(mCurrentProjectPath);
        if (origFile.existsAsFile() && autoSaveFile.getLastModificationTime() <= origFile.getLastModificationTime()) {
            autoSaveFile.deleteFile();
            return;
        }
    }

    juce::String timeStr = autoSaveFile.getLastModificationTime().toString(true, true);
    juce::String msg = "Tocco closed unexpectedly. Would you like to recover your unsaved work from " + timeStr + "?";

    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::QuestionIcon)
            .withTitle("Crash Recovery")
            .withMessage(msg)
            .withButton("Recover")
            .withButton("Discard")
            .withButton("Ask me later"),
        [this, autoSaveFile](int result) mutable {
            if (result == 1) { // Recover
                if (loadProjectFromFile(autoSaveFile)) {
                    autoSaveFile.deleteFile();
                    mUndoStack.setHasUnsavedChanges(true);
                } else {
                    showCopyableErrorAlert("Recovery Failed", "Could not recover from autosave. The autosave file was preserved at:\n" + autoSaveFile.getFullPathName());
                }
            } else if (result == 2) { // Discard
                autoSaveFile.deleteFile();
            }
            // result == 3 or 0: "Ask me later" / dismiss — leave autosave file intact
        }
    );
}

namespace {
/** Every close route dismisses the owned import alert before restoring song focus. */
class ImportErrorAlert final : public juce::AlertWindow {
public:
    using juce::AlertWindow::AlertWindow;
    std::function<void()> dismiss;
    void userTriedToCloseWindow() override { if (dismiss) dismiss(); }
};
}

// An import refusal belongs to this window, including while asynchronously queued.
void MainComponent::showImportError(const juce::String& message) {
    juce::Component::SafePointer<MainComponent> owner(this);
    juce::MessageManager::callAsync([owner, message] {
        if (owner != nullptr) owner->openImportError(message);
    });
}

/** Creates a non-blocking owned alert; dismissal and focus handoff are one UI action. */
void MainComponent::openImportError(const juce::String& message) {
    auto alert = std::make_unique<ImportErrorAlert>("Import Failed",
        message + "\n\nCheck the source file, or try a local WAV or MIDI file.",
        juce::MessageBoxIconType::WarningIcon, this);
    alert->setLookAndFeel(&getLookAndFeel());
    alert->addButton("OK", 1, juce::KeyPress(juce::KeyPress::returnKey), juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> owner(this);
    juce::Component::SafePointer<juce::AlertWindow> window(alert.get());
    alert->dismiss = [owner, window] {
        if (window == nullptr) return;
        // Do not leave a hidden-but-focused modal peer waiting for a later callback.
        window->setVisible(false);
        window->exitModalState(1);
        if (owner != nullptr && owner->isShowing()) owner->grabKeyboardFocus();
    };
    alert->getButton(0)->onClick = alert->dismiss;
    mImportErrorAlert = std::move(alert);
    mImportErrorAlert->enterModalState(true, nullptr, false);
}

void MainComponent::showCopyableErrorAlert(const juce::String& title, const juce::String& message) {
    try {
        juce::File appData = AudioEngine::getAppDataDirectory();
        appData.createDirectory();
        juce::File logFile = appData.getChildFile("gui_errors.log");
        juce::String timestamp = juce::Time::getCurrentTime().toString(true, true);
        logFile.appendText("[" + timestamp + "] [" + title + "] " + message + "\n");
    } catch (const std::exception&) {
        // Deliberately tolerated and deliberately silent: this IS the error reporter.
        // If the error log cannot be written there is nowhere left to report to, and a
        // second failure here would replace the message the user still needs to see.
    }

    juce::AlertWindow::showAsync(
        juce::MessageBoxOptions()
            .withIconType(juce::MessageBoxIconType::WarningIcon)
            .withTitle(title)
            .withMessage(message + "\n\n(Tip: Click 'Copy Error' to copy this error message to your clipboard.)")
            .withButton("OK")
            .withButton("Copy Error"),
        [message](int result) {
            if (result == 2) {
                juce::SystemClipboard::copyTextToClipboard(message);
            }
        }
    );
}

// "Relink Missing Audio..." -- R22 s2 rule 4. Reachable from the File menu,
// beside "Check Project Audio...", which is the item that tells you a file is
// missing; being told without being able to repair it is the worse of the two.
void MainComponent::relinkMissingAudio() {
    auto missing = collectUnresolvedAssets(mProject);
    if (missing.empty()) {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon, "Relink Missing Audio",
            "Nothing to relink: every audio file this project uses was found.", "OK");
        return;
    }

    mFileChooser = std::make_unique<juce::FileChooser>(
        "Where is the missing audio? Choose the file, or the folder it moved to...",
        exportDialogStartFolder()
    );
    mFileChooser->launchAsync(
        juce::FileBrowserComponent::openMode
        | juce::FileBrowserComponent::canSelectFiles
        | juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            juce::File chosen = fc.getResult();
            if (chosen.getFullPathName().isEmpty()) return;
            if (!mUndoStack.executeCommand(
                    std::make_unique<RelinkAssetCommand>(chosen.getFullPathName().toStdString()),
                    mProject)) {
                showCopyableErrorAlert("Could Not Relink", juce::String(mUndoStack.getLastErrorMsg()));
                return;
            }
            std::string syncError;
            syncEngineTracks(mProject, mEngine, &syncError);
            mWaveformCache.clear();
            repaint();
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::InfoIcon, "Relink Missing Audio",
                juce::String(mUndoStack.getLastResultMessage()), "OK");
        }
    );
}

void MainComponent::triggerAddBusTrackCommand() {
    mUndoStack.executeCommand(std::make_unique<AddBusTrackCommand>(mEngine, "Bus Track"), mProject);
}

// "Check Project Audio"
void MainComponent::checkProjectAudio() {
    auto cmd = std::make_unique<AuditProjectAssetsCommand>();
    cmd->execute(mProject);
    const auto& res = cmd->getResult();

    juce::String msg = "Scanned " + juce::String(res.totalAssetsScanned) + " audio asset(s):\n" +
                       juce::String(res.validAssetsCount) + " valid, " +
                       juce::String(res.invalidAssetsCount) + " invalid/contradicted.\n\n";
    for (const auto& item : res.items) {
        msg += "[" + juce::String(item.trackName) + " / " + juce::String(item.regionName) + "] ";
        msg += juce::File(item.fileReference).getFileName() + ": ";
        // R23 s3 rule 3: a file that was never opened says so. It used to print
        // the default-initialised struct here, which looked exactly like a
        // measurement.
        if (!item.measured) {
            msg += "NOT MEASURED - " + juce::String(item.contradictionReason) + "\n";
        } else if (item.valid) {
            msg += "Valid (peak " + juce::String(item.measurements.peakDbFS, 1) + " dBFS, RMS " +
                   juce::String(item.measurements.rmsDbFS, 1) + " dBFS, pitch " +
                   juce::String(item.measurements.tonalCentre) + ")\n";
        } else {
            msg += "CONTRADICTION - " + juce::String(item.contradictionReason) + "\n";
        }
    }
    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon, "Project Audio Audit", msg, "OK");
}

// R20 s3. What was here was one function that dispatched on a std::string
// action name, called by nobody. Six string comparisons is six chances for a
// typo to become a silently dead door, which is the failure this whole sitting
// is about; each door is now its own named method, called directly by its own
// menu callback.
//
// Finish and Archive both ask for a folder first. The old code published with
// an empty destinationFolder and archived to the relative path "export", so
// even reachable they would not have put a file anywhere Sowily could find.

void MainComponent::triggerPublishSongCommand() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Choose where to put the finished song...",
        exportDialogStartFolder()
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            juce::File dir = fc.getResult();
            if (dir.getFullPathName().isEmpty()) return;
            showPublishRangeDialog(dir);
        });
}

void MainComponent::showPublishRangeDialog(const juce::File& destination) {
    const double songEnd = getLastRegionEnd(mProject);
    auto* dialog = new juce::AlertWindow("Finish Song",
        "Choose which song and range to export. The default is the whole song as it is now.", juce::AlertWindow::QuestionIcon);
    juce::StringArray sources{"Song as it is now"};
    std::vector<std::string> sourceIds{""};
    for (const auto& version : listVersions(versionStoreFolder(mProject)).versions) {
        sources.add(juce::String(version.label + " (" + version.id + ")"));
        sourceIds.push_back(version.id);
    }
    dialog->addComboBox("source", sources, "Source:");
    dialog->addComboBox("range", {"Whole song", "Selected regions", "Cycle", "Custom beat range"}, "Range:");
    dialog->addTextEditor("start", "0", "Start beat:");
    dialog->addTextEditor("end", juce::String(songEnd, 3), "End beat:");
    dialog->addComboBox("format", {"WAV 24-bit", "MP3 256 kbps", "AIFF 24-bit"}, "Format:");
    dialog->addComboBox("tail", {"No tail", "Fixed tail", "Auto tail"}, "Tail:");
    dialog->addTextEditor("tail_seconds", "1.0", "Tail seconds (auto maximum):");
    dialog->addComboBox("stems", {"Master only", "Master and pre-master stems"}, "Deliver:");
    for (const char* name : {"source", "range", "format", "tail", "stems"})
        dialog->getComboBoxComponent(name)->setSelectedItemIndex(0);
    dialog->addButton("Finish", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog, destination, sourceIds](int result) {
        if (result != 1) return;
        PublishParams params;
        params.destinationFolder = destination.getFullPathName().toStdString();
        params.bitDepth = 24;
        params.startBeat = dialog->getTextEditorContents("start").getDoubleValue();
        params.endBeat = dialog->getTextEditorContents("end").getDoubleValue();
        const int sourceIndex = dialog->getComboBoxComponent("source")->getSelectedItemIndex();
        if (sourceIndex >= 0 && sourceIndex < static_cast<int>(sourceIds.size()))
            params.sourceVersionId = sourceIds[static_cast<size_t>(sourceIndex)];
        const int range = dialog->getComboBoxComponent("range")->getSelectedItemIndex();
        if (range == 0) { params.startBeat = 0.0; params.endBeat = 0.0; }
        if (range == 2) { params.startBeat = mProject.loopStart; params.endBeat = mProject.loopEnd; }
        if (range == 1) {
            params.startBeat = std::numeric_limits<double>::max(); params.endBeat = 0.0;
            for (const auto& track : mProject.tracks) for (const auto& region : track.regions)
                if (std::find(mProject.selection.selectedRegionIds.begin(), mProject.selection.selectedRegionIds.end(), region.id)
                    != mProject.selection.selectedRegionIds.end()) {
                    params.startBeat = std::min(params.startBeat, region.startBeat);
                    params.endBeat = std::max(params.endBeat, region.startBeat + region.lengthBeats);
                }
        }
        if ((range == 1 || range == 2) && (params.endBeat <= params.startBeat || (range == 2 && !mProject.loopActive))) {
            mStatusBar.setStatus("Select a region or set a cycle before finishing that range.", MetalStatusBar::Severity::Warn);
            return;
        }
        // F72: each choice states its exact quality, and the job writes exactly that.
        const int format = dialog->getComboBoxComponent("format")->getSelectedItemIndex();
        params.format = format == 1 ? "mp3" : format == 2 ? "aiff" : "wav";
        params.bitrateKbps = 256;
        const int tail = dialog->getComboBoxComponent("tail")->getSelectedItemIndex();
        params.tailMode = tail == 1 ? "fixed" : (tail == 2 ? "auto" : "none");
        params.tailSeconds = dialog->getTextEditorContents("tail_seconds").getDoubleValue();
        params.exportStems = dialog->getComboBoxComponent("stems")->getSelectedItemIndex() == 1;
        juce::Component::SafePointer<MainComponent> safeThis(this);
        // Filled on the worker, read on the message thread after the job is done (a shared_ptr,
        // not a SafePointer: the worker must not touch a Component -- JobQueue.h).
        auto delivered = std::make_shared<PublishResult>();
        JobQueue::getSharedJobQueue().enqueue("publish_song", "Finish Song", 5,
            [params, snapshot = mProject, delivered](std::function<bool()> isCancelled,
                                          std::function<void(float)> onProgress,
                                          std::string& outError, std::string&) mutable {
                params.isCancelled = std::move(isCancelled);
                params.onProgress = std::move(onProgress);
                PublishSongCommand command(params);
                const bool ok = command.execute(snapshot);
                if (!ok) outError = command.getErrorMessage();
                else *delivered = command.getLastResult();
                return ok;
            },
            [safeThis, destination, delivered](const Job& job) {
                const bool ok = job.status == JobStatus::Done;
                const std::string error = job.error;
                juce::MessageManager::callAsync([safeThis, destination, ok, error, delivered]() {
                    if (safeThis == nullptr) return;
                    safeThis->mStatusBar.setStatus(
                        ok ? "Finished song written to " + destination.getFullPathName()
                           : "Could not finish the song: " + juce::String(error),
                        ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Error);
                    if (ok) safeThis->showFinishedSongWindow(delivered->exportedAudioPath, delivered->deliveredFiles, delivered->dependencies);
                });
            });
        mStatusBar.setStatus("Finishing song in Jobs. You can keep working.", MetalStatusBar::Severity::Ok);
    }), true);
}

void MainComponent::triggerArchiveProjectCommand() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Choose where to put the project archive...",
        exportDialogStartFolder()
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories,
        [this](const juce::FileChooser& fc) {
            juce::File dir = fc.getResult();
            if (dir.getFullPathName().isEmpty()) return;

            // F72: a name that is free in that folder ("Song Archive", then "Song Archive 2"...),
            // because the archive is never merged into an older one.
            const auto title = mProject.projectFilePath.empty() ? juce::String("Untitled")
                : juce::File(mProject.projectFilePath).getFileNameWithoutExtension();
            juce::String name = title + " Archive";
            for (int n = 2; dir.getChildFile(name).exists() && n < 1000; ++n) name = title + " Archive " + juce::String(n);
            startArchiveTo(dir, name.toStdString());
        });
}

std::string MainComponent::startArchiveTo(const juce::File& parent, const std::string& name) {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    mStatusBar.setStatus("Archiving the song in Jobs. You can keep working.", MetalStatusBar::Severity::Ok);
    return JobQueue::getSharedJobQueue().enqueue("archive_project", "Archive Project", 5,
        [song = mProject, parent, name](std::function<bool()> cancelled, std::function<void(float)>, std::string& error, std::string& result) mutable {
            ArchiveProjectCommand command(parent.getFullPathName().toStdString(), name); // the agent's command too
            command.execute(song, cancelled);
            const auto archived = command.getLastResult();
            if (!archived.success) error = archived.errorMessage;
            else result = archived.contentsPath;
            return archived.success;
        },
        [safeThis](const Job& job) {
            juce::MessageManager::callAsync([safeThis, ok = job.status == JobStatus::Done, error = job.error, contents = job.resultRef]() {
                if (safeThis == nullptr) return;
                safeThis->mStatusBar.setStatus(ok ? "Archived. What it holds is listed in " + juce::String(contents)
                                                  : "Could not archive the song: " + juce::String(error),
                                               ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Error);
                if (ok) juce::File(contents).getParentDirectory().revealToUser();
            });
        });
}

/** Hearing H3: opens the What I Heard sheet. Saving goes through the same command an AI's tools use, after
 *  checking an added point's moment against its recording (the command itself never reads files). */
void MainComponent::showWhatIHeardWindow() {
    juce::Component::SafePointer<MainComponent> safe(this);
    HeardSheetWindowSetup setup;
    setup.current = [safe]() {
        std::pair<std::vector<HeardPoint>, std::vector<HeardRecording>> now;
        if (!safe) return now;
        now.first = safe->mProject.heardSheet;
        for (const auto& track : safe->mProject.tracks)
            for (const auto& region : track.regions)
                if (region.type == RegionType::Audio)
                    now.second.push_back({region.id, "\"" + track.name + "\" (" + region.id + ")"});
        return now;
    };
    setup.save = [safe](std::vector<NewHeardPoint> adds, std::vector<HeardChange> changes) -> std::string {
        if (!safe) return "Tocco's window is closing.";
        for (const auto& add : adds)
            if (const auto why = heardMomentProblem(safe->mProject, add.regionId, add.atSeconds); !why.empty()) return why;
        if (!safe->mUndoStack.executeCommand(std::make_unique<EditHeardSheetCommand>(SheetDoor::Person, std::move(adds),
                                                                                     std::move(changes)), safe->mProject))
            return safe->mUndoStack.getLastErrorMsg();
        return "";
    };
    showHeardSheetWindow(std::move(setup));
}

void MainComponent::showSongNotesWindow() {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    auto save = [safeThis](const std::string& text) -> std::string {
        if (safeThis == nullptr) return "The song window has closed.";
        if (safeThis->mProject.songNotes == text) return {};
        if (safeThis->mUndoStack.executeCommand(std::make_unique<SetSongNotesCommand>(text), safeThis->mProject)) return {};
        return safeThis->mUndoStack.getLastErrorMsg();
    };
    auto exportText = [safeThis](const std::string& text) { if (safeThis != nullptr) safeThis->exportSongNotesText(text); };
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(new SongNotesPanel(mProject.songNotes, save, exportText));
    options.dialogTitle = "Song Notes";
    options.dialogBackgroundColour = juce::Colour(0xff12131c);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::exportSongNotesText(const std::string& text) {
    juce::Component::SafePointer<MainComponent> safeThis(this);
    mFileChooser = std::make_unique<juce::FileChooser>("Choose a folder for NOTES.txt", exportDialogStartFolder());
    mFileChooser->launchAsync(juce::FileBrowserComponent::canSelectDirectories, [safeThis, text](const juce::FileChooser& fc) {
        if (safeThis == nullptr || fc.getResult() == juce::File()) return;
        const auto file = fc.getResult().getChildFile(kSongNotesFileName);
        std::string error;
        const bool ok = writeSongNotesFile(file, text, error);
        safeThis->mStatusBar.setStatus(ok ? "Song notes written to " + file.getFullPathName() : juce::String(error),
                                       ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Error);
    });
}

void MainComponent::showFinishedSongWindow(const std::string& audioPath, const std::vector<std::string>& files,
                                           const std::vector<std::string>& reliesOn) {
    juce::String text = "These files are in the folder you chose. Nothing was uploaded, emailed or published.\n\n";
    for (const auto& file : files) text << "  " << juce::File(file).getFileName() << "\n";
    text << "\nSONG_CARD.md says what the song is made of and whose each sound is.";
    if (!reliesOn.empty()) {
        text << "\n\nThe song also relies on (not included):\n";
        for (const auto& line : reliesOn) text << "  " << line << "\n";
    }
    const juce::File audio(audioPath);
    juce::AlertWindow::showAsync(juce::MessageBoxOptions()
        .withIconType(juce::MessageBoxIconType::InfoIcon)
        .withTitle("Song finished")
        .withMessage(text)
        .withButton("Show in folder")
        .withButton("Close"),
        [audio](int answer) { if (answer == 1) audio.revealToUser(); }); // only when the person asks
}

void MainComponent::triggerAcceptVariationCommand() {
    // Same no-argument command the agent's accept_variation runs, so whichever
    // surface generated the variation, either surface can keep it.
    bool ok = mUndoStack.executeCommand(std::make_unique<AcceptVariationCommand>(), mProject);
    if (ok) {
        mVariationAuditionActive = false;
        mEngine.syncProjectGlobalState(mProject);
        syncEngineTracks(mProject, mEngine);
        syncEngineMidiNotes(mProject, mEngine);
        LastVariation::clear();
    }
    mStatusBar.setStatus(
        ok ? "Variation kept. Ctrl+Z puts the old arrangement back."
           : juce::String(mUndoStack.getLastErrorMsg()),
        ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
}

// ---------------------------------------------------------------------------
// F49 stage 1: named versions. Every action below runs a command from
// VersionCommands.h -- the same class the agent's tool runs -- and says what
// happened in the status bar AND in the Versions window when it is open, so a
// person who pressed a button is never left wondering whether it did anything.
// ---------------------------------------------------------------------------

void MainComponent::sayAboutVersions(const std::string& sentence, bool ok) {
    mStatusBar.setStatus(juce::String::fromUTF8(sentence.c_str()),
                         ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
    if (mVersionsPanel.getComponent() == nullptr) return;
    // Later, not now: this is often reached from inside a row's own button click, and
    // refresh() rebuilds the rows -- destroying that button while its click is running.
    juce::MessageManager::callAsync([panelRef = mVersionsPanel, sentence] {
        if (auto* panel = dynamic_cast<VersionsPanel*>(panelRef.getComponent())) {
            panel->refresh();
            panel->say(sentence);
        }
    });
}

void MainComponent::showSaveNamedVersionDialog() {
    if (mProject.projectFilePath.empty()) {
        sayAboutVersions(versionsNeedSavedSongSentence(), false);
        return;
    }
    auto* dialog = new juce::AlertWindow("Save Named Version",
        "Keep the song exactly as it is now, under a name you will recognise later. "
        "It stays until you delete it, however many changes you make after.", juce::AlertWindow::NoIcon);
    dialog->addTextEditor("label", "", "Name (for example: Vocal I like):");
    dialog->addTextEditor("note", "", "Note (optional):");
    dialog->addButton("Save Version", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog](int result) {
        if (result != 1) return;
        startSaveNamedVersion(dialog->getTextEditorContents("label").toStdString(),
                              dialog->getTextEditorContents("note").toStdString());
    }), true);
}

void MainComponent::startSaveNamedVersion(const std::string& label, const std::string& note) {
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* self = this;  // dereferenced only after `alive` is locked, on the message thread
    SaveNamedVersionCommand command(label, note,
        [alive, self](const Job& job, std::shared_ptr<const VersionWriteResult> written) {
            if (!alive.lock()) return;
            if (job.status == JobStatus::Done && written && written->ok)
                self->sayAboutVersions("Saved version " + describeVersion(written->version) + ".", true);
            else
                self->sayAboutVersions("The version was not saved: " + (job.error.empty() ? jobStatusToString(job.status) : job.error), false);
        });
    const bool started = command.execute(mProject);
    sayAboutVersions(started ? command.getResultMessage() : command.getErrorMessage(), started);
}

void MainComponent::showVersionsWindow() {
    if (auto* open = mVersionsPanel.getComponent()) {
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->toFront(true);
        return;
    }
    VersionsPanel::Actions actions;
    actions.saveNew = [this] { showSaveNamedVersionDialog(); };
    actions.listenNow = [this] { startListenToVersionSide(kCurrentSongSide); };
    actions.listen = [this](const ProjectVersion& v) { startListenToVersionSide(v.id); };
    actions.compare = [this](const ProjectVersion& v) { startCompareVersion(v.id); };
    actions.restore = [this](const ProjectVersion& v) { reviewRestoreVersion(v.id); };
    actions.rename = [this](const ProjectVersion& v) { showRenameVersionDialog(v.id, v.label, v.note); };
    actions.remove = [this](const ProjectVersion& v) { confirmDeleteVersion(v.id, v.label); };
    auto* panel = new VersionsPanel(versionStoreFolder(mProject), std::move(actions), &mEngine.previews());
    mVersionsPanel = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Versions";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::promptCollaborationContext() {
    auto prompt = std::make_unique<juce::AlertWindow>(
        "Discuss this selection", "What concerns you about the selected part?",
        juce::AlertWindow::QuestionIcon);
    prompt->addTextEditor("concern", "", "Your concern:");
    prompt->addButton("Copy context", 1);
    prompt->addButton("Cancel", 0);
    auto* editor = prompt.get();
    prompt->enterModalState(true, juce::ModalCallbackFunction::create(
        [this, editor](int choice) {
            if (choice != 1) return;
            juce::var args(new juce::DynamicObject());
            args.getDynamicObject()->setProperty("concern", editor->getTextEditorContents("concern"));
            const auto context = makeFocusedMusicalContext(mProject, mUndoStack, args);
            if (context) {
                juce::SystemClipboard::copyTextToClipboard(juce::JSON::toString(context.data, true));
                mFlashMessage = "Selected context copied. Share it with your connected intelligence.";
            } else mFlashMessage = context.error;
            mFlashMessageSeverity = context ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn;
            mFlashMessageTicks = 120;
            repaint();
        }), true);
    prompt.release();
}

void MainComponent::showCollaborationWindow() {
    if (auto* open = mCollaborationPanel.getComponent()) {
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->toFront(true);
        return;
    }
    auto* panel = new CollaborationPanel(mProject, mUndoStack, getJobQueue(),
        &mEngine.previews(), [this] {
            std::string error;
            if (!syncEngineTracks(mProject, mEngine, &error))
                mStatusBar.setStatus("Kept, but audio refresh failed: " + juce::String(error),
                    MetalStatusBar::Severity::Warn);
            repaint();
        });
    panel->setSize(620, 660);   // F75: room for the question and answer rows below Keep/Reject/Defer
    mCollaborationPanel = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Review Musical Options";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::showExploreWindow() {
    if (auto* open = mExplorePanel.getComponent()) {
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->toFront(true);
        return;
    }
    juce::Component::SafePointer<MainComponent> self(this);
    auto* panel = new ExploreOptionsPanel(mProject, [self](const std::string&) {
        // The option is now an ordinary proposal: the Review window owns hearing, Keep and Reject.
        if (self == nullptr) return;
        self->mUndoStack.setDirty(); self->mUndoStack.setHasUnsavedChanges(true);
        if (auto* review = dynamic_cast<CollaborationPanel*>(self->mCollaborationPanel.getComponent())) review->refresh();
        else self->showCollaborationWindow();
    });
    panel->setSize(680, 780);   // F55: a style pack may ask up to eight questions
    mExplorePanel = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Explore Musical Options";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::toggleMetronome() {
    // One door for the button, the K key and the menu, so all three agree.
    mUndoStack.executeCommand(std::make_unique<SetMetronomeCommand>(mEngine, !mProject.metronomeEnabled), mProject);
    updateMetronomeButtonsState();
}

void MainComponent::toggleCountIn() {
    // The same on/off the Count-In button's plain click does (its Shift-click
    // still walks the bar count).
    mUndoStack.executeCommand(std::make_unique<SetCountInCommand>(mEngine, !mProject.countInEnabled), mProject);
    updateMetronomeButtonsState();
}

RecordSetupPanel::Callbacks MainComponent::makeRecordSetupCallbacks() {
    RecordSetupPanel::Callbacks cb;
    cb.describe = [this] { return describeRecordSetup(mProject, mEngine.getRecordDeviceFacts(), mEngine.getPlayheadBeats()); };
    // The same commands the track header and the agent run: undoable, synced.
    cb.setArmed = [this](const std::string& id, bool on) { executeCommandWithGUIFeedback(std::make_unique<ArmTrackCommand>(id, on)); syncTrackHeaders(); };
    cb.setMonitor = [this](const std::string& id, bool on) { executeCommandWithGUIFeedback(std::make_unique<SetTrackMonitorCommand>(id, on)); };
    cb.setWidth = [this](const std::string& id, int channels) { executeCommandWithGUIFeedback(std::make_unique<SetTrackInputWidthCommand>(id, channels)); };
    cb.setMidiChannel = [this](const std::string& id, int channel) { executeCommandWithGUIFeedback(std::make_unique<SetTrackMidiChannelCommand>(id, channel)); };
    return cb;
}

void MainComponent::showRecordSetupWindow() {
    if (auto* open = mRecordSetupPanel.getComponent()) {
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->toFront(true);
        return;
    }
    auto* panel = new RecordSetupPanel(mEngine, makeRecordSetupCallbacks());
    mRecordSetupPanel = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Recording Setup & Tuner";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::showStylePacksWindow() {
    if (auto* open = mStylePacksPanel.getComponent()) {
        if (auto* window = open->findParentComponentOfClass<juce::DialogWindow>()) window->toFront(true);
        return;
    }
    auto* panel = new StylePacksPanel();
    panel->setSize(640, 640);
    mStylePacksPanel = panel;
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(panel);
    options.dialogTitle = "Style Packs";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::showMusicalOperationsWindow() {
    auto* text = new juce::TextEditor("Musical operations");
    text->setMultiLine(true); text->setReadOnly(true); text->setScrollbarsShown(true);
    text->setFont(juce::Font(16.0f));
    text->setText(juce::String(musicalOperationCatalogueText()), false);
    text->setSize(560, 460);
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(text);
    options.dialogTitle = "Musical Operations";
    options.dialogBackgroundColour = kArrangeBg;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.launchAsync();
}

void MainComponent::startRestoreVersion(const std::string& versionId) {
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* self = this;
    RequestRestoreVersionCommand command(versionId,
        [alive, self](const Job& job, std::shared_ptr<const RestoreJobOutcome> outcome) {
            if (!alive.lock()) return;
            const auto revision = self->mUndoStack.getVersion();
            const auto record = commitPreparedRestore(self->mUndoStack, self->mProject, self->mEngine, job, outcome);
            if (record.applied)
                self->getJobQueue().invalidateProjectJobs(self->mProject.projectId, currentSongSession(),
                    "Pending result cancelled because a version was restored over revision " + std::to_string(revision));
            self->sayAboutVersions(record.sentence, record.applied);
            self->repaint();
        });
    const bool started = command.execute(mProject);
    sayAboutVersions(started ? command.getResultMessage() : command.getErrorMessage(), started);
}

void MainComponent::showRenameVersionDialog(const std::string& versionId, const std::string& label, const std::string& note) {
    auto* dialog = new juce::AlertWindow("Rename Version", "Change the name or note of " + juce::String(versionId) + ".",
                                         juce::AlertWindow::NoIcon);
    dialog->addTextEditor("label", juce::String::fromUTF8(label.c_str()), "Name:");
    dialog->addTextEditor("note", juce::String::fromUTF8(note.c_str()), "Note (optional):");
    dialog->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    dialog->enterModalState(true, juce::ModalCallbackFunction::create([this, dialog, versionId](int result) {
        if (result != 1) return;
        RenameVersionCommand command(versionId, dialog->getTextEditorContents("label").toStdString(),
                                     dialog->getTextEditorContents("note").toStdString());
        const bool ok = command.execute(mProject);
        sayAboutVersions(ok ? command.getResultMessage() : command.getErrorMessage(), ok);
    }), true);
}

void MainComponent::confirmDeleteVersion(const std::string& versionId, const std::string& label) {
    juce::AlertWindow::showOkCancelBox(juce::AlertWindow::WarningIcon, "Delete Version",
        "Delete \"" + juce::String::fromUTF8(label.c_str()) + "\" (" + juce::String(versionId) + ") for good? "
        "It cannot be brought back. The song itself is not changed.",
        "Delete", "Keep It", nullptr,
        juce::ModalCallbackFunction::create([this, versionId](int result) {
            if (result != 1) return;
            DeleteVersionCommand command(versionId);
            const bool ok = command.execute(mProject);
            sayAboutVersions(ok ? command.getResultMessage() : command.getErrorMessage(), ok);
        }));
}

// ---------------------------------------------------------------------------
// F49 stage 2: compare, listen, and restore-after-review. The commands are the
// agent's (CompareVersionsCommand, AuditionVersionCommand); what differs here is
// only where the answer goes -- the Versions window's box, its speaker, a dialog.
// ---------------------------------------------------------------------------

void MainComponent::startCompareVersion(const std::string& versionId) {
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* self = this;
    CompareVersionsCommand command(versionId, kCurrentSongSide,
        [alive, self](const Job& job, std::shared_ptr<const VersionComparisonResult> result) {
            if (!alive.lock()) return;
            const bool ok = job.status == JobStatus::Done && result && result->ok;
            const auto text = ok ? describeComparison(result->comparison, 200)
                                 : "Could not compare: " + (job.error.empty() ? jobStatusToString(job.status) : job.error);
            if (auto* panel = dynamic_cast<VersionsPanel*>(self->mVersionsPanel.getComponent())) panel->showDetails(text);
            self->sayAboutVersions(ok ? result->comparison.summary() : text, ok);
        });
    const bool started = command.execute(mProject);
    sayAboutVersions(started ? command.getResultMessage() : command.getErrorMessage(), started);
}

void MainComponent::startListenToVersionSide(const std::string& side) {
    auto* panel = dynamic_cast<VersionsPanel*>(mVersionsPanel.getComponent());
    if (panel == nullptr) return;  // listening belongs to the Versions window
    // Two songs at once is noise, not a comparison: the song stops so the version is heard alone.
    if (mEngine.isPlaying()) mUndoStack.executeDirect(std::make_unique<TransportStopCommand>(mEngine), mProject);
    panel->stopPlaying();
    AuditionRequest request;
    request.side = side;
    request.sampleRate = panel->playbackSampleRate() > 0 ? panel->playbackSampleRate() : 44100;
    request.keepBuffer = true;
    juce::Component::SafePointer<juce::Component> panelRef = mVersionsPanel;
    AuditionVersionCommand command(request, [panelRef](const Job& job, std::shared_ptr<const AuditionResult> result) {
        auto* open = dynamic_cast<VersionsPanel*>(panelRef.getComponent());
        if (open == nullptr) return;  // the window closed while it rendered: nothing to play it in
        if (job.status == JobStatus::Done && result && result->ok) open->playAudition(result->buffer, result->sentence);
        else open->say("Could not listen: " + (job.error.empty() ? jobStatusToString(job.status) : job.error));
    });
    const bool started = command.execute(mProject);
    panel->say(started ? (side == kCurrentSongSide ? "Rendering the song as it is now to listen to..." : "Rendering " + side + " to listen to...")
                       : command.getErrorMessage());
}

void MainComponent::reviewRestoreVersion(const std::string& versionId) {
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* self = this;
    auto songHash = std::make_shared<std::string>(projectContentHash(mProject));
    // From the song now TO the version: exactly what pressing Restore will change.
    CompareVersionsCommand command(kCurrentSongSide, versionId,
        [alive, self, versionId, songHash](const Job& job, std::shared_ptr<const VersionComparisonResult> result) {
            if (!alive.lock()) return;
            if (job.status != JobStatus::Done || !result || !result->ok) {
                self->sayAboutVersions("Nothing was restored: " + (job.error.empty() ? jobStatusToString(job.status) : job.error), false);
                return;
            }
            self->confirmReviewedRestore(versionId, describeComparison(result->comparison, 12), *songHash);
        });
    const bool started = command.execute(mProject);
    sayAboutVersions(started ? "Looking at what restoring " + versionId + " would change..." : command.getErrorMessage(), started);
}

void MainComponent::confirmReviewedRestore(const std::string& versionId, const std::string& review,
                                           const std::string& songHashWhenReviewed) {
    if (auto* panel = dynamic_cast<VersionsPanel*>(mVersionsPanel.getComponent())) panel->showDetails(review);
    juce::AlertWindow::showOkCancelBox(juce::AlertWindow::QuestionIcon, "Restore " + juce::String(versionId) + "?",
        juce::String::fromUTF8(review.c_str()) + "\n\nThe song as it is now is kept as a version first, and Undo puts it straight back.",
        "Restore", "Cancel", nullptr,
        juce::ModalCallbackFunction::create([this, versionId, songHashWhenReviewed](int result) {
            if (result != 1) { sayAboutVersions("Not restored. The song was not changed.", true); return; }
            if (projectContentHash(mProject) != songHashWhenReviewed) {
                // What was shown is no longer what a restore would do; show it again rather than guess.
                sayAboutVersions("The song changed while you were reading the differences, so nothing was restored. "
                                 "Press Restore again to see them as they are now.", false);
                return;
            }
            startRestoreVersion(versionId);
        }));
}

// --- F65: the drummer panel's clicks, as the same commands the agent tools run ---

void MainComponent::setupDrummerControls() {
    mDrummerControls.setVisible(false);
    addChildComponent(mDrummerControls);
    mDrummerControls.onChange = [this](const DrummerDirectionChange& change) { directDrummer(change); };
    mDrummerControls.onAnotherTake = [this] {
        const auto* track = findTrack(mProject, mActiveTrackId);
        if (track == nullptr) return;
        DrummerDirectionChange change;
        change.seed = track->drummerSeed + 1u;   // a new seed is a new choice; the old take stays
        directDrummer(change);
    };
    mDrummerControls.onKeepTake = [this] {
        const auto* track = findTrack(mProject, mActiveTrackId);
        const auto* region = track ? drummerTargetRegion(*track) : nullptr;
        if (region != nullptr) executeCommandWithGUIFeedback(std::make_unique<KeepDrummerTakeCommand>(region->id));
        repaint();
    };
    mDrummerControls.onEverySection = [this] {
        if (findTrack(mProject, mActiveTrackId) != nullptr)
            executeCommandWithGUIFeedback(std::make_unique<DrummerForSectionsCommand>(&mEngine, mActiveTrackId));
        repaint();
    };
    mDrummerControls.onSelectTake = [this](const std::string& takeId) {
        const auto* track = findTrack(mProject, mActiveTrackId);
        const auto* region = track ? drummerTargetRegion(*track) : nullptr;
        if (region != nullptr) executeCommandWithGUIFeedback(std::make_unique<SelectTakeCommand>(region->id, takeId));
        syncEngineMidiNotes(mProject, mEngine);
        repaint();
    };
}

const Region* MainComponent::drummerTargetRegion(const Track& track) const {
    for (const auto& region : track.regions)
        if (std::find(mProject.selection.selectedRegionIds.begin(), mProject.selection.selectedRegionIds.end(), region.id)
            != mProject.selection.selectedRegionIds.end()) return &region;
    return track.regions.size() == 1 ? &track.regions.front() : nullptr;
}

void MainComponent::directDrummer(const DrummerDirectionChange& change, std::string trackId) {
    const auto* track = findTrack(mProject, trackId.empty() ? mActiveTrackId : trackId);
    if (track == nullptr || track->type != TrackType::Drummer) return;
    const auto* region = drummerTargetRegion(*track);
    const std::string regionId = region ? region->id : std::string{};
    if (executeCommandWithGUIFeedback(std::make_unique<SetDrummerDirectionCommand>(&mEngine, track->id, change, regionId))
        && regionId.empty() && track->regions.size() > 1)
        flashWarning("Saved for the next take. Select a drummer region to hear the change.");
    repaint();
}

void MainComponent::generateDrummerTake(bool isFill) {
    const auto* track = findTrack(mProject, mActiveTrackId);
    if (track == nullptr || track->type != TrackType::Drummer) return;
    const auto* region = drummerTargetRegion(*track);
    // No region yet: an 8-bar part from the start, where a new drummer part usually goes.
    const std::string regionId = region ? region->id : std::string{};
    const double start = region ? region->startBeat : 0.0;
    const double length = region ? region->lengthBeats : 8.0 * std::max(1, mProject.timeSignatureNumerator);
    executeCommandWithGUIFeedback(std::make_unique<GenerateDrummerPatternCommand>(&mEngine, track->id, regionId, start, length, isFill));
    repaint();
}

} // namespace MusiqueBox
