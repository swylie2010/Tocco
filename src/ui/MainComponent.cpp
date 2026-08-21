/**
 * MainComponent implementation wiring transport buttons, volume/tempo sliders,
 * and tracks display to commands while piping real-time audio blocks.
 */
#include <ui/MainComponent.h>
#include <agent/McpServer.h>
#include <state/CommandVocabulary.h>
#include <state/MidiScanUtils.h>
#include <ui/Icons.h>
#include <ui/DistributeLyricsDialog.h>
#include <ui/BuiltInInsertEditorPanel.h>
#include <common/RealTimeTripwire.h>
#include <theory/MusicTheory.h>
#include <common/Version.h>
#include <common/AppLogger.h>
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
static bool executeInitialiseCall(juce::AudioDeviceManager* mgr) {
    juce::String res = mgr->initialise(2, 2, nullptr, true);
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
    auto logStep = [](const std::string& step) {
        writeGlobalAppLog("MainComp", step);
    };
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
    juce::Component::SafePointer<MainComponent> safeThis(this);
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

    logStep("Step 13: startTimerHz");
    startTimerHz(60);
    logStep("Step 13.1: startTimerHz done");
    logStep("Step 14: checkForCrashRecovery");
    try { checkForCrashRecovery(); logStep("Step 14.1: checkForCrashRecovery done"); } catch (...) { logStep("EXCEPTIONAL ERROR in checkForCrashRecovery"); }
    logStep("MainComponent constructor finished successfully.");
}

MainComponent::~MainComponent() {
    closeAllPluginEditors();
    mEngine.setPluginEditorOpenPredicate(nullptr);
    mEngine.setStopCallback(nullptr);
    stopTimer();

    juce::File appDataAutosave = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco").getChildFile("unsaved.tocco.autosave");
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
    mMenuBarModel.reset();
    setLookAndFeel(nullptr);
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
    addAndMakeVisible(mPlayheadLabel);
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
                    if (pair.second->getContentComponent() == editor) return true;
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
    mAutomationParamCombo.setVisible(false);
    addAndMakeVisible(mAutomationParamCombo);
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
    mDrummerIntensityLabel.setText("Intensity", juce::dontSendNotification);
    mDrummerIntensitySlider.setVisible(false);
    mDrummerIntensityLabel.setVisible(false);

    setupLinearSlider(mDrummerComplexitySlider, mDrummerComplexityLabel, 0.0, 1.0, 0.5, juce::Colour(0xff8b5cf6));
    mDrummerComplexityLabel.setText("Complexity", juce::dontSendNotification);
    mDrummerComplexitySlider.setVisible(false);
    mDrummerComplexityLabel.setVisible(false);

    mDrummerFillButton.addListener(this);
    mDrummerFillButton.setVisible(false);
    addAndMakeVisible(mDrummerFillButton);

    mDrummerGenerateButton.addListener(this);
    mDrummerGenerateButton.setVisible(false);
    addAndMakeVisible(mDrummerGenerateButton);

    mDrummerMeterWarningLabel.setFont(juce::Font(11.0f, juce::Font::italic));
    mDrummerMeterWarningLabel.setColour(juce::Label::textColourId, juce::Colour(0xffef4444));
    mDrummerMeterWarningLabel.setVisible(false);
    addAndMakeVisible(mDrummerMeterWarningLabel);

    addAndMakeVisible(mStatusBar);
    mJobTrayPanel = std::make_unique<JobTrayPanel>(mJobQueue);
    mStatusBar.addAndMakeVisible(mJobTrayPanel.get());
    addAndMakeVisible(mLcd);
    initLcdCallbacks();
    addAndMakeVisible(mPlayhead);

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
    mw.masterLabel = &mMasterVolumeLabel;       mw.masterSlider = &mMasterVolumeSlider;
    mw.masterMuteButton = &mMasterMuteButton;
    mw.masterDimButton  = &mMasterDimButton;
    mw.masterOutputCombo = &mMasterOutputCombo;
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

    logW("mKeyboardComponent callbacks");
    mKeyboardComponent->onNoteOn = [this](int note, float vel) {
        mMidiCollector.addMessageToQueue(juce::MidiMessage::noteOn(1, note, vel));
        handleRecordNoteOn(note, vel);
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

    mMixerPanel->console().onVolumeDragStarted = [this](const std::string& id, float db) {
        mActiveHeaderConsoleDragTrackId = id;
        mActiveHeaderConsoleDragStartValue = db;
        mIsDraggingHeaderConsoleFader = true;
    };
    mMixerPanel->console().onVolumeDragEnded = [this](const std::string& id, float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            mIsDraggingHeaderConsoleFader = false;
            if (auto* t = findTrack(mProject, id)) {
                t->volumeDb = mActiveHeaderConsoleDragStartValue;
                mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(id, db), mProject);
            }
        }
    };
    mMixerPanel->console().onVolumeChanged = [this](const std::string& id, float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            if (auto* t = findTrack(mProject, id)) {
                t->volumeDb = db;
                syncEngineTracks(mProject, mEngine);
            }
        } else {
            mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(id, db), mProject);
        }
    };

    mMixerPanel->console().onPanDragStarted = [this](const std::string& id, float p) {
        mActiveHeaderConsoleDragTrackId = id;
        mActiveHeaderConsoleDragStartValue = p;
        mIsDraggingHeaderConsoleFader = true;
    };
    mMixerPanel->console().onPanDragEnded = [this](const std::string& id, float p) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            mIsDraggingHeaderConsoleFader = false;
            if (auto* t = findTrack(mProject, id)) {
                t->pan = mActiveHeaderConsoleDragStartValue;
                mUndoStack.executeCommand(std::make_unique<SetPanCommand>(id, p), mProject);
            }
        }
    };
    mMixerPanel->console().onPanChanged = [this](const std::string& id, float p) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            if (auto* t = findTrack(mProject, id)) {
                t->pan = p;
                syncEngineTracks(mProject, mEngine);
            }
        } else {
            mUndoStack.executeCommand(std::make_unique<SetPanCommand>(id, p), mProject);
        }
    };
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
    mMixerPanel->console().onNameRenamed = [this](const std::string& id, const std::string& newName) {
        mUndoStack.executeCommand(std::make_unique<RenameTrackCommand>(id, newName), mProject);
    };
    mMixerPanel->console().onOutputChanged = [this](const std::string& id, const std::string& targetOutputTrackId) {
        mUndoStack.executeCommand(std::make_unique<SetTrackOutputCommand>(mEngine, id, targetOutputTrackId), mProject);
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
            mUndoStack.executeCommand(std::make_unique<SetAuxSendCommand>(mEngine, id, targetBusId, db), mProject);
        }
    };
    mMixerPanel->console().onSendLevelChanged = [this](const std::string& id, const std::string& targetBusId, float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id) {
            if (auto* t = findTrack(mProject, id)) {
                auto it = std::find_if(t->sends.begin(), t->sends.end(),
                                       [&targetBusId](const AuxSend& s) { return s.targetTrackId == targetBusId; });
                if (it != t->sends.end()) {
                    it->sendLevelDb = db;
                } else {
                    t->sends.push_back({targetBusId, db, false, false});
                }
                syncEngineTracks(mProject, mEngine);
            }
        } else {
            mUndoStack.executeCommand(std::make_unique<SetAuxSendCommand>(mEngine, id, targetBusId, db), mProject);
        }
    };
    mMixerPanel->onEnterThisTrack = [this] { updateParamsPanel(); };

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
    cb.saveProject    = [this] { saveProject(); };
    cb.saveProjectAs  = [this] { saveProjectAs(); };
    cb.importFile     = [this] { triggerImportFileDialog(); };
    cb.exportFile     = [this] { triggerExportCommand(); };
    cb.exportMidiFile = [this] { triggerExportMidiCommand(); };
    cb.exportMusicXml = [this] { triggerExportMusicXmlCommand(); };
    cb.printScore     = [this] { if (mScoreView) mScoreView->printScore(); };
    cb.setProjectKey  = [this] { showSetProjectKeyMenu(); };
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
    cb.toggleLoops     = [this] { buttonClicked(&mLoopBrowserButton); };
    cb.toggleMixer      = [this] { buttonClicked(&mMixerToggleButton); };

    // mAutomationButton IS a clickingTogglesState button: a real click has
    // JUCE flip its toggle state before buttonClicked() runs, but a synthetic
    // buttonClicked() call would not, so read the CURRENT state and flip it
    // by calling toggleAutomationMode() -- the same method the button
    // ultimately calls -- directly.
    cb.toggleAutomation = [this] { toggleAutomationMode(!mAutomationMode); };
    cb.toggleScore      = [this] { toggleScoreView(); };

    // --- Track (kept light per S3) ---
    cb.addMidiTrack  = [this] { triggerAddTrackCommand(); };
    cb.addAudioTrack = [this] { triggerAddAudioTrackCommand(); };
    cb.addDrummerTrack = [this] { triggerAddDrummerTrackCommand(); };
    cb.addBusTrack = [this] { triggerAddBusTrackCommand(); };

    // --- Options ---
    cb.showFinishMenu    = [this] { showFinishMenu(); };
    cb.showAudioSettings = [this] { showAudioSettings(); };
    cb.toggleFinishButton = [this] {
        mShowFinishButtonInToolbar = !mShowFinishButtonInToolbar;
        saveUiSettings();
        updateToolbarLayout();
        resized();
    };
    cb.finishButtonVisible = [this] { return mShowFinishButtonInToolbar; };
    cb.scanPlugins       = [this] { 
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon,
            "Scanning Plugins",
            "Plugin scan started in the background.\nYou will be notified when it completes.",
            "OK"
        );
        mUndoStack.executeDirect(std::make_unique<ScanPluginsCommand>(mEngine), mProject); 
    };

    // --- Help (kept light per S3) ---
    cb.showHelp = [this] { showHelpWindow(); };
    cb.showAbout = [this] { showAboutWindow(); };

    // --- Read-only state for menu ticks/enablement ---
    cb.loopsVisible    = [this] { return mLoopBrowserVisible; };
    cb.mixerVisible     = [this] { return mMixerVisible; };
    cb.automationActive = [this] { return mAutomationMode; };
    cb.scoreVisible     = [this] { return mScoreView != nullptr && mScoreView->isVisible(); };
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
    mPlayButton.setTooltip("Play playback (Space)");
    mStopButton.setTooltip("Stop playback (Space)");
    mRecordButton.setTooltip("Record audio/MIDI (R)");
    mMetronomeButton.setTooltip("Toggle Metronome Click");
    mCountInButton.setTooltip("Toggle Count-In");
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
    mFinishButton.setTooltip("Change UI theme metallic finish");
}

void MainComponent::initButtons() {
    writeGlobalAppLog("initButtons", "entry");
    try {
        tagButtonStyles();
        writeGlobalAppLog("initButtons", "tagButtonStyles done");
        mPlayButton.addListener(this);
        mStopButton.addListener(this);
        mRecordButton.addListener(this);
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

    mVoiceCombo.setTextWhenNothingSelected("No voices — guest not started");
    mVoiceCombo.addListener(this);
    addAndMakeVisible(mVoiceCombo);
    
    mVoiceLabel.setText("Voice Selection", juce::dontSendNotification);
    addAndMakeVisible(mVoiceLabel);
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
    int num = mProject.timeSignatureNumerator;
    int den = mProject.timeSignatureDenominator;
    if (num <= 0) num = 4;
    if (den <= 0) den = 4;
    
    int bar = static_cast<int>(beats / num) + 1;
    int beat = (static_cast<int>(beats) % num) + 1;
    int tick = static_cast<int>((beats - std::floor(beats)) * 960.0);
    
    juce::String sigStr = juce::String(num) + "/" + juce::String(den);
    juce::String keyStr = juce::String(mProject.keyRoot) + (mProject.keyScale == "minor" ? "m" : "");
    mLcd.setTransport(bar, beat, tick, mProject.bpm, sigStr, keyStr);
}

juce::String MainComponent::buildMidiStatusText() const {
    const juce::ScopedLock sl (mMidiDeviceLock);
    if (mActiveMidiDevices.isEmpty()) return "MIDI: None";
    juce::StringArray names;
    for (auto& dev : mActiveMidiDevices) {
        names.add(dev.name);
    }
    juce::String text = "MIDI: " + names.joinIntoString(", ");
    if (mMidiFlashTicks.load(std::memory_order_relaxed) > 0) text += " ⚡"; // Flash marker on incoming MIDI.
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
    if (mFlashMessageTicks > 0) {
        mFlashMessageTicks--;
        mStatusBar.setStatus(mFlashMessage, MetalStatusBar::Severity::Ok);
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
    mStatusBar.setStatus(text, severity);
    mStatusBar.setCpuLoad(mDeviceManager != nullptr ? mDeviceManager->getCpuUsage() : 0.0);
}

void MainComponent::initSliders() {
    auto logS = [](const std::string& step) {
        writeGlobalAppLog("initSliders", step);
    };
    setupLinearSlider(mTempoSlider, mTempoLabel, 20.0, 300.0, 120.0, juce::Colour(0xff00e5ff));
    mTempoSlider.setTooltip("Project tempo in Beats Per Minute");
    addAndMakeVisible(mTempoSlider);
    addAndMakeVisible(mTempoLabel);
    
    logS("mVolumeSlider start");
    try {
        try { mVolumeSlider.setValue(0.0, juce::dontSendNotification); } catch (...) {}
        logS("mVolumeSlider setValue done");
        try { mVolumeSlider.setRange(-60.0, 6.0, 0.1); } catch (...) {}
        logS("mVolumeSlider setRange done");
        try { mVolumeSlider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag); } catch (...) {}
        logS("mVolumeSlider setSliderStyle done");
        try { mVolumeSlider.addListener(static_cast<juce::Slider::Listener*>(this)); } catch (...) {}
        logS("mVolumeSlider addListener done");
        try {
            mVolumeSlider.setColour(juce::Slider::rotarySliderFillColourId, juce::Colour(0xff10b981));
            mVolumeSlider.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xff2d2f3f));
            mVolumeSlider.setColour(juce::Slider::thumbColourId, juce::Colour(0xff10b981));
        } catch (...) {}
        logS("mVolumeSlider setColour done");
        try { mVolumeSlider.setDoubleClickReturnValue(true, 0.0); } catch (...) {}
        logS("mVolumeSlider setDoubleClickReturnValue done");
        try { mVolumeSlider.setTooltip("Synth volume level (dB)"); } catch (...) {}
        logS("mVolumeSlider setTooltip done");
        try { addAndMakeVisible(mVolumeSlider); } catch (...) {}
        logS("mVolumeSlider addAndMakeVisible done");
        try { addAndMakeVisible(mVolumeLabel); } catch (...) {}
        logS("mVolumeLabel addAndMakeVisible done");
    } catch (const std::exception& e) {
        logS("EXCEPTIONAL ERROR in mVolumeSlider: " + std::string(e.what()));
    } catch (...) {
        logS("UNKNOWN EXCEPTIONAL ERROR in mVolumeSlider");
    }
    
    logS("mManualLatencySlider");
    try {
        setupLinearSlider(mManualLatencySlider, mManualLatencyLabel, -200.0, 200.0, 0.0, juce::Colour(0xff00e5ff));
        try { mManualLatencySlider.setTooltip("Manual latency compensation (ms)"); } catch (...) {}
        try { addAndMakeVisible(mManualLatencySlider); } catch (...) {}
        try { addAndMakeVisible(mManualLatencyLabel); } catch (...) {}
        logS("mManualLatencySlider done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mManualLatencySlider"); }
    
    logS("mMasterVolumeSlider");
    try {
        try { mMasterVolumeSlider.setValue(0.0, juce::dontSendNotification); } catch (...) {}
        try { mMasterVolumeSlider.setRange(-60.0, 6.0, 0.1); } catch (...) {}
        try { mMasterVolumeSlider.setSliderStyle(juce::Slider::LinearVertical); } catch (...) {}
        try { mMasterVolumeSlider.addListener(this); } catch (...) {}
        try { mMasterVolumeSlider.setDoubleClickReturnValue(true, 0.0); } catch (...) {}
        try { mMasterVolumeSlider.setTooltip("Master output volume (dB)"); } catch (...) {}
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

    logS("mMasterOutputCombo setup");
    try {
        mMasterOutputCombo.addItem("Out 1/2", 1);
        mMasterOutputCombo.addItem("Out 3/4", 2);
        mMasterOutputCombo.setSelectedId(1, juce::dontSendNotification);
        mMasterOutputCombo.addListener(static_cast<juce::ComboBox::Listener*>(this));
        mMasterOutputCombo.setTooltip("Select Master Hardware Output Channel Pair");
        logS("mMasterOutputCombo done");
    } catch (...) { logS("EXCEPTIONAL ERROR in mMasterOutputCombo"); }
    logS("initSliders finished");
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
    try { mAttackSlider.setTooltip("Attack Time (0.01s - 2.0s)"); } catch (...) {}
    writeGlobalAppLog("initSynthSliders", "mDecaySlider setup start");
    setupLinearSlider(mDecaySlider, mDecayLabel, 0.01, 2.0, 0.1, purple);
    try { mDecaySlider.setTooltip("Decay Time (0.01s - 2.0s)"); } catch (...) {}
    writeGlobalAppLog("initSynthSliders", "mSustainSlider setup start");
    setupLinearSlider(mSustainSlider, mSustainLabel, 0.0, 1.0, 0.8, purple);
    try { mSustainSlider.setTooltip("Sustain Level (0.0 - 1.0)"); } catch (...) {}
    writeGlobalAppLog("initSynthSliders", "mReleaseSlider setup start");
    setupLinearSlider(mReleaseSlider, mReleaseLabel, 0.01, 3.0, 0.3, purple);
    try { mReleaseSlider.setTooltip("Release Time (0.01s - 3.0s)"); } catch (...) {}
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
        try { s.setDoubleClickReturnValue(true, defVal); } catch (...) {}
        writeGlobalAppLog("setupLinearSlider", "setDoubleClickReturnValue done");
        try { s.addListener(static_cast<juce::Slider::Listener*>(this)); } catch (...) {}
        writeGlobalAppLog("setupLinearSlider", "addListener done");
    } catch (const std::exception& e) {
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
        chip(mLcd, 200, 44);
        chip(mSnapCombo, 100, 28);
        chip(mMetronomeButton, 36, 28);
        chip(mCountInButton, 36, 28);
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
        chip(mLcd, 140, 44);
        chip(mSnapCombo, 80, 28);
        chip(mMetronomeButton, 36, 28);
        chip(mCountInButton, 36, 28);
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
    int half = (topBand.getWidth() - 6) / 2;
    mAddTrackButton.setBounds(topBand.removeFromLeft(half));
    topBand.removeFromLeft(6);
    mAddAudioTrackButton.setBounds(topBand);

    // Toggle controls button is always visible at the bottom of the column.
    mToggleControlsButton.setBounds(col.removeFromBottom(24));
    col.removeFromBottom(4);

    if (mBottomControlsVisible) {
        // BOTTOM pinned group, laid out from the column bottom upward so the middle
        // band (the viewport) simply takes what remains without a precomputed height.
        mTempoSlider.setBounds(col.removeFromBottom(24));
        mTempoLabel.setBounds(col.removeFromBottom(18));
        mPlayheadLabel.setBounds(col.removeFromBottom(24));
        mManualLatencySlider.setBounds(col.removeFromBottom(20));
        mManualLatencyLabel.setBounds(col.removeFromBottom(18));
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
    }

    // MIDDLE: the tile viewport fills the rest. Its top edge is unchanged by the
    // bottom removals, so it stays at the arrange-rows origin for lockstep.
    mHeaderViewport.setBounds(col);
    syncTrackHeaders();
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
        if (ctrl.volumeSlider) ctrl.volumeSlider->setVisible(false);
        if (ctrl.muteButton) ctrl.muteButton->setVisible(false);
        if (ctrl.soloButton) ctrl.soloButton->setVisible(false);
        if (ctrl.armButton) ctrl.armButton->setVisible(false);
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
        std::string activeParamId = getActiveAutomationParamId();
        // 1. Check if double-click hit an existing automation point (within 8 pixels)
        for (size_t i = 0; i < mProject.tracks.size(); ++i) {
            auto& track = mProject.tracks[i];
            float yPos = yPosForTrackIndex(static_cast<int>(i));

            for (auto& lane : track.automationLanes) {
                if (lane.parameterId == activeParamId) {
                    for (auto it = lane.points.begin(); it != lane.points.end(); ++it) {
                        float px = mTimelineTransform.getXForBeat(it->beat);
                        float py = getYForValue(it->value, yPos, activeParamId);
                        
                        float dx = pos.x - px;
                        float dy = pos.y - py;
                        if (dx * dx + dy * dy <= 64.0f) { // radius 8 pixels
                            std::string ptId = it->id;
                            mUndoStack.executeCommand(std::make_unique<DeleteAutomationPointCommand>(
                                track.id, activeParamId, ptId), mProject);
                            repaint();
                            return;
                        }
                    }
                }
            }
        }
        
        // 2. Otherwise, check if double-click is inside the timeline region of a track to ADD a point
        auto* track = getTrackAtPosition(pos);
        if (track && pos.x >= arrangeLeftX()) {
            int trackIndex = -1;
            for (size_t i = 0; i < mProject.tracks.size(); ++i) {
                if (mProject.tracks[i].id == track->id) {
                    trackIndex = static_cast<int>(i);
                    break;
                }
            }
            if (trackIndex != -1) {
                float yPos = yPosForTrackIndex(trackIndex);
                double beat = getBeatForX(pos.x);
                float val = getValueForY(pos.y, yPos, activeParamId);
                
                mUndoStack.executeCommand(std::make_unique<AddAutomationPointCommand>(
                    track->id, activeParamId, beat, val, ""), mProject);
                repaint();
                return;
            }
        }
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
                    mActiveTrackId = track.id;
                    mActiveRegionId = r.id;
                    mPianoRollEditor->setRegion(track.id, r.id);
                    showPianoRoll(true);
                    return;
                }
            }
        }
    }
}


void MainComponent::paint(juce::Graphics& g) {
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

        for (int i = 0; i < static_cast<int>(mProject.tracks.size()); ++i) {
            drawTrack(g, i, mProject.tracks[static_cast<size_t>(i)]);
        }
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
    
    // Draw Mode Banner (on top of tracks/ruler)
    drawModeBanner(g);
    
    // The brushed-metal toolbar band (design card 1a). Painted after tracks
    // so scrolled content can never bleed over it; cached because redrawing
    // grain stripes at 60fps would waste UI-thread time.
    mMetalLnf.paintCachedPanel(g, { 0, 0, getWidth(), topBarHeight }, false, 0.0f);

    drawVerticalScrollbar(g);
}

HelpContentComponent::HelpContentComponent() {
    setSize(600, 500);
}

void HelpContentComponent::paint(juce::Graphics& g) {
    auto bounds = getLocalBounds();
    g.fillAll(juce::Colour(0xff12131c));

    auto leftColumn = bounds.reduced(15);
    leftColumn.setWidth(bounds.getWidth() / 2 - 15);

    auto rightColumn = bounds.reduced(15);
    rightColumn.setX(bounds.getX() + bounds.getWidth() / 2 + 5);
    rightColumn.setWidth(bounds.getWidth() / 2 - 15);

    g.setColour(juce::Colours::white);
    g.setFont(juce::Font(15.0f, juce::Font::bold));
    g.drawText("Keyboard Shortcuts", leftColumn.removeFromTop(30).reduced(16, 0), juce::Justification::centredLeft);
    drawShortcutRows(g, leftColumn);

    g.setColour(juce::Colours::white);
    g.setFont(juce::Font(15.0f, juce::Font::bold));
    g.drawText("Panels & Where Things Are", rightColumn.removeFromTop(30).reduced(16, 0), juce::Justification::centredLeft);
    drawPanelsHelp(g, rightColumn);
}

void HelpContentComponent::drawPanelsHelp(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setFont(juce::Font(12.0f));
    auto drawHelpSection = [&](const juce::String& title, const juce::String& desc) {
        auto row = area.removeFromTop(45).reduced(16, 0);
        g.setColour(juce::Colour(0xff00e5ff));
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(title, row.removeFromTop(16), juce::Justification::centredLeft);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(11.0f));
        g.drawText(desc, row, juce::Justification::centredLeft);
    };

    drawHelpSection("Piano Roll", "Double-click MIDI region or click 'Edit' to open. Escape to close.");
    drawHelpSection("Mixer", "Click 'Mixer' button (top right) to toggle. Volume/Pan per track.");
    drawHelpSection("Loops", "Click 'Loops' button (top right) to open loops panel. Drag to timeline.");
    drawHelpSection("Automation", "Click 'Automation' button (top right) to edit volume/pan curves.");
    drawHelpSection("Score View", "Open via View -> Score View to view and print sheet music (Verovio).");
    drawHelpSection("Input Selection", "Select track, pick input source from combobox in Mixer.");
    drawHelpSection("Import", "Click 'Import' (sidebar) or use File menu / Drag-and-Drop files.");
}

void HelpContentComponent::drawShortcutRows(juce::Graphics& g, juce::Rectangle<int> area) {
    g.setFont(juce::Font(13.0f));
    int rowH = 20;
    for (const auto& [keys, desc] : keyboardShortcutList()) {
        auto row = area.removeFromTop(rowH).reduced(16, 0);
        g.setColour(juce::Colour(0xff00e5ff));
        g.drawText(keys, row.removeFromLeft(row.getWidth() / 2), juce::Justification::centredLeft);
        g.setColour(juce::Colours::white);
        g.drawText(desc, row, juce::Justification::centredLeft);
    }
}

std::vector<std::pair<std::string, std::string>> HelpContentComponent::keyboardShortcutList() const {
    return {
        {"Space", "Play / Stop"},
        {"R", "Toggle Record"},
        {"C", "Toggle cycle / loop region"},
        {"Enter / Backspace", "Return playhead to start"},
        {"Delete", "Delete selected region / track"},
        {"M / S", "Toggle track mute / solo"},
        {"Ctrl+T or \\", "Split region at playhead"},
        {"Ctrl+Z / Ctrl+Y", "Undo / Redo"},
        {"Ctrl+N / O / S", "New / Open / Save project"},
        {"Ctrl+Shift+S", "Save Project As"},
        {"Ctrl+Shift+M", "Export MIDI File"},
        {"Ctrl+Shift+X", "Export MusicXML"},
        {"Ctrl+E", "Export Audio"},
        {"Ctrl+K", "Toggle musical typing"},
        {"QWERTY keys", "Type MIDI notes (musical typing)"},
        {"Z / X", "Musical typing octave down / up"},
        {"Ctrl+Wheel", "Zoom timeline"},
        {"Wheel / Shift+Wheel", "Scroll vertically / horizontally"},
        {"F1 or ?", "Open this help window"},
    };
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
    float trackAreaTop = getTopBarHeight() + 30.0f;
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

                if (r.id == mActiveRegionId) {
                    g.setColour(f.glow.withAlpha(mAutomationMode ? 0.4f : 1.0f));
                    g.drawRoundedRectangle(rect.reduced(0.5f), 6.0f, 2.0f);
                }
                
                if (r.type == RegionType::Audio) {
                    auto audioBuffer = mEngine.getAudioBuffer(r.fileReference);
                    if (audioBuffer != nullptr && audioBuffer->getNumSamples() > 0) {
                        int w = static_cast<int>(rect.getWidth());
                        int h = static_cast<int>(rect.getHeight());
                        if (w > 0 && h > 0) {
                            int numSamples = audioBuffer->getNumSamples();
                            
                            double fileSR = mEngine.getFileSampleRate(r.fileReference);
                            double sr = mEngine.getSampleRate();
                            double currentBpm = mProject.bpm;
                            double fileBpm = (r.loopOriginalBpm > 0.0) ? r.loopOriginalBpm : currentBpm;
                            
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
                                
                                const float* samples = audioBuffer->getReadPointer(0);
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
                                    int sampleEnd = static_cast<int>(std::floor(fileNextIdx));
                                    
                                    sampleStart = std::clamp(sampleStart, 0, numSamples - 1);
                                    sampleEnd = std::clamp(sampleEnd, sampleStart + 1, numSamples);
                                    
                                    float maxVal = 0.0f;
                                    float minVal = 0.0f;
                                    for (int s = sampleStart; s < sampleEnd; ++s) {
                                        float val = samples[s];
                                        if (val > maxVal) maxVal = val;
                                        if (val < minVal) minVal = val;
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

                g.drawText(nameText, rect.reduced(3.0f).withTrimmedRight(r.isGenerated ? 20.0f : 0.0f), juce::Justification::centredLeft, true);

                if (!mAutomationMode) {
                    drawAudioRegionEditHandles(g, r, rx, rw, yPos, track.rowHeight);
                }
            }
        }
    }

    if (mAutomationMode) {
        std::string activeParamId = getActiveAutomationParamId();
        const AutomationLane* activeLane = nullptr;
        for (const auto& lane : track.automationLanes) {
            if (lane.parameterId == activeParamId) {
                activeLane = &lane;
                break;
            }
        }

        float startX = mTimelineTransform.timelineStartX;
        float endX = arrangeRightX();
        float defaultVal = (activeParamId == "pan") ? track.pan : track.volumeDb;
        float defaultY = getYForValue(defaultVal, yPos, activeParamId);

        juce::Path curvePath;

        if (!activeLane || activeLane->points.empty()) {
            curvePath.startNewSubPath(startX, defaultY);
            curvePath.lineTo(endX, defaultY);
        } else {
            const auto& firstPt = activeLane->points.front();
            float firstX = mTimelineTransform.getXForBeat(firstPt.beat);
            float firstY = getYForValue(firstPt.value, yPos, activeParamId);

            curvePath.startNewSubPath(startX, firstY);
            if (firstX > startX) {
                curvePath.lineTo(std::min(firstX, endX), firstY);
            }

            for (size_t ptIdx = 0; ptIdx < activeLane->points.size(); ++ptIdx) {
                const auto& pt = activeLane->points[ptIdx];
                float px = mTimelineTransform.getXForBeat(pt.beat);
                float py = getYForValue(pt.value, yPos, activeParamId);

                if (ptIdx > 0) {
                    float clX = std::clamp(px, startX, endX);
                    curvePath.lineTo(clX, py);
                } else {
                    if (px > startX && px < endX) {
                        curvePath.lineTo(px, py);
                    }
                }
            }

            const auto& lastPt = activeLane->points.back();
            float lastX = mTimelineTransform.getXForBeat(lastPt.beat);
            float lastY = getYForValue(lastPt.value, yPos, activeParamId);
            if (lastX < endX) {
                curvePath.lineTo(endX, lastY);
            }
        }

        g.setColour(juce::Colour(0xfff59e0b)); // Amber
        g.strokePath(curvePath, juce::PathStrokeType(2.0f));

        if (activeLane) {
            for (const auto& pt : activeLane->points) {
                float px = mTimelineTransform.getXForBeat(pt.beat);
                float py = getYForValue(pt.value, yPos, activeParamId);

                if (px >= startX && px <= endX) {
                    g.setColour(juce::Colours::white);
                    g.fillEllipse(px - 4.0f, py - 4.0f, 8.0f, 8.0f);
                    g.setColour(juce::Colour(0xffd97706));
                    g.drawEllipse(px - 4.0f, py - 4.0f, 8.0f, 8.0f, 1.5f);
                }
            }
        }

        if (mIsDraggingAutomationPoint && track.id == mDragTrackId && activeParamId == mDragParamId) {
            for (const auto& pt : track.automationLanes) {
                if (pt.parameterId == activeParamId) {
                    for (const auto& p : pt.points) {
                        if (p.id == mDragPointId) {
                            float px = mTimelineTransform.getXForBeat(p.beat);
                            float py = getYForValue(p.value, yPos, activeParamId);
                            
                            juce::String valueStr;
                            if (activeParamId == "volume") {
                                valueStr = juce::String(p.value, 1) + " dB";
                            } else if (activeParamId == "pan") {
                                if (std::abs(p.value) < 0.05f) valueStr = "C";
                                else if (p.value < 0.0f) valueStr = juce::String(-p.value, 2) + " L";
                                else valueStr = juce::String(p.value, 2) + " R";
                            } else {
                                valueStr = juce::String(p.value, 2);
                            }
                            
                            g.setColour(juce::Colours::black.withAlpha(0.8f));
                            g.fillRect(px + 8.0f, py - 10.0f, 60.0f, 16.0f);
                            g.setColour(juce::Colours::white);
                            g.setFont(juce::Font(10.0f));
                            g.drawText(valueStr, static_cast<int>(px + 10.0f), static_cast<int>(py - 10.0f), 56, 16, juce::Justification::centred);
                        }
                    }
                }
            }
        }
    }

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

std::map<std::string, std::vector<float>> MainComponent::collectGeometries() {
    std::map<std::string, std::vector<float>> geom;
    
    auto addControl = [&](const std::string& id, const juce::Component& c) {
        auto bounds = c.getBounds();
        geom[id] = { static_cast<float>(bounds.getX()), static_cast<float>(bounds.getY()),
                     static_cast<float>(bounds.getWidth()), static_cast<float>(bounds.getHeight()) };
    };
    
    addControl("play_btn", mPlayButton);
    addControl("stop_btn", mStopButton);
    addControl("record_btn", mRecordButton);
    addControl("metronome_btn", mMetronomeButton);
    addControl("count_in_btn", mCountInButton);
    addControl("scissors_btn", mScissorsButton);
    addControl("automation_btn", mAutomationButton);
    addControl("automation_param_combo", mAutomationParamCombo);
    addControl("snap_combo", mSnapCombo);
    addControl("loop_browser_btn", mLoopBrowserButton);
    if (mLoopBrowserVisible && mLoopBrowserPanel) {
        addControl("loop_browser_panel", *mLoopBrowserPanel);
    }
    addControl("undo_btn", mUndoButton);
    addControl("redo_btn", mRedoButton);
    addControl("mixer_toggle_btn", mMixerToggleButton);
    addControl("tempo_slider", mTempoSlider);
    addControl("volume_slider", mVolumeSlider);
    
    float timelineStartX = mTimelineTransform.timelineStartX;
    float maxWidth = arrangeRightX() - timelineStartX;
    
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

        if (mAutomationMode) {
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

void MainComponent::buttonClicked(juce::Button* button) {
    if (button == &mMasterMuteButton) {
        bool nextMute = mMasterMuteButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetMasterMuteCommand>(mEngine, nextMute), mProject);
    } else if (button == &mMasterDimButton) {
        bool nextDim = mMasterDimButton.getToggleState();
        mUndoStack.executeCommand(std::make_unique<SetMasterDimCommand>(mEngine, nextDim), mProject);
    } else if (button == &mPlayButton) {
        if (mLoopBrowserPanel != nullptr) {
            mLoopBrowserPanel->stopPreview();
        }
        bool wasRecording = mEngine.isRecording();
        mUndoStack.executeDirect(std::make_unique<TransportPlayCommand>(mEngine), mProject);
        if (wasRecording) {
            mEngine.setRecording(false);
            stopRecordingAndCommit();
        }
    } else if (button == &mStopButton) {
        bool wasRecording = mEngine.isRecording();
        mUndoStack.executeDirect(std::make_unique<TransportStopCommand>(mEngine), mProject);
        if (wasRecording) {
            mEngine.setRecording(false);
            stopRecordingAndCommit();
        }
    } else if (button == &mRecordButton) {
        toggleRecording();
    } else if (button == &mUndoButton) {
        mUndoStack.undo(mProject);
    } else if (button == &mRedoButton) {
        mUndoStack.redo(mProject);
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
        mUndoStack.executeCommand(std::make_unique<SetMetronomeCommand>(mEngine, !mProject.metronomeEnabled), mProject);
        updateMetronomeButtonsState();
    } else if (button == &mCountInButton) {
        mUndoStack.executeCommand(std::make_unique<SetCountInCommand>(mEngine, !mProject.countInEnabled), mProject);
        updateMetronomeButtonsState();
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
    mUndoStack.executeCommand(std::make_unique<AddTrackCommand>("", "", TrackType::Drummer), mProject);
}

inline double getLastRegionEnd(const ProjectState& project) {
    double maxEnd = 0.0;
    for (const auto& track : project.tracks) {
        for (const auto& region : track.regions) {
            double end = region.startBeat + region.lengthBeats;
            if (end > maxEnd) {
                maxEnd = end;
            }
        }
    }
    return maxEnd;
}

class ExportDialog : public juce::Component {
public:
    ExportDialog(double lastRegionEnd, std::function<void(double, double, int, int)> onExport)
        : mOnExport(onExport), mDefaultEndBeat(lastRegionEnd + 2.0) {
        
        mRangeLabel.setText("Range:", juce::dontSendNotification);
        addAndMakeVisible(mRangeLabel);
        
        mRangeCombo.addItem("Whole Project", 1);
        mRangeCombo.addItem("Custom Range", 2);
        mRangeCombo.setSelectedId(1);
        mRangeCombo.onChange = [this]() { updateRangeEnabledState(); };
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
        
        updateRangeEnabledState();
        setSize(320, 260);
    }
    
    void paint(juce::Graphics& g) override {
        g.fillAll(juce::Colour(0xff12131c));
    }
    
    void resized() override {
        auto area = getLocalBounds().reduced(15);
        
        auto rowArea = area.removeFromTop(30);
        mRangeLabel.setBounds(rowArea.removeFromLeft(90));
        mRangeCombo.setBounds(rowArea);
        
        area.removeFromTop(10);
        rowArea = area.removeFromTop(30);
        mStartLabel.setBounds(rowArea.removeFromLeft(90));
        mStartEditor.setBounds(rowArea.removeFromLeft(50));
        rowArea.removeFromLeft(15);
        mEndLabel.setBounds(rowArea.removeFromLeft(70));
        mEndEditor.setBounds(rowArea);
        
        area.removeFromTop(10);
        rowArea = area.removeFromTop(30);
        mSampleRateLabel.setBounds(rowArea.removeFromLeft(90));
        mSampleRateCombo.setBounds(rowArea);
        
        area.removeFromTop(10);
        rowArea = area.removeFromTop(30);
        mBitDepthLabel.setBounds(rowArea.removeFromLeft(90));
        mBitDepthCombo.setBounds(rowArea);
        
        area.removeFromTop(15);
        auto buttonRow = area.removeFromTop(30);
        mCancelButton.setBounds(buttonRow.removeFromLeft(100));
        mExportButton.setBounds(buttonRow.removeFromRight(170));
    }
    
private:
    void updateRangeEnabledState() {
        bool isCustom = (mRangeCombo.getSelectedId() == 2);
        mStartEditor.setEnabled(isCustom);
        mEndEditor.setEnabled(isCustom);
        if (!isCustom) {
            mStartEditor.setText("0.0");
            mEndEditor.setText(juce::String(mDefaultEndBeat));
        }
    }
    
    void triggerExport() {
        double start = mStartEditor.getText().getDoubleValue();
        double end = mEndEditor.getText().getDoubleValue();
        if (end <= start) end = start + 1.0;
        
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
        
        mOnExport(start, end, sr, bd);
        
        if (auto* dw = findParentComponentOfClass<juce::DialogWindow>()) {
            dw->exitModalState(1);
        }
    }
    
    juce::Label mRangeLabel, mStartLabel, mEndLabel, mSampleRateLabel, mBitDepthLabel;
    juce::ComboBox mRangeCombo, mSampleRateCombo, mBitDepthCombo;
    juce::TextEditor mStartEditor, mEndEditor;
    juce::TextButton mExportButton, mCancelButton;
    std::function<void(double, double, int, int)> mOnExport;
    double mDefaultEndBeat;
};

void MainComponent::triggerExportCommand() {
    double lastEnd = getLastRegionEnd(mProject);
    
    auto* dialog = new ExportDialog(lastEnd, [this](double start, double end, int sr, int bd) {
        mFileChooser = std::make_unique<juce::FileChooser>(
            "Export WAV...",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory),
            "*.wav"
        );
        mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
            [this, start, end, sr, bd](const juce::FileChooser& fc) {
                juce::File file = fc.getResult();
                if (file.getFullPathName().isNotEmpty()) {
                    RenderToFileCommand cmd(file.getFullPathName().toStdString(), start, end, sr, bd);
                    cmd.execute(mProject);
                }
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
                cmd.execute(mProject);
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
        repaint();
    } else if (comboBox == &mVoiceCombo) {
        // Voice changed, no immediate command execution needed
    } else {
        handleMixerComboChanged(comboBox);
    }
}

void MainComponent::timerCallback() {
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
    
    // State drives the metal styling: the record dot gets its red halo from
    // toggle state, and panel toggles fill with accent while their panel is
    // open — same visual whether the GUI or the AI flipped them (rule S7).
    mRecordButton.setToggleState(mEngine.isRecording(), juce::dontSendNotification);
    mLoopBrowserButton.setToggleState(mLoopBrowserVisible, juce::dontSendNotification);
    mMixerToggleButton.setToggleState(mMixerVisible, juce::dontSendNotification);

    if (mMixerPanel && mMixerPanel->isVisible()) {
        mMixerPanel->updateMasterMeter(mEngine.getMasterOutputPeakL(), mEngine.getMasterOutputPeakR(), static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes()));
    }

    juce::StringArray armedNames;
    for (const auto& track : mProject.tracks) {
        if (track.isArmed) {
            armedNames.add(track.name);
        }
    }
    if (mEngine.isRecording() && !armedNames.isEmpty()) {
        mArmedTrackLabel.setText("Armed: " + armedNames.joinIntoString(", "), juce::dontSendNotification);
        mArmedTrackLabel.setColour(juce::Label::textColourId, juce::Colour(0xffef4444));
    } else if (!armedNames.isEmpty()) {
        mArmedTrackLabel.setText("Armed: " + armedNames.joinIntoString(", "), juce::dontSendNotification);
        mArmedTrackLabel.setColour(juce::Label::textColourId, juce::Colour(0xffa1a1aa));
    } else {
        mArmedTrackLabel.setText("", juce::dontSendNotification);
    }
    
    bool tracksDirty = false;
    if (mUndoStack.isDirty()) {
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

        
        bool needsSync = tracksDirty || pluginFailedStatusChanged || mTrackHeaders.empty() || mTrackMixerControls.empty() || mForceMixerRebuild;
        if (needsSync) {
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
    int64_t nowMs = juce::Time::getMillisecondCounter();
    for (auto& header : mTrackHeaders) {
        if (header != nullptr) {
            int meterIdx = mEngine.getMeterIndexForTrack(header->trackId());
            if (meterIdx >= 0) {
                float peak = mEngine.getTrackInputPeak(meterIdx);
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
    }

    mShadowWriteTickCount++;
    if (mShadowWriteTickCount >= 6) {
        mShadowWriteTickCount = 0;
        
        auto now = std::chrono::steady_clock::now();
        if (mLastAutosaveTime.time_since_epoch().count() == 0) {
            mLastAutosaveTime = now;
        } else {
            auto elapsedSec = std::chrono::duration_cast<std::chrono::seconds>(now - mLastAutosaveTime).count();
            if (elapsedSec >= kAutosaveIntervalSeconds) {
                mLastAutosaveTime = now;
                performAutosave();
            }
        }
        
        auto geometries = collectGeometries();
        
        // Exclude playhead beats and play status from the main shadow state JSON to avoid disk write flood (E13)
        std::string currentJson = serializeProject(
            mProject,
            0.0, // playhead_beats
            false, // is_playing
            false, // is_recording
            mEngine.getManualLatencyOffsetMs(),
            mEngine.getInputLatency(),
            mEngine.getOutputLatency(),
            mActiveTrackId,
            mActiveRegionId,
            geometries,
            mEngine.getPluginScanStatus(),
            mEngine.getScannedPluginsVar(),
            mEngine.getMirrorDesyncCount()
        );
        
        juce::File projectFolder;
        if (!mProject.projectFilePath.empty()) {
            projectFolder = juce::File(mProject.projectFilePath).getParentDirectory();
        } else {
            projectFolder = juce::File::getCurrentWorkingDirectory();
        }
        
        juce::File liveDir = projectFolder.getChildFile(".live");
        if (liveDir.isSymbolicLink()) {
            std::cerr << "Security Violation (SEC4): .live directory is a symbolic link. Skipping shadow state write.\n";
            return;
        }
        if (!liveDir.exists()) {
            liveDir.createDirectory();
        }
        
        // Write main shadow state JSON if changed
        if (currentJson != mLastWrittenShadowState) {
            mLastWrittenShadowState = currentJson;
            
            juce::File destFile = liveDir.getChildFile("shadow_state.json");
            juce::File tempFile = liveDir.getChildFile("shadow_state.tmp");
            
            if (destFile.isSymbolicLink() || tempFile.isSymbolicLink()) {
                std::cerr << "Security Violation (SEC4): shadow_state files are symbolic links. Skipping shadow state write.\n";
                return;
            }
            
            if (tempFile.existsAsFile()) {
                tempFile.deleteFile();
            }
            
            std::unique_ptr<juce::FileOutputStream> out(tempFile.createOutputStream());
            if (out && out->openedOk()) {
                out->write(currentJson.data(), currentJson.size());
                out.reset();
                tempFile.moveFileTo(destFile);
            }
        }
        
        // Write lightweight playhead sidecar state JSON if changed
        auto* playheadObj = new juce::DynamicObject();
        playheadObj->setProperty("playhead_beats", mEngine.getPlayheadBeats());
        playheadObj->setProperty("is_playing", mEngine.isPlaying());
        playheadObj->setProperty("is_recording", mEngine.isRecording());
        std::string playheadJson = juce::JSON::toString(juce::var(playheadObj)).toStdString();
        
        if (playheadJson != mLastWrittenPlayheadState) {
            mLastWrittenPlayheadState = playheadJson;
            
            juce::File destFile = liveDir.getChildFile("playhead_state.json");
            juce::File tempFile = liveDir.getChildFile("playhead_state.tmp");
            
            if (destFile.isSymbolicLink() || tempFile.isSymbolicLink()) {
                std::cerr << "Security Violation (SEC4): playhead_state files are symbolic links. Skipping playhead state write.\n";
                return;
            }
            
            if (tempFile.existsAsFile()) {
                tempFile.deleteFile();
            }
            
            std::unique_ptr<juce::FileOutputStream> out(tempFile.createOutputStream());
            if (out && out->openedOk()) {
                out->write(playheadJson.data(), playheadJson.size());
                out.reset();
                tempFile.moveFileTo(destFile);
            }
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
    mMasterOutputCombo.setSelectedId(mProject.masterOutputPair + 1, juce::dontSendNotification);

    for (auto& ctrl : mTrackMixerControls) {
        if (auto* track = findTrack(mProject, ctrl.trackId)) {
            if (ctrl.volumeSlider) ctrl.volumeSlider->setValue(track->volumeDb, juce::dontSendNotification);
            if (ctrl.panSlider) ctrl.panSlider->setValue(track->pan, juce::dontSendNotification);
            if (ctrl.muteButton) ctrl.muteButton->setToggleState(track->isMuted, juce::dontSendNotification);
            if (ctrl.soloButton) ctrl.soloButton->setToggleState(track->isSoloed, juce::dontSendNotification);
            if (ctrl.armButton) ctrl.armButton->setToggleState(track->isArmed, juce::dontSendNotification);
            if (ctrl.insertList) {
                ctrl.insertList->setInserts(track->inserts);
            }
        }
    }
}

void MainComponent::audioDeviceAboutToStart(juce::AudioIODevice* device) {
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
    mEngine.releaseResources();
}

void MainComponent::updateMidiDevices() {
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
        std::cerr << "[MainComp] updateMidiDevices exception intercepted safely." << std::endl;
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
            mUndoStack.redo(mProject);
        } else {
            mUndoStack.undo(mProject);
        }
        repaint();
        return true;
    }
    if (keyCode == 'y' || keyCode == 'Y') {
        mUndoStack.redo(mProject);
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
            if (mLoopBrowserPanel != nullptr) {
                mLoopBrowserPanel->stopPreview();
            }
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
    if ((keyCode == 'c' || keyCode == 'C') && !key.getModifiers().isCommandDown() && !key.getModifiers().isCtrlDown()) {
        mUndoStack.executeCommand(std::make_unique<SetCycleEnabledCommand>(!mProject.loopActive, &mEngine), mProject);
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

bool MainComponent::handleEditingShortcuts(int keyCode, const juce::KeyPress& key) {
    if (handleClipboardShortcuts(keyCode, key)) return true;
    if (handleZoomShortcuts(keyCode, key)) return true;
    if (handleNudgeShortcuts(keyCode, key)) return true;
    if (handleTrackMuteSoloShortcuts(keyCode, key)) return true;
    return handleSplitDeleteShortcuts(keyCode, key);
}

bool MainComponent::handleClipboardShortcuts(int keyCode, const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown() || key.getModifiers().isShiftDown()) return false;
    char c = std::tolower(static_cast<char>(keyCode));
    if (c == 'c' && !mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (r) { mClipboardRegion = *r; mClipboardHasData = true; }
        return true;
    }
    if (c == 'x' && !mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (r) {
            mClipboardRegion = *r; mClipboardHasData = true;
            mUndoStack.executeCommand(std::make_unique<DeleteRegionCommand>(mActiveRegionId), mProject);
            mActiveRegionId = ""; mActiveTrackId = ""; repaint();
        }
        return true;
    }
    if (c == 'v' && mClipboardHasData && !mActiveTrackId.empty()) {
        mUndoStack.executeCommand(std::make_unique<PasteRegionCommand>(mActiveTrackId, mClipboardRegion, mEngine.getPlayheadBeats()), mProject);
        repaint();
        return true;
    }
    if (c == 'd' && !mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (r) {
            mUndoStack.executeCommand(std::make_unique<DuplicateRegionCommand>(mActiveRegionId, "", r->startBeat + r->lengthBeats, t->id), mProject);
            repaint();
        }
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
    if (keyCode == juce::KeyPress::leftKey && !mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (t && r) {
            double nudge = mSnapCombo.getSelectedId() == 1 ? 4.0 : (mSnapCombo.getSelectedId() == 2 ? 1.0 : (mSnapCombo.getSelectedId() == 3 ? 0.25 : 1.0));
            mUndoStack.executeCommand(std::make_unique<MoveRegionCommand>(mActiveRegionId, t->id, std::max(0.0, r->startBeat - nudge)), mProject);
            repaint();
        }
        return true;
    }
    if (keyCode == juce::KeyPress::rightKey && !mActiveRegionId.empty()) {
        auto [t, r] = findRegion(mProject, mActiveRegionId);
        if (t && r) {
            double nudge = mSnapCombo.getSelectedId() == 1 ? 4.0 : (mSnapCombo.getSelectedId() == 2 ? 1.0 : (mSnapCombo.getSelectedId() == 3 ? 0.25 : 1.0));
            mUndoStack.executeCommand(std::make_unique<MoveRegionCommand>(mActiveRegionId, t->id, r->startBeat + nudge), mProject);
            repaint();
        }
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
        if (!mActiveRegionId.empty()) {
            mUndoStack.executeCommand(std::make_unique<DeleteRegionCommand>(mActiveRegionId), mProject);
            mActiveRegionId = ""; mActiveTrackId = ""; repaint();
            return true;
        }
        if (!mActiveTrackId.empty()) {
            mUndoStack.executeCommand(std::make_unique<DeleteTrackCommand>(mActiveTrackId), mProject);
            mActiveTrackId = ""; repaint();
            return true;
        }
    }
    if ((key.getModifiers().isCtrlDown() && (keyCode == 't' || keyCode == 'T')) || keyCode == '\\') {
        if (!mActiveRegionId.empty()) {
            auto [track, region] = findRegion(mProject, mActiveRegionId);
            double playhead = mEngine.getPlayheadBeats();
            if (region && playhead > region->startBeat && playhead < region->startBeat + region->lengthBeats) {
                mUndoStack.executeCommand(std::make_unique<SplitRegionCommand>(mActiveRegionId, playhead, ""), mProject);
                repaint();
                return true;
            }
        }
    }
    return false;
}

bool MainComponent::checkAndExitModes(int keyCode) {
    if (keyCode == juce::KeyPress::escapeKey) {
        bool handled = false;
        if (mHelpWindow != nullptr) { mHelpWindow.reset(); handled = true; }
        if (mPianoRollEditor && mPianoRollEditor->isVisible()) { showPianoRoll(false); handled = true; }
        if (mScissorsMode) {
            mScissorsMode = false;
            mScissorsButton.setToggleState(false, juce::dontSendNotification);
            mScissorsButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1f212a));
            handled = true;
        }
        if (mAutomationMode) { toggleAutomationMode(false); handled = true; }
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
    
    if (deviceIndex >= 0) {
        msgCopy.setChannel(deviceIndex + 1);
    }
    
    mMidiCollector.addMessageToQueue(msgCopy);
    
    if (!message.isActiveSense() && !message.isMidiClock()) {
        mMidiFlashTicks.store(5, std::memory_order_relaxed);
    }

    if (message.isNoteOn()) {
        mKeyboardState.noteOn(msgCopy.getChannel(), message.getNoteNumber(), message.getFloatVelocity());
        handleRecordNoteOn(message.getNoteNumber(), message.getFloatVelocity(), deviceIndex);
    } else if (message.isNoteOff()) {
        mKeyboardState.noteOff(msgCopy.getChannel(), message.getNoteNumber(), message.getFloatVelocity());
        handleRecordNoteOff(message.getNoteNumber(), deviceIndex);
    }
}

void MainComponent::mouseDown(const juce::MouseEvent& event) {
    grabKeyboardFocus();
    auto pos = event.position;

    // Check click on scrollbar
    float maxScroll = maxVerticalScroll();
    if (maxScroll > 0.0f) {
        float trackAreaTop = getTopBarHeight() + 30.0f;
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
            float startX = mTimelineTransform.getXForBeat(mProject.loopStart);
            float endX = mTimelineTransform.getXForBeat(mProject.loopEnd);
            const float handleEdgeMargin = 6.0f;

            mCycleDragStartBeat = mProject.loopStart;
            mCycleDragEndBeat = mProject.loopEnd;

            if (mProject.loopEnd > mProject.loopStart && pos.x >= startX - handleEdgeMargin && pos.x <= endX + handleEdgeMargin) {
                if (std::abs(pos.x - startX) <= handleEdgeMargin) {
                    mIsDraggingCycleStart = true;
                } else if (std::abs(pos.x - endX) <= handleEdgeMargin) {
                    mIsDraggingCycleEnd = true;
                } else {
                    // Click inside existing cycle region: drag middle to move, or click to toggle enable/disable
                    mIsDraggingCycleMove = true;
                    mCycleDragOffsetBeats = beat - mProject.loopStart;
                }
            } else {
                // Drag on empty ruler: create/set new cycle region
                mIsSettingCycleRegion = true;
                mCycleDragStartBeat = snapBeat(beat);
                mCycleDragEndBeat = mCycleDragStartBeat;
            }

            mIsScrubbingRuler = true;
            mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, beat), mProject);
            repaint();
            return;
        }
    }
    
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
        std::string activeParamId = getActiveAutomationParamId();
        // 1. Check if click hit an automation point
        for (size_t i = 0; i < mProject.tracks.size(); ++i) {
            auto& track = mProject.tracks[i];
            float yPos = yPosForTrackIndex(static_cast<int>(i));

            for (auto& lane : track.automationLanes) {
                if (lane.parameterId == activeParamId) {
                    for (auto& pt : lane.points) {
                        float px = mTimelineTransform.getXForBeat(pt.beat);
                        float py = getYForValue(pt.value, yPos, activeParamId);

                        float dx = pos.x - px;
                        float dy = pos.y - py;
                        if (dx * dx + dy * dy <= 64.0f) { // radius 8 pixels
                            mIsDraggingAutomationPoint = true;
                            mDragTrackId = track.id;
                            mDragParamId = activeParamId;
                            mDragPointId = pt.id;
                            mDragPointStartBeat = pt.beat;
                            mDragPointStartValue = pt.value;
                            mActiveTrackId = track.id;
                            repaint();
                            return;
                        }
                    }
                }
            }
        }
        
        // 2. Otherwise, check click on tracks (to select the track)
        auto* track = getTrackAtPosition(pos);
        if (track) {
            mActiveTrackId = track->id;
            mActiveRegionId = ""; // deselect region
            repaint();
            return;
        }
    } else {
        if (hitTestAndSelectRegion(pos, event)) {
            repaint();
        }
    }
}

void MainComponent::toggleRecording() {
    bool wasRecording = mEngine.isRecording();
    if (!wasRecording) {
        if (mLoopBrowserPanel != nullptr) {
            mLoopBrowserPanel->stopPreview();
        }
        bool anyArmed = false;
        for (const auto& track : mProject.tracks) {
            if (track.isArmed) {
                anyArmed = true;
                break;
            }
        }
        if (!anyArmed) {
            Track* activeTrack = nullptr;
            if (!mActiveTrackId.empty()) {
                for (auto& t : mProject.tracks) {
                    if (t.id == mActiveTrackId) {
                        activeTrack = &t;
                        break;
                    }
                }
            }
            if (activeTrack) {
                mUndoStack.executeCommand(std::make_unique<ArmTrackCommand>(activeTrack->id, true), mProject);
            } else if (!mProject.tracks.empty()) {
                mUndoStack.executeCommand(std::make_unique<ArmTrackCommand>(mProject.tracks[0].id, true), mProject);
            } else {
                auto addCmd = std::make_unique<AddTrackCommand>("", "", TrackType::Midi);
                auto* rawAddCmd = addCmd.get();
                mUndoStack.executeCommand(std::move(addCmd), mProject);
                std::string newTrackId = rawAddCmd->getCreatedId();
                if (!newTrackId.empty()) {
                    mUndoStack.executeCommand(std::make_unique<ArmTrackCommand>(newTrackId, true), mProject);
                    mActiveTrackId = newTrackId;
                }
            }
            repaint();
        }
    }
    
    mUndoStack.executeDirect(std::make_unique<ToggleRecordingCommand>(mEngine), mProject);
    
    if (wasRecording) {
        stopRecordingAndCommit();
    }
}

void MainComponent::stopRecordingAndCommit() {
    std::vector<AudioEngine::RecordedAudioFile> recordedAudioFiles;
    mEngine.stopAudioRecording(recordedAudioFiles);
    
    std::vector<RecordedMidiNote> recordedMidiNotes;
    mEngine.stopMidiRecording(recordedMidiNotes);
    
    if (!recordedMidiNotes.empty() || !recordedAudioFiles.empty()) {
        mUndoStack.executeCommand(std::make_unique<CommitRecordingCommand>(recordedMidiNotes, recordedAudioFiles, &mEngine), mProject);
    }
}

void MainComponent::handleRecordNoteOn(int pitch, float velocity, int sourceDeviceIndex) {
    mEngine.recordIncomingMidiMessage(juce::MidiMessage::noteOn(1, pitch, velocity), sourceDeviceIndex);
}

void MainComponent::handleRecordNoteOff(int pitch, int sourceDeviceIndex) {
    mEngine.recordIncomingMidiMessage(juce::MidiMessage::noteOff(1, pitch), sourceDeviceIndex);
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
    ctrl.volumeSlider = std::make_unique<juce::Slider>();
    ctrl.volumeSlider->setSliderStyle(juce::Slider::LinearVertical);
    ctrl.volumeSlider->setRange(-60.0, 6.0, 0.1);
    ctrl.volumeSlider->setValue(track.volumeDb, juce::dontSendNotification);
    ctrl.volumeSlider->addListener(this);
    ctrl.volumeSlider->setDoubleClickReturnValue(true, 0.0);
    ctrl.volumeSlider->setScrollWheelEnabled(true);
    ctrl.volumeSlider->setTooltip("Track volume (dB)");
    addAndMakeVisible(*ctrl.volumeSlider);
    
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

void MainComponent::createMuteSoloArmButtons(TrackMixerControls& ctrl, const Track& track) {
    ctrl.muteButton = std::make_unique<juce::TextButton>("M");
    ctrl.muteButton->setClickingTogglesState(true);
    ctrl.muteButton->setToggleState(track.isMuted, juce::dontSendNotification);
    ctrl.muteButton->addListener(this);
    addAndMakeVisible(*ctrl.muteButton);
    
    ctrl.soloButton = std::make_unique<juce::TextButton>("S");
    ctrl.soloButton->setClickingTogglesState(true);
    ctrl.soloButton->setToggleState(track.isSoloed, juce::dontSendNotification);
    ctrl.soloButton->addListener(this);
    addAndMakeVisible(*ctrl.soloButton);
    
    ctrl.armButton = std::make_unique<juce::TextButton>(juce::String::charToString(0x25cf));
    ctrl.armButton->setClickingTogglesState(true);
    ctrl.armButton->setToggleState(track.isArmed, juce::dontSendNotification);
    ctrl.armButton->setTooltip("Arm for recording");
    ctrl.armButton->setColour(juce::TextButton::buttonOnColourId, juce::Colours::red);
    ctrl.armButton->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    ctrl.armButton->setColour(juce::TextButton::buttonColourId, juce::Colour(0xff1f212a));
    ctrl.armButton->setColour(juce::TextButton::textColourOffId, juce::Colours::grey);
    ctrl.armButton->addListener(this);
    addAndMakeVisible(*ctrl.armButton);
}

void MainComponent::createInsertList(TrackMixerControls& ctrl, const Track& track) {
    ctrl.insertList = std::make_unique<InsertSlotListComponent>();
    ctrl.insertList->setInserts(track.inserts);

    std::string trackId = track.id;

    ctrl.insertList->onBypassToggled = [this, trackId](int slotIdx, bool nextBypass) {
        auto* t = findTrack(mProject, trackId);
        if (t != nullptr && slotIdx >= 0 && slotIdx < static_cast<int>(t->inserts.size())) {
            std::string fxId = t->inserts[static_cast<size_t>(slotIdx)].id;
            mUndoStack.executeCommand(std::make_unique<SetInsertEffectParameterCommand>(
                mEngine, trackId, fxId, "bypassed", nextBypass ? 1.0f : 0.0f
            ), mProject);
            syncMixerUiToState();
        }
    };

    ctrl.insertList->onRemoveClicked = [this, trackId](int slotIdx) {
        auto* t = findTrack(mProject, trackId);
        if (t != nullptr && slotIdx >= 0 && slotIdx < static_cast<int>(t->inserts.size())) {
            std::string fxId = t->inserts[static_cast<size_t>(slotIdx)].id;
            closePluginEditor(trackId, fxId);
            mUndoStack.executeCommand(std::make_unique<RemoveInsertEffectCommand>(
                mEngine, trackId, fxId
            ), mProject);
            syncMixerUiToState();
        }
    };

    ctrl.insertList->onSlotClicked = [this, trackId](int slotIdx) {
        auto* t = findTrack(mProject, trackId);
        if (t != nullptr && slotIdx >= 0 && slotIdx < static_cast<int>(t->inserts.size())) {
            const auto& fx = t->inserts[static_cast<size_t>(slotIdx)];
            if (fx.type == EffectType::VstPlugin) {
                openPluginEditor(trackId, fx.id);
            } else {
                openBuiltInInsertEditor(trackId, fx.id);
            }
        }
    };


    ctrl.insertList->onAddClicked = [this, trackId](juce::Component* target) {
        showInsertPickerMenu(trackId, target);
    };

    addAndMakeVisible(*ctrl.insertList);
}

void MainComponent::showInsertPickerMenu(const std::string& trackId, juce::Component* targetComponent) {
    juce::PopupMenu menu;
    menu.addSectionHeader("Built-in Effects");
    menu.addItem(1, "EQ");
    menu.addItem(2, "Compressor");
    menu.addItem(3, "Reverb");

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
            menu.addItem(static_cast<int>(10 + i), juce::String(vstEffects[i].name));
        }
    }

    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(targetComponent), [this, trackId, vstEffects](int result) {
        if (result <= 0) return;

        InsertEffect fx;
        if (result == 1) {
            fx = InsertEffect{"fx_eq", EffectType::EQ, {{"hp_freq", 80.0f}, {"hp_q", 0.707f}, {"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}};
        } else if (result == 2) {
            fx = InsertEffect{"fx_comp", EffectType::Compressor, {{"threshold", -20.0f}, {"ratio", 4.0f}, {"attack", 10.0f}, {"release", 100.0f}}};
        } else if (result == 3) {
            fx = InsertEffect{"fx_verb", EffectType::Reverb, {{"room_size", 0.5f}, {"damping", 0.5f}, {"wet_level", 0.33f}, {"dry_level", 0.4f}, {"width", 1.0f}}};
        } else if (result >= 10) {
            size_t idx = static_cast<size_t>(result - 10);
            if (idx < vstEffects.size()) {
                fx.type = EffectType::VstPlugin;
                fx.pluginName = vstEffects[idx].name;
                fx.pluginPath = vstEffects[idx].path;
            }
        }

        if (!fx.id.empty() || fx.type == EffectType::VstPlugin) {
            mUndoStack.executeCommand(std::make_unique<AddInsertEffectCommand>(
                mEngine, trackId, fx
            ), mProject);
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
    mTrackMixerControls.clear();
    for (const auto& track : mProject.tracks) {
        TrackMixerControls ctrl;
        ctrl.trackId = track.id;
        createVolumePanSliders(ctrl, track);
        createMuteSoloArmButtons(ctrl, track);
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
}

void MainComponent::wireTrackHeaderVolumeCallbacks(TrackHeaderComponent& tile, const std::string& trackId) {
    tile.onVolumeDragStarted = [this, trackId](float db) {
        mActiveHeaderConsoleDragTrackId = trackId;
        mActiveHeaderConsoleDragStartValue = db;
        mIsDraggingHeaderConsoleFader = true;
    };
    tile.onVolumeDragEnded = [this, trackId](float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == trackId) {
            mIsDraggingHeaderConsoleFader = false;
            if (auto* t = findTrack(mProject, trackId)) {
                t->volumeDb = mActiveHeaderConsoleDragStartValue;
                mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(trackId, db), mProject);
            }
        }
    };
    tile.onVolumeChanged = [this, trackId](float db) {
        if (mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == trackId) {
            if (auto* t = findTrack(mProject, trackId)) {
                t->volumeDb = db;
                syncEngineTracks(mProject, mEngine);
            }
        } else {
            mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(trackId, db), mProject);
        }
    };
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

}

// Rebuild/refresh the left-column tiles to match mProject.tracks and stack them
// top-to-bottom at each track's rowHeight in CONTENT coordinates (no scroll
// term). The viewport then applies mVerticalScrollY, so each tile lands on
// screen at exactly yPosForTrackIndex(i) -- pixel-aligned with its arrange row.
void MainComponent::syncTrackHeaders() {
    if (trackHeadersListChanged()) {
        mTrackHeaders.clear();
        for (const auto& track : mProject.tracks) {
            auto tile = std::make_unique<TrackHeaderComponent>();
            wireTrackHeaderCallbacks(*tile, track.id);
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
        if (!mActiveTrackId.empty()) {
            auto* track = findTrack(mProject, mActiveTrackId);
            if (track && track->type == TrackType::Drummer) {
                std::string rId = "";
                double spanBeats = 8.0;
                if (!track->regions.empty()) {
                    rId = track->regions[0].id;
                    spanBeats = track->regions[0].lengthBeats;
                }
                bool isFill = (button == &mDrummerFillButton);
                mUndoStack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>(&mEngine, track->id, rId, 0.0, spanBeats, isFill), mProject);
                repaint();
            }
        }
        return;
    }
    for (const auto& ctrl : mTrackMixerControls) {
        if (button == ctrl.muteButton.get()) {
            mUndoStack.executeCommand(std::make_unique<ToggleMuteCommand>(ctrl.trackId), mProject);
            return;
        }
        if (button == ctrl.soloButton.get()) {
            mUndoStack.executeCommand(std::make_unique<ToggleSoloCommand>(ctrl.trackId), mProject);
            return;
        }
        if (button == ctrl.armButton.get()) {
            bool currentArm = false;
            if (auto* track = findTrack(mProject, ctrl.trackId)) currentArm = track->isArmed;
            mUndoStack.executeCommand(std::make_unique<ArmTrackCommand>(ctrl.trackId, !currentArm), mProject);
            return;
        }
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
            float intensity = static_cast<float>(mDrummerIntensitySlider.getValue());
            float complexity = static_cast<float>(mDrummerComplexitySlider.getValue());
            mUndoStack.executeCommand(std::make_unique<SetDrummerTrackParamsCommand>(&mEngine, track->id, track->drummerStyle, intensity, complexity), mProject);
            repaint();
        }
    }
    for (auto& ctrl : mTrackMixerControls) {
        if (slider == ctrl.volumeSlider.get()) {
            if (auto* track = findTrack(mProject, ctrl.trackId)) {
                if (mActiveDraggingSlider == slider) {
                    track->volumeDb = static_cast<float>(slider->getValue());
                    syncEngineTracks(mProject, mEngine);
                } else {
                    mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(ctrl.trackId, static_cast<float>(slider->getValue())), mProject);
                }
            }
        }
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
            std::string style = "rock";
            if (sel >= 1 && sel <= static_cast<int>(styles.size())) {
                style = styles[sel - 1].id;
            }
            mUndoStack.executeCommand(std::make_unique<SetDrummerTrackParamsCommand>(&mEngine, track->id, style, track->drummerIntensity, track->drummerComplexity), mProject);
            repaint();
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
        if (keyCode == 'm' || keyCode == 'M') {
            triggerExportMidiCommand();
            return true;
        }
        if (keyCode == 'x' || keyCode == 'X') {
            triggerExportMusicXmlCommand();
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
    closeAllPluginEditors();
    mUndoStack.executeCommand(std::make_unique<NewProjectCommand>(), mProject);
    mUndoStack.clear();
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
        createNewProject();
        if (templateName != "Empty Project") {
            juce::File templateFile = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates").getChildFile(templateName + ".json");
            if (!templateFile.existsAsFile()) {
                templateFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("templates").getChildFile(templateName + ".json");
            }
            if (templateFile.existsAsFile()) {
                auto cmd = std::make_unique<LoadProjectCommand>(templateFile.getFullPathName().toStdString(), &mEngine);
                mUndoStack.executeCommand(std::move(cmd), mProject);
                mUndoStack.clear();
            }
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

void MainComponent::openProject() {
    askToSaveChanges([this](bool proceed) {
        if (!proceed) return;
        
        mFileChooser = std::make_unique<juce::FileChooser>(
            "Open Project...",
            juce::File::getSpecialLocation(juce::File::userHomeDirectory),
            "*.json"
        );
        mFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this](const juce::FileChooser& fc) {
                juce::File file = fc.getResult();
                if (file.existsAsFile()) {
                    loadProjectFromFile(file);
                }
            });
    });
}

void MainComponent::openProjectFile(const std::string& path) {
    juce::File file(path);
    if (file.existsAsFile()) {
        loadProjectFromFile(file);
    } else {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "File Not Found",
            "The project file no longer exists: '" + juce::String(path) + "'.",
            "OK"
        );
        mRecentFiles.removeString(juce::String(path));
        juce::File f = getRecentFilesFile();
        f.getParentDirectory().createDirectory();
        f.replaceWithText(mRecentFiles.joinIntoString("\n"));
    }
}

bool MainComponent::saveProject() {
    if (mCurrentProjectPath.empty()) {
        return saveProjectAs();
    }
    
    SaveProjectCommand cmd(mCurrentProjectPath);
    if (cmd.execute(mProject)) {
        mUndoStack.setHasUnsavedChanges(false);
        updateRecentFiles(mCurrentProjectPath);
        juce::File autoSaveFile(mCurrentProjectPath + ".tocco.autosave");
        if (autoSaveFile.existsAsFile()) autoSaveFile.deleteFile();
        return true;
    }
    return false;
}

bool MainComponent::saveProjectAs() {
    mFileChooser = std::make_unique<juce::FileChooser>(
        "Save Project...",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.json"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File file = fc.getResult();
            if (file.getFullPathName().isNotEmpty()) {
                mCurrentProjectPath = file.getFullPathName().toStdString();
                mProject.projectFilePath = mCurrentProjectPath;
                saveProject();
            }
        });
    return true;
}

void MainComponent::triggerExit() {
    askToSaveChanges([](bool proceed) {
        if (proceed) {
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

void MainComponent::loadProjectFromFile(const juce::File& file) {
    closeAllPluginEditors();
    // Route the actual load through the SAME command the MCP path uses, so GUI

    // Open and AI load run identical parse/validate/assign logic and can never
    // drift apart (defect D4, command-first parity). The command validates
    // plugins against the scanned list, sets projectFilePath, and (via
    // shouldClearUndoHistory) resets the undo stack. The GUI-only steps --
    // engine sync, UI reset, recent files -- stay here.
    auto cmd = std::make_unique<LoadProjectCommand>(file.getFullPathName().toStdString(), &mEngine);
    if (!mUndoStack.executeCommand(std::move(cmd), mProject)) {
        showCopyableErrorAlert("Could Not Load Project", juce::String(mUndoStack.getLastErrorMsg()));
        return;
    }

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
                if (line.isNotEmpty()) {
                    mRecentFiles.add(line);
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
    juce::String jpath(path);
    mRecentFiles.removeString(jpath);
    mRecentFiles.insert(0, jpath);
    while (mRecentFiles.size() > 5) {
        mRecentFiles.remove(5);
    }
    
    juce::File f = getRecentFilesFile();
    f.getParentDirectory().createDirectory();
    f.replaceWithText(mRecentFiles.joinIntoString("\n"));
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
                        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
                        "*.json"
                    );
                    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
                        [this, continuation](const juce::FileChooser& fc) {
                            juce::File file = fc.getResult();
                            if (file.getFullPathName().isNotEmpty()) {
                                mCurrentProjectPath = file.getFullPathName().toStdString();
                                mProject.projectFilePath = mCurrentProjectPath;
                                if (saveProject()) {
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
                auto* cmdPtr = cmd.get();
                if (executeCommandWithGUIFeedback(std::move(cmd))) {
                    mActiveTrackId = cmdPtr->getResolvedTrackId();
                    mActiveRegionId = cmdPtr->getCreatedId();
                } else {
                    juce::String errMsg = mUndoStack.getLastErrorMsg();
                    if (errMsg.isEmpty()) errMsg = "Failed to import MIDI file.";
                    juce::AlertWindow::showMessageBoxAsync(
                        juce::AlertWindow::WarningIcon,
                        "Import Failed",
                        errMsg,
                        "OK"
                    );
                }
                resized();
                repaint();
            })
        );
    } else if (!isMidi) {
        double detectedBpm = 0.0;
        std::string questionText = "";
        MusiqueBox::LoopBpmDecision decision = MusiqueBox::ImportAudioFileCommand::getBpmDecision(mProject.bpm, file.getFileNameWithoutExtension().toStdString(), 0.0, "", detectedBpm, questionText);
        if (decision == MusiqueBox::LoopBpmDecision::question_pending) {
            juce::AlertWindow::showOkCancelBox(
                juce::AlertWindow::QuestionIcon,
                "Auto-tempo Matching",
                juce::String(questionText),
                "Yes (Stretch)",
                "No (Play at native speed)",
                this,
                juce::ModalCallbackFunction::create([this, filePath, startBeat, trackId, isMidi, trackName, detectedBpm](int result) {
                    double finalBpm = (result == 1) ? detectedBpm : mProject.bpm;
                    auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, "", finalBpm);
                    auto* cmdPtr = cmd.get();
                    if (executeCommandWithGUIFeedback(std::move(cmd))) {
                        mActiveTrackId = cmdPtr->getResolvedTrackId();
                        mActiveRegionId = cmdPtr->getCreatedId();
                    } else {
                        juce::String errMsg = mUndoStack.getLastErrorMsg();
                        if (errMsg.isEmpty()) errMsg = "Failed to import file.";
                        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Import Failed", errMsg, "OK");
                    }
                    resized();
                    repaint();
                })
            );
        } else {
            auto cmd = std::make_unique<ImportFileCompositeCommand>(filePath, startBeat, trackId, isMidi, trackName, &mEngine, "", mProject.bpm);
            auto* cmdPtr = cmd.get();
            if (executeCommandWithGUIFeedback(std::move(cmd))) {
                mActiveTrackId = cmdPtr->getResolvedTrackId();
                mActiveRegionId = cmdPtr->getCreatedId();
            } else {
                juce::String errMsg = mUndoStack.getLastErrorMsg();
                if (errMsg.isEmpty()) errMsg = "Failed to import file.";
                juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "Import Failed", errMsg, "OK");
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
        auto* cmdPtr = cmd.get();
        if (executeCommandWithGUIFeedback(std::move(cmd))) {
            mActiveTrackId = cmdPtr->getResolvedTrackId();
            mActiveRegionId = cmdPtr->getCreatedId();
        } else {
            juce::String errMsg = mUndoStack.getLastErrorMsg();
            if (errMsg.isEmpty()) errMsg = "Failed to import file. Ensure it is a valid, uncorrupted audio or MIDI file.";
            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::WarningIcon,
                "Import Failed",
                errMsg,
                "OK"
            );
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
        
        bool isBar = (std::fmod(beat, 4.0) == 0.0);
        g.setColour(f.line.withAlpha(isBar ? 0.9f : 0.45f));
        g.drawVerticalLine(static_cast<int>(x), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 30));

        // README ruler numbers: mono, 600 weight — bar numbers in ink, beat
        // subdivisions dimmer.
        g.setColour(isBar ? f.ink : f.ink.withAlpha(0.55f));
        g.setFont(juce::Font(juce::Font::getDefaultMonospacedFontName(), 10.0f, juce::Font::bold));
        juce::String txt = isBar ? juce::String(static_cast<int>(beat / 4.0) + 1) : juce::String(beat, 1);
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
            g.fillRect(cx1, static_cast<float>(topBarHeight), cx2 - cx1, 30.0f);
            g.setColour(cycleCol);
            g.drawHorizontalLine(topBarHeight + 1, cx1, cx2);
            g.drawHorizontalLine(topBarHeight + 29, cx1, cx2);
            g.drawVerticalLine(static_cast<int>(cx1), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 30));
            g.drawVerticalLine(static_cast<int>(cx2), static_cast<float>(topBarHeight), static_cast<float>(topBarHeight + 30));
        }
    }

    drawRulerTicks(g, topBarHeight, timelineStartX, maxTimelineWidth);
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

    for (double beat = std::floor(startBeat); beat <= maxBeats; beat += beatSpacing) {
        float x = mTimelineTransform.getXForBeat(beat);
        if (x >= timelineStartX && x <= maxTimelineWidth) {
            bool isBar = (std::fmod(beat, 4.0) == 0.0);
            // README arrange gridlines: bar lines white @5.5%, beats white @4%.
            g.setColour(juce::Colours::white.withAlpha(isBar ? 0.055f : 0.04f));
            g.drawVerticalLine(static_cast<int>(x), tracksTop, tracksBottom);
        }
    }
}

void MainComponent::mouseDrag(const juce::MouseEvent& event) {
    auto pos = event.position;
    if (mIsDraggingScrollbar) {
        float maxScroll = maxVerticalScroll();
        if (maxScroll > 0.0f) {
            float trackAreaTop = getTopBarHeight() + 30.0f;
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
        auto* track = findTrack(mProject, mDragTrackId);
        if (track) {
            int trackIndex = -1;
            for (size_t i = 0; i < mProject.tracks.size(); ++i) {
                if (mProject.tracks[i].id == mDragTrackId) {
                    trackIndex = static_cast<int>(i);
                    break;
                }
            }
            if (trackIndex != -1) {
                float yPos = yPosForTrackIndex(trackIndex);
                double mouseBeat = getBeatForX(pos.x);
                double newBeat = std::max(0.0, snapBeat(mouseBeat));
                float newVal = getValueForY(pos.y, yPos, mDragParamId);
                
                for (auto& lane : track->automationLanes) {
                    if (lane.parameterId == mDragParamId) {
                        for (auto& pt : lane.points) {
                            if (pt.id == mDragPointId) {
                                pt.beat = newBeat;
                                pt.value = newVal;
                                break;
                            }
                        }
                        std::sort(lane.points.begin(), lane.points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
                            return a.beat < b.beat;
                        });
                        break;
                    }
                }
            }
        }
        repaint();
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
    mIsDraggingScrollbar = false;
    auto pos = event.position;
    mIsScrubbingRuler = false;
    if (mIsDraggingAutomationPoint) {
        mIsDraggingAutomationPoint = false;
        auto* track = findTrack(mProject, mDragTrackId);
        if (track) {
            int trackIndex = -1;
            for (size_t i = 0; i < mProject.tracks.size(); ++i) {
                if (mProject.tracks[i].id == mDragTrackId) {
                    trackIndex = static_cast<int>(i);
                    break;
                }
            }
            if (trackIndex != -1) {
                float yPos = yPosForTrackIndex(trackIndex);
                double mouseBeat = getBeatForX(pos.x);
                double finalBeat = std::max(0.0, snapBeat(mouseBeat));
                float finalVal = getValueForY(pos.y, yPos, mDragParamId);
                
                // Restore point to start values so command can save old state for undo
                for (auto& lane : track->automationLanes) {
                    if (lane.parameterId == mDragParamId) {
                        for (auto& pt : lane.points) {
                            if (pt.id == mDragPointId) {
                                pt.beat = mDragPointStartBeat;
                                pt.value = mDragPointStartValue;
                                break;
                            }
                        }
                        std::sort(lane.points.begin(), lane.points.end(), [](const AutomationPoint& a, const AutomationPoint& b) {
                            return a.beat < b.beat;
                        });
                        break;
                    }
                }
                
                mUndoStack.executeCommand(std::make_unique<MoveAutomationPointCommand>(
                    mDragTrackId, mDragParamId, mDragPointId, finalBeat, finalVal), mProject);
            }
        }
        repaint();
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
    } else if (mIsSettingCycleRegion || mIsDraggingCycleStart || mIsDraggingCycleEnd || mIsDraggingCycleMove) {
        bool wasSetting = mIsSettingCycleRegion;
        bool wasDraggingStart = mIsDraggingCycleStart;
        bool wasDraggingEnd = mIsDraggingCycleEnd;
        bool wasDraggingMove = mIsDraggingCycleMove;

        mIsSettingCycleRegion = false;
        mIsDraggingCycleStart = false;
        mIsDraggingCycleEnd = false;
        mIsDraggingCycleMove = false;

        double finalStart = mProject.loopStart;
        double finalEnd = mProject.loopEnd;

        // Restore start state so the command execute() can capture old state cleanly for undo
        mProject.loopStart = mCycleDragStartBeat;
        mProject.loopEnd = mCycleDragEndBeat;

        if (wasSetting && (finalEnd - finalStart < 0.25)) {
            // Clicked without dragging: toggle enable/disable cycle
            mUndoStack.executeCommand(std::make_unique<SetCycleEnabledCommand>(!mProject.loopActive, &mEngine), mProject);
        } else if (wasDraggingMove && (finalStart == mCycleDragStartBeat && finalEnd == mCycleDragEndBeat)) {
            // Clicked inside cycle without dragging: toggle enable/disable cycle
            mUndoStack.executeCommand(std::make_unique<SetCycleEnabledCommand>(!mProject.loopActive, &mEngine), mProject);
        } else if ((wasSetting || wasDraggingStart || wasDraggingEnd || wasDraggingMove) && finalEnd > finalStart) {
            mUndoStack.executeCommand(std::make_unique<SetCycleRegionCommand>(finalStart, finalEnd, &mEngine), mProject);
        }
        repaint();
    }
}

void MainComponent::mouseMove(const juce::MouseEvent& event) {
    auto pos = event.position;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    if (trackIndexForResizeHandle(pos) >= 0) {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        return;
    }
    if (mAutomationMode) {
        std::string activeParamId = getActiveAutomationParamId();
        for (size_t i = 0; i < mProject.tracks.size(); ++i) {
            const auto& track = mProject.tracks[i];
            float yPos = yPosForTrackIndex(static_cast<int>(i));
            for (const auto& lane : track.automationLanes) {
                if (lane.parameterId == activeParamId) {
                    for (const auto& pt : lane.points) {
                        float px = mTimelineTransform.getXForBeat(pt.beat);
                        float py = getYForValue(pt.value, yPos, activeParamId);
                        float dx = pos.x - px;
                        float dy = pos.y - py;
                        if (dx * dx + dy * dy <= 64.0f) {
                            setMouseCursor(juce::MouseCursor::PointingHandCursor);
                            return;
                        }
                    }
                }
            }
        }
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

double MainComponent::snapBeat(double beat) const {
    int idx = mSnapCombo.getSelectedId();
    if (idx == 1) return std::round(beat / 4.0) * 4.0;
    if (idx == 2) return std::round(beat);
    if (idx == 3) return std::round(beat * 4.0) / 4.0;
    if (idx == 4) return std::round(beat * 8.0) / 8.0;
    if (idx == 5) return std::round(beat * 16.0) / 16.0;
    if (idx == 6) return std::round(beat * 3.0) / 3.0;
    return beat;
}

// Sums the row heights of every track before `index` (plus the fixed 80px
// header/ruler offset and the current scroll offset) to find where that
// track's row begins on screen. Tracks have variable, user-resizable
// heights (Phase 6 polish), so this replaces the old fixed `index * 45`.
float MainComponent::yPosForTrackIndex(int index) const {
    float y = getTopBarHeight() + 30.0f - mVerticalScrollY;
    int count = std::min(index, static_cast<int>(mProject.tracks.size()));
    for (int i = 0; i < count; ++i) {
        y += mProject.tracks[static_cast<size_t>(i)].rowHeight;
    }
    return y;
}

int MainComponent::trackIndexForMouseY(float mouseY) const {
    float y = getTopBarHeight() + 30.0f - mVerticalScrollY;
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
        visibleHeight = std::max(0.0f, static_cast<float>(getHeight()) - (getTopBarHeight() + 30.0f));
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
    float y = getTopBarHeight() + 30.0f - mVerticalScrollY;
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
    if (pos.y < (getTopBarHeight() + 30.0f) || pos.x < arrangeLeftX()) return nullptr;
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
            mActiveTrackId = track.id;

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

            if (event.mods.isPopupMenu()) {
                showRegionContextMenu(r, track, pos);
                return true;
            }
            if (mScissorsMode) {
                mUndoStack.executeCommand(std::make_unique<SplitRegionCommand>(r.id, clickBeat, ""), mProject);
                return true;
            }
            if (!mAutomationMode && startRegionEditHandleDrag(track, r, pos, rx, rw)) {
                return true;
            }
            startRegionDragOrTrim(track, r, clickBeat, pos.x - rx);
            return true;
        }
    }
    mActiveRegionId = "";
    mActiveTrackId = track.id;
    if (event.mods.isPopupMenu()) {
        showEmptySpaceContextMenu(track, clickBeat);
        return true;
    }
    if (event.getNumberOfClicks() == 2 && track.type == TrackType::Midi) {
        double snapBeatVal = snapBeat(clickBeat);
        mUndoStack.executeCommand(std::make_unique<CreateMidiRegionCommand>(track.id, snapBeatVal, 4.0, ""), mProject);
        return true;
    }
    if (clickBeat >= 0.0) {
        mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, clickBeat), mProject);
    }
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
    mActiveTrackId = track.id;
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

void MainComponent::startRegionDragOrTrim(Track& track, Region& r, double clickBeat, float clickOffsetPixels) {
    mActiveRegionId = r.id;
    mActiveTrackId = track.id;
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
        mIsTrimmingLeft = true;
    } else if (clickOffsetPixels >= rw - 8.0f) {
        mIsTrimmingRight = true;
    } else {
        mIsDraggingRegion = true;
    }
}

void MainComponent::handleDragScrubbingRuler(juce::Point<float> pos) {
    double beat = getBeatForX(pos.x);
    if (beat < 0.0) return;

    if (mIsSettingCycleRegion) {
        double currentBeat = snapBeat(beat);
        double s = std::min(mCycleDragStartBeat, currentBeat);
        double e = std::max(mCycleDragStartBeat, currentBeat);
        if (e - s >= 0.25) {
            mProject.loopStart = s;
            mProject.loopEnd = e;
            mProject.loopActive = true;
            mEngine.setCycleRegion(s, e);
            mEngine.setCycleEnabled(true);
        }
    } else if (mIsDraggingCycleStart) {
        double newStart = snapBeat(beat);
        if (newStart < mProject.loopEnd - 0.25) {
            mProject.loopStart = std::max(0.0, newStart);
            mEngine.setCycleRegion(mProject.loopStart, mProject.loopEnd);
        }
    } else if (mIsDraggingCycleEnd) {
        double newEnd = snapBeat(beat);
        if (newEnd > mProject.loopStart + 0.25) {
            mProject.loopEnd = std::min(4000.0, newEnd);
            mEngine.setCycleRegion(mProject.loopStart, mProject.loopEnd);
        }
    } else if (mIsDraggingCycleMove) {
        double length = mCycleDragEndBeat - mCycleDragStartBeat;
        double newStart = snapBeat(beat - mCycleDragOffsetBeats);
        newStart = std::max(0.0, newStart);
        mProject.loopStart = newStart;
        mProject.loopEnd = newStart + length;
        mEngine.setCycleRegion(mProject.loopStart, mProject.loopEnd);
    }
    mUndoStack.executeDirect(std::make_unique<TransportSeekCommand>(mEngine, beat), mProject);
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
        if (region->type == RegionType::Midi) {
            for (auto& n : region->midiNotes) n.startBeat -= shift;
        } else {
            region->clipStartBeat += shift;
        }
    }
    repaint();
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
    restoreRegionToStartState();
    double snappedStartBeat = std::max(0.0, snapBeat(getBeatForX(pos.x) - mDragOffsetBeats));
    auto* targetTrack = getTrackAtPosition(pos);
    if (!targetTrack) return;
    if (isCtrlDown) {
        if (isCompatible(targetTrack->type, mDragStartRegionState.type)) {
            mUndoStack.executeCommand(std::make_unique<DuplicateRegionCommand>(mDragRegionId, "", snappedStartBeat, targetTrack->id), mProject);
        }
    } else {
        if (isCompatible(targetTrack->type, mDragStartRegionState.type)) {
            mUndoStack.executeCommand(std::make_unique<MoveRegionCommand>(mDragRegionId, targetTrack->id, snappedStartBeat), mProject);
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
    mUndoStack.executeCommand(std::make_unique<TrimRegionCommand>(mDragRegionId, snappedStartBeat, endBeat), mProject);
    repaint();
}

void MainComponent::handleMouseUpTrimmingRight(juce::Point<float> pos) {
    mIsTrimmingRight = false;
    restoreRegionToStartState();
    double snappedEndBeat = snapBeat(getBeatForX(pos.x));
    if (snappedEndBeat <= mDragStartBeat) snappedEndBeat = mDragStartBeat + 0.25;
    mUndoStack.executeCommand(std::make_unique<TrimRegionCommand>(mDragRegionId, mDragStartBeat, snappedEndBeat), mProject);
    repaint();
}

void MainComponent::handleMouseUpFadeIn() {
    mIsDraggingFadeIn = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double newFadeIn = region->fadeInBeats;
    *region = mDragStartRegionState;
    mUndoStack.executeCommand(std::make_unique<SetAudioRegionFadesCommand>(mDragRegionId, newFadeIn, region->fadeOutBeats), mProject);
    repaint();
}

void MainComponent::handleMouseUpFadeOut() {
    mIsDraggingFadeOut = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    double newFadeOut = region->fadeOutBeats;
    *region = mDragStartRegionState;
    mUndoStack.executeCommand(std::make_unique<SetAudioRegionFadesCommand>(mDragRegionId, region->fadeInBeats, newFadeOut), mProject);
    repaint();
}

void MainComponent::handleMouseUpRegionGain() {
    mIsDraggingRegionGain = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    float newGain = region->gain;
    *region = mDragStartRegionState;
    mUndoStack.executeCommand(std::make_unique<SetAudioRegionGainCommand>(mDragRegionId, newGain), mProject);
    repaint();
}

void MainComponent::handleMouseUpLoopHandle() {
    mIsDraggingLoopHandle = false;
    auto [track, region] = findRegion(mProject, mDragRegionId);
    if (!region) return;
    bool newLoopEnabled = region->loopEnabled;
    double newLoopLength = region->loopLengthBeats;
    *region = mDragStartRegionState;
    mUndoStack.executeCommand(std::make_unique<SetRegionLoopCommand>(mDragRegionId, newLoopEnabled, newLoopLength), mProject);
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
        if (slider == ctrl.volumeSlider.get()) {
            if (auto* t = findTrack(mProject, ctrl.trackId)) {
                mActiveDraggingSlider = slider;
                mSliderStartValue = t->volumeDb;
                break;
            }
        }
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
            mUndoStack.executeCommand(std::make_unique<SetTempoCommand>(mEngine, finalBpm), mProject);
        } else if (slider == &mMasterVolumeSlider) {
            float finalVal = static_cast<float>(slider->getValue());
            mProject.masterVolumeDb = static_cast<float>(mSliderStartValue);
            mUndoStack.executeCommand(std::make_unique<SetMasterVolumeCommand>(mEngine, finalVal), mProject);
        }
        for (auto& ctrl : mTrackMixerControls) {
            if (slider == ctrl.volumeSlider.get()) {
                if (auto* t = findTrack(mProject, ctrl.trackId)) {
                    float finalVal = static_cast<float>(slider->getValue());
                    t->volumeDb = static_cast<float>(mSliderStartValue);
                    mUndoStack.executeCommand(std::make_unique<SetVolumeCommand>(t->id, finalVal), mProject);
                    break;
                }
            }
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

        bool isDrummer = (track->type == TrackType::Drummer);
        mDrummerStyleCombo.setVisible(isDrummer);
        mDrummerStyleLabel.setVisible(isDrummer);
        mDrummerIntensitySlider.setVisible(isDrummer);
        mDrummerIntensityLabel.setVisible(isDrummer);
        mDrummerComplexitySlider.setVisible(isDrummer);
        mDrummerComplexityLabel.setVisible(isDrummer);
        mDrummerFillButton.setVisible(isDrummer);
        mDrummerGenerateButton.setVisible(isDrummer);
        bool showWarning = isDrummer && (mProject.timeSignatureNumerator != 4 || mProject.timeSignatureDenominator != 4);
        mDrummerMeterWarningLabel.setVisible(showWarning);

        if (isDrummer) {
            auto styles = DrummerPatternEngine::getAvailableStyles();
            int styleId = 1;
            for (size_t i = 0; i < styles.size(); ++i) {
                if (styles[i].id == track->drummerStyle) {
                    styleId = static_cast<int>(i + 1);
                    break;
                }
            }
            mDrummerStyleCombo.setSelectedId(styleId, juce::dontSendNotification);
            mDrummerIntensitySlider.setValue(track->drummerIntensity, juce::dontSendNotification);
            mDrummerComplexitySlider.setValue(track->drummerComplexity, juce::dontSendNotification);
        }
    } else {
        if (!mLastActiveTrackId.empty()) {
            mLastActiveTrackId = "";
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

    // Review fix (fix wave 1): layoutMixerPanelPerTrack previously only ran
    // from layoutWidgets()/resized(), so a selection that didn't happen to
    // trip the trackChanged-driven layoutWidgets() call above could leave the
    // docked Mixer panel's per-track pan/insert/input routing controls wired
    // to a stale track -- editing them would edit the wrong track. Re-run it
    // directly here, every time the selection is (re)synced, so the panel's
    // per-track controls always follow mActiveTrackId. Also wire the
    // panel header (setTrack/clearTrack) so the user can see whose controls
    // these are -- these were built in Task 6 but never called.
    if (mMixerPanel) {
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

void MainComponent::updateAutomationParamCombo() {
    std::string currentParamId = getActiveAutomationParamId();
    mAutomationParamCombo.clear(juce::dontSendNotification);

    mAutomationParamCombo.addItem("Volume", 1);
    mAutomationParamCombo.addItem("Pan", 2);

    int nextId = 3;
    Track* activeTrack = findTrack(mProject, mActiveTrackId);
    if (activeTrack != nullptr) {
        for (const auto& fx : activeTrack->inserts) {
            std::string fxName;
            if (fx.type == EffectType::EQ) fxName = "EQ";
            else if (fx.type == EffectType::Compressor) fxName = "Comp";
            else if (fx.type == EffectType::Reverb) fxName = "Reverb";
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

    if (mAutomationParamCombo.getSelectedId() == 0) {
        mAutomationParamCombo.setSelectedId(1, juce::dontSendNotification);
    }
}

std::string MainComponent::getActiveAutomationParamId() const {
    int selectedId = mAutomationParamCombo.getSelectedId();
    if (selectedId == 1) return "volume";
    if (selectedId == 2) return "pan";

    int nextId = 3;
    Track* activeTrack = findTrack(mProject, mActiveTrackId);
    if (activeTrack != nullptr) {
        for (const auto& fx : activeTrack->inserts) {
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
                }
            });
        });
        mHelpWindow->setContentOwned(new HelpContentComponent(), true);
        mHelpWindow->centreWithSize(600, 500);
        mHelpWindow->setVisible(true);
        mHelpWindow->toFront(true);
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
            window->setContentOwned(editor, true);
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

    Track* track = findTrack(mProject, trackId);
    if (!track) return;

    const InsertEffect* fxPtr = nullptr;
    for (const auto& fx : track->inserts) {
        if (fx.id == insertId) {
            fxPtr = &fx;
            break;
        }
    }
    if (!fxPtr) return;

    std::string displayName;
    if (fxPtr->type == EffectType::EQ) displayName = "EQ - " + track->name;
    else if (fxPtr->type == EffectType::Compressor) displayName = "Compressor - " + track->name;
    else if (fxPtr->type == EffectType::Reverb) displayName = "Reverb - " + track->name;
    else displayName = "Effect - " + track->name;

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

void MainComponent::toggleScoreView() {
    if (!mScoreView) {
        mScoreView = std::make_unique<ScoreView>(mProject, [this] { toggleScoreView(); });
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
    // UX1: Auto-hide the 280px docked panel below 900px window width.
    if (getWidth() < 900) return false;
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
    mManualLatencyLabel.setVisible(bottomVisible);
    mManualLatencySlider.setVisible(bottomVisible);
    mVoiceLabel.setVisible(bottomVisible);
    mVoiceCombo.setVisible(bottomVisible);
    mPlayheadLabel.setVisible(bottomVisible);
    mTempoSlider.setVisible(bottomVisible);
    mTempoLabel.setVisible(bottomVisible);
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
        if (ctrl.volumeSlider) ctrl.volumeSlider->setVisible(false);
        if (ctrl.muteButton) ctrl.muteButton->setVisible(false);
        if (ctrl.soloButton) ctrl.soloButton->setVisible(false);
        if (ctrl.armButton) ctrl.armButton->setVisible(false);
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
    int bannerY = static_cast<int>(getTopBarHeight() + 30.0f);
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
    juce::String text = "Keys: ";
    if (mMusicalTypingActive) {
        text += "On (Oct " + juce::String(mBaseOctave) + ")";
    } else {
        text += "Off";
    }
    mMusicalTypingButton.setButtonText(text);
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
    menu.addItem(3, "Paste", mClipboardHasData && isCompatible(track.type, mClipboardRegion.type));
    menu.addItem(4, "Duplicate");
    menu.addItem(5, "Delete");
    menu.addItem(6, "Split at Playhead");
    menu.addItem(7, "Rename...");
    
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
    } else if (r.type == RegionType::Audio && r.loopOriginalBpm > 0.0) {
        menu.addSeparator();
        menu.addItem(11, "Clear loop tempo (play at native speed)");
    }
    
    if (r.takes.size() > 1) {
        menu.addSeparator();
        juce::PopupMenu takesSubMenu;
        for (size_t ti = 0; ti < r.takes.size(); ++ti) {
            const auto& tk = r.takes[ti];
            bool isActive = (tk.takeId == r.activeTakeId);
            juce::String takeLabel = "Take " + juce::String(ti + 1);
            if (!tk.label.empty()) takeLabel += ": " + juce::String(tk.label);
            takesSubMenu.addItem(200 + static_cast<int>(ti), takeLabel, true, isActive);
        }
        menu.addSubMenu("Select Take", takesSubMenu);
        menu.addItem(199, r.takesExpanded ? "Hide Take Lanes" : "Show Take Lanes");
        menu.addItem(198, "Delete Active Take");
    }
    
    juce::PopupMenu subMenu;
    for (int i = 0; i < (int)mProject.tracks.size(); ++i) {
        auto& t = mProject.tracks[i];
        if (t.id != track.id && isCompatible(t.type, r.type)) {
            subMenu.addItem(100 + i, t.name);
        }
    }
    menu.addSubMenu("Move to Track", subMenu);
    
    menu.showMenuAsync(juce::PopupMenu::Options(), [this, rId = r.id, trackId = track.id](int result) {
        handleRegionMenuResult(result, rId, trackId);
    });
}

void MainComponent::handleRegionMenuResult(int result, const std::string& rId, const std::string& trackId) {
    if (result == 0) return;
    auto [track, region] = findRegion(mProject, rId);
    if (!region || !track) return;
    if (result == 1) {
        mClipboardRegion = *region;
        mClipboardHasData = true;
        mUndoStack.executeCommand(std::make_unique<DeleteRegionCommand>(rId), mProject);
    } else if (result == 2) {
        mClipboardRegion = *region;
        mClipboardHasData = true;
    } else if (result == 3) {
        double playhead = mEngine.getPlayheadBeats();
        mUndoStack.executeCommand(std::make_unique<PasteRegionCommand>(trackId, mClipboardRegion, playhead), mProject);
    } else if (result == 4) {
        mUndoStack.executeCommand(std::make_unique<DuplicateRegionCommand>(rId, "", region->startBeat + region->lengthBeats, trackId), mProject);
    } else if (result == 5) {
        mUndoStack.executeCommand(std::make_unique<DeleteRegionCommand>(rId), mProject);
    } else {
        handleRegionMenuResultExtended(result, rId, trackId, region);
    }
    repaint();
}

void MainComponent::handleRegionMenuResultExtended(int result, const std::string& rId, const std::string& trackId, Region* region) {
    if (result == 6) {
        double playhead = mEngine.getPlayheadBeats();
        if (playhead > region->startBeat && playhead < region->startBeat + region->lengthBeats) {
            mUndoStack.executeCommand(std::make_unique<SplitRegionCommand>(rId, playhead), mProject);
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
    } else if (result == 199) {
        mUndoStack.executeCommand(std::make_unique<ToggleTakeLanesCommand>(rId), mProject);
    } else if (result == 198) {
        if (region && !region->activeTakeId.empty()) {
            mUndoStack.executeCommand(std::make_unique<DeleteTakeCommand>(rId, region->activeTakeId), mProject);
        }
    } else if (result >= 200 && result < 300) {
        int takeIdx = result - 200;
        if (region && takeIdx >= 0 && takeIdx < (int)region->takes.size()) {
            mUndoStack.executeCommand(std::make_unique<SelectTakeCommand>(rId, region->takes[static_cast<size_t>(takeIdx)].takeId), mProject);
        }
    } else if (result >= 100) {
        int trackIdx = result - 100;
        if (trackIdx >= 0 && trackIdx < (int)mProject.tracks.size()) {
            mUndoStack.executeCommand(std::make_unique<MoveRegionCommand>(rId, mProject.tracks[trackIdx].id, region->startBeat), mProject);
        }
    }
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
    menu.addItem(1, "Paste", mClipboardHasData && isCompatible(track.type, mClipboardRegion.type));
    if (track.type == TrackType::Midi) {
        menu.addItem(2, "Create Empty MIDI Region");
    } else if (track.type == TrackType::Drummer) {
        menu.addItem(3, "Generate Drummer Pattern");
    }
    menu.showMenuAsync(juce::PopupMenu::Options(), [this, trackId = track.id, clickBeat](int result) {
        if (result == 1) {
            mUndoStack.executeCommand(std::make_unique<PasteRegionCommand>(trackId, mClipboardRegion, clickBeat), mProject);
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

void MainComponent::cachePresets() {
    mPresetCache.clear();
    juce::File presetDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("presets");
    if (!presetDir.exists()) {
        presetDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets").getChildFile("presets");
    }
    if (!presetDir.exists()) return;
    
    juce::Array<juce::File> presetFiles;
    presetDir.findChildFiles(presetFiles, juce::File::TypesOfFileToFind::findFiles, false, "*.json");

    for (const auto& file : presetFiles) {
        // mock_*.json are test fixtures that point at fake plugins which only
        // exist in test builds. They live beside the real presets because the
        // engine resolves presets by name from this one folder, but a player
        // picking "Mock Lead" from the menu would get silence and no explanation.
        if (file.getFileName().startsWithIgnoreCase("mock_")) continue;

        juce::var parsed = juce::JSON::parse(file);
        if (auto* obj = parsed.getDynamicObject()) {
            PresetCacheEntry entry;
            entry.name = obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString() : file.getFileNameWithoutExtension().toStdString();
            
            int ws = 0;
            if (obj->hasProperty("wave_shape")) {
                ws = static_cast<int>(obj->getProperty("wave_shape"));
            } else if (obj->hasProperty("waveShape")) {
                ws = static_cast<int>(obj->getProperty("waveShape"));
            }
            entry.waveShape = ws;
            entry.attack = obj->hasProperty("attack") ? static_cast<float>(obj->getProperty("attack")) : 0.004f;
            entry.decay = obj->hasProperty("decay") ? static_cast<float>(obj->getProperty("decay")) : 0.1f;
            entry.sustain = obj->hasProperty("sustain") ? static_cast<float>(obj->getProperty("sustain")) : 0.65f;
            entry.release = obj->hasProperty("release") ? static_cast<float>(obj->getProperty("release")) : 0.15f;
            
            std::string type = obj->hasProperty("type") ? obj->getProperty("type").toString().toStdString() : "";
            if (type == "sfz" || type == "sampler") {
                std::string pathVal = obj->hasProperty("sfz_path") ? obj->getProperty("sfz_path").toString().toStdString() : (obj->hasProperty("sfzPath") ? obj->getProperty("sfzPath").toString().toStdString() : "");
                entry.sfzPath = pathVal;
            }
            mPresetCache.push_back(entry);
        }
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
    
    // 1. Built-in Synths sub-menu
    juce::PopupMenu synthMenu;
    synthMenu.addItem(1000, "Sine", true, track->synthWaveShape == 0 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1001, "Square", true, track->synthWaveShape == 1 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1002, "Triangle", true, track->synthWaveShape == 2 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1003, "Sawtooth", true, track->synthWaveShape == 3 && track->inserts.empty() && track->sfzPath.empty());
    synthMenu.addItem(1004, "Default Piano", true, track->synthWaveShape == 4 && track->inserts.empty() && track->sfzPath.empty());
    menu.addSubMenu("Built-in Synth", synthMenu);

    // 2. Presets sub-menu
    juce::PopupMenu presetSubMenu;
    int presetId = 2000;
    for (const auto& preset : mPresetCache) {
        bool matches = false;
        if (!track->sfzPath.empty()) {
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
                       track->inserts.empty());
        }
        presetSubMenu.addItem(presetId++, preset.name, true, matches);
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
                           
                           if (result == 50 && !activePluginId.empty()) {
                               openPluginEditor(trackId, activePluginId);
                               return;
                           }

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
                                }
                            } else if (result >= 2000 && result < 2000 + (int)mPresetCache.size()) {
                                int idx = result - 2000;
                                if (idx >= 0 && idx < (int)mPresetCache.size()) {
                                    closePluginEditorsForTrack(trackId);
                                    if (!mUndoStack.executeCommand(std::make_unique<SetTrackInstrumentCommand>(
                                        &mEngine, trackId, mPresetCache[idx].name
                                    ), mProject)) {
                                        juce::AlertWindow::showMessageBoxAsync(
                                            juce::AlertWindow::WarningIcon,
                                            "Instrument Load Error",
                                            juce::String(mUndoStack.getLastErrorMsg())
                                        );
                                    }
                                }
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
                                    }
                                }
                            }

                       });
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
    std::string voice = region->voiceId;
    if (voice.empty()) {
        voice = mVoiceCombo.getText().toStdString();
    }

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

    std::string jobId = client->submitRegenerateJob(regionId, track->id, region->startBeat, region->lengthBeats, voice, payloadJson);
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
    auto* aw = new juce::AlertWindow("Regenerating Audio", "Initializing SVS helper...", juce::AlertWindow::InfoIcon);
    aw->addProgressBarComponent(mProgressFraction);
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    mProgressWindow = aw;
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, jobId, aw](int res) {
        if (mProgressWindow == aw) {
            mProgressWindow = nullptr;
        }
        if (res == 0) {
            if (auto* client = GuestServiceClient::getActiveInstance()) {
                client->cancelJob(jobId);
            }
        }
        delete aw;
    }));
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

bool MainComponent::executeCommandWithGUIFeedback(std::unique_ptr<Command> cmd) {
    if (mUndoStack.executeCommand(std::move(cmd), mProject)) {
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
                mFlashMessageTicks = 30; // 3 seconds
            }
        }
        return true;
    }
    return false;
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
    double beatsPerBar = mProject.timeSignatureNumerator * (4.0 / mProject.timeSignatureDenominator);
    for (const auto& track : mProject.tracks) {
        if (track.type == TrackType::Midi) {
            for (const auto& region : track.regions) {
                int sB = static_cast<int>(region.startBeat / beatsPerBar) + 1;
                int eB = static_cast<int>((region.startBeat + region.lengthBeats) / beatsPerBar) + 1;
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

    std::string voice = mVoiceCombo.getText().toStdString();
    std::string jobId = client->submitJob(trackId, startBeat, lengthBeats, pitch, voice, sourceMidiTrackId, sourceMidiRegionId);
    if (jobId.empty()) {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon, "SVS Error", "Could not submit generation job.", "OK");
        return;
    }
    mProgressFraction = 0.0;
    auto* aw = new juce::AlertWindow("Generating Audio", "Initializing SVS helper...", juce::AlertWindow::InfoIcon);
    aw->addProgressBarComponent(mProgressFraction);
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey, 0, 0));
    mProgressWindow = aw;
    aw->enterModalState(true, juce::ModalCallbackFunction::create([this, jobId, aw](int res) {
        if (mProgressWindow == aw) mProgressWindow = nullptr;
        if (res == 0) {
            if (auto* c = GuestServiceClient::getActiveInstance()) c->cancelJob(jobId);
        }
        delete aw;
    }));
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
            safeThis->mProgressWindow->setMessage("Stage: " + juce::String(stage) + " (" + juce::String(int(fraction * 100)) + "%)");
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
                    break;
                }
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

        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "SVS Generation Failed",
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
                if (!voices.empty()) {
                    safeThis->mVoiceCombo.clear(juce::dontSendNotification);
                    int idx = 1;
                    for (const auto& voice : voices) {
                        safeThis->mVoiceCombo.addItem(juce::String(voice), idx++);
                    }
                    safeThis->mVoiceCombo.setSelectedId(1, juce::dontSendNotification);
                }
            }
        } else {
            safeThis->mVoiceCombo.clear(juce::dontSendNotification);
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

void MainComponent::showTemplatePickerDialog(std::function<void(const std::string&)> onTemplateChosen) {
    juce::PopupMenu menu;
    menu.addItem(1, "Empty Project");
    menu.addItem(2, "Songwriter");
    menu.addItem(3, "Beat Maker");
    menu.addItem(4, "Vocal Take");

    menu.showMenuAsync(juce::PopupMenu::Options(), [onTemplateChosen](int res) {
        if (res == 2) onTemplateChosen("Songwriter");
        else if (res == 3) onTemplateChosen("Beat Maker");
        else if (res == 4) onTemplateChosen("Vocal Take");
        else onTemplateChosen("Empty Project");
    });
}

void MainComponent::performAutosave() {
    if (!mUndoStack.hasUnsavedChanges()) return;

    juce::File autoSaveFile;
    if (!mCurrentProjectPath.empty()) {
        autoSaveFile = juce::File(mCurrentProjectPath + ".tocco.autosave");
    } else {
        juce::File appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco");
        appData.createDirectory();
        autoSaveFile = appData.getChildFile("unsaved.tocco.autosave");
    }

    std::string projectJson = serializeProject(
        mProject,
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
        juce::File appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory).getChildFile("Tocco");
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
                loadProjectFromFile(autoSaveFile);
                autoSaveFile.deleteFile();
                mUndoStack.setHasUnsavedChanges(true);
            } else if (result == 2) { // Discard
                autoSaveFile.deleteFile();
            }
            // result == 3 or 0: "Ask me later" / dismiss — leave autosave file intact
        }
    );
}

void MainComponent::showCopyableErrorAlert(const juce::String& title, const juce::String& message) {
    try {
        juce::File appData = AudioEngine::getAppDataDirectory();
        appData.createDirectory();
        juce::File logFile = appData.getChildFile("gui_errors.log");
        juce::String timestamp = juce::Time::getCurrentTime().toString(true, true);
        logFile.appendText("[" + timestamp + "] [" + title + "] " + message + "\n");
    } catch (...) {}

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

void MainComponent::triggerAddBusTrackCommand() {
    mUndoStack.executeCommand(std::make_unique<AddBusTrackCommand>(mEngine, "Bus Track"), mProject);
}

} // namespace MusiqueBox
