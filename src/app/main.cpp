/**
 * Main application entry point for MusiqueBox.
 * Initializes core DAW resources and dispatches either the headless MCP
 * stdio server loop or the native JUCE GUI window message loop.
 */
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <agent/GuestServiceClient.h>
#include <agent/ServiceRegistry.h>
#include <remote/RemoteService.h>
#include <state/UndoStack.h>
#include <state/PathUtils.h>
#include <engine/JobQueue.h>
#include <shadow/ShadowStateBuffer.h>
#include <ui/MainComponent.h>
#include <ui/MetalLookAndFeel.h>
#include <ui/ControlCheckProcess.h>

#if JUCE_WINDOWS
#include <windows.h>
#include <objbase.h>
#include <eh.h>
static void sehTranslator(unsigned int u, EXCEPTION_POINTERS*) {
    char buf[128];
    snprintf(buf, sizeof(buf), "Win32 SEH Exception 0x%08X", u);
    throw std::runtime_error(buf);
}
#endif

#include <common/AppLogger.h>
#include <common/AppPaths.h>
#include <common/Version.h>
#include <common/InstanceLock.h>
#include <state/GeneratedAudioCleanup.h>
#include <state/ProjectFilePolicy.h>
#include <state/ProjectPersistence.h>
#include <common/LoaderErrorMode.h>
#include <common/RealTimeTripwireReporter.h>

class MainWindow : public juce::DocumentWindow {
public:
    juce::BorderSize<int> getBorderThickness() const override {
        return juce::BorderSize<int>(4);
    }

    MainWindow(juce::String name, MusiqueBox::ProjectState& project, 
               MusiqueBox::AudioEngine& engine, MusiqueBox::UndoStack& undoStack)
        : DocumentWindow(name, juce::Colour(0xff181926), DocumentWindow::allButtons, true) {
        writeGlobalAppLog("MainWindow", "DocumentWindow base constructor (addToDesktop=true) completed.");
        writeGlobalAppLog("MainWindow", "Creating MainComponent...");
        auto* mainComp = new MusiqueBox::MainComponent(project, engine, undoStack);
        writeGlobalAppLog("MainWindow", "MainComponent created successfully.");
        setContentOwned(mainComp, true);
        writeGlobalAppLog("MainWindow", "setContentOwned completed successfully.");
        setResizable(true, false);
        writeGlobalAppLog("MainWindow", "setResizable done.");
        setResizeLimits(800, 600, 10000, 10000);
        writeGlobalAppLog("MainWindow", "setResizeLimits done.");
        writeGlobalAppLog("MainWindow", "MainWindow constructor completed successfully.");
    }

    ~MainWindow() override {
        writeGlobalAppLog("MainWindow", "MainWindow destructor entered.");
    }

    void closeButtonPressed() override {
        writeGlobalAppLog("MainWindow", "closeButtonPressed entered.");
        if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(getContentComponent())) {
            mainComp->triggerExit();
        } else {
            juce::JUCEApplication::getInstance()->systemRequestedQuit();
        }
    }
};



/** Show the Tocco that is already running, using the window handle its heartbeat publishes.
    Side effect: restores and raises that window. Does nothing if the handle cannot be read. */
static void bringRunningToccoForward() {
#if JUCE_WINDOWS
    const juce::File beat = MusiqueBox::toccoApplicationDataDirectory().getChildFile("ipc").getChildFile("gui_alive.json");
    const juce::String text = juce::JSON::parse(beat.loadFileAsString())["hwnd"].toString().trim();
    const juce::String hex = text.startsWithIgnoreCase("0x") ? text.substring(2) : text;
    const auto value = static_cast<uintptr_t>(hex.getHexValue64());
    HWND hwnd = reinterpret_cast<HWND>(value);
    if (value == 0 || !IsWindow(hwnd)) return;
    if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
    SetForegroundWindow(hwnd);
#endif
}

class ToccoApplication : public juce::JUCEApplication {
public:
    ToccoApplication() {
        // F72: a damaged plugin file fails to load instead of freezing Tocco behind an invisible box.
        MusiqueBox::suppressLoaderErrorBoxes();
#ifdef TOCCO_TESTING
        MusiqueBox::configureIsolatedTestDataRoot("ToccoE2E");
        // The test copy opens songs in the checkout; it must never move a file to the Recycle Bin.
        // Every move is refused, so a tidy still runs and reports what it WOULD have moved.
        static MusiqueBox::ScopedRecycleBinForTests noRealRecycleBin([](const juce::File&) { return false; });
        // F72: an E2E names one step of a save in TOCCO_TEST_SAVE_CRASH_AT and this copy dies
        // there with no clean-up at all, as it would in a crash, to prove what reopens.
        MusiqueBox::setSaveStepObserverForTests([](const char* step) {
            if (juce::SystemStats::getEnvironmentVariable("TOCCO_TEST_SAVE_CRASH_AT", {}) == step) std::_Exit(97);
        });
#endif
#if JUCE_WINDOWS
        OleInitialize(NULL);
#endif
    }
    ~ToccoApplication() override {
#if JUCE_WINDOWS
        OleUninitialize();
#endif
    }
    const juce::String getApplicationName() override { return "Tocco"; }
    const juce::String getApplicationVersion() override { return MusiqueBox::getVersion(); }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String& commandLine) override {
        // F51 s2: "Check My Controls" starts this program as a hidden test copy.
        // It must switch its app data to the run's own folder before anything
        // below reads it, and it builds no window, server or guest.
        auto controlCheck = MusiqueBox::parseControlCheckChildArgs(getCommandLineParameterArray());
        if (controlCheck.requested) {
            runControlCheckChild(controlCheck);
            return;
        }
        std::string dataRootError;
        if (!MusiqueBox::ensureToccoApplicationDataDirectory(dataRootError)) {
            std::cerr << "ENVIRONMENT REFUSED: " << dataRootError << std::endl;
            quit();
            return;
        }
        MusiqueBox::gIsHeadlessTesting = false;
        // F53 s4: tempo-fitted copies left on disk by a Tocco that crashed are deleted
        // now (never a running Tocco's -- the test copy may be open beside this one).
        MusiqueBox::DiskRender::sweepLeftovers();
#if JUCE_WINDOWS
        _set_se_translator(sehTranslator);
#endif
        juce::LookAndFeel::setDefaultLookAndFeel(&mGlobalLnf);
        std::cerr << "[ToccoApp] ToccoApplication::initialise entered. CLI: " << commandLine << std::endl;
        
        auto args = getCommandLineParameterArray();
        bool headless = false;
        bool enableFileIpc = false;
        std::string projectRootPath;
        std::string openPath;

        for (int i = 0; i < args.size(); ++i) {
            auto arg = args[i];
            if (arg == "--scan-single-plugin" && i + 2 < args.size()) {
                juce::String pluginPath = args[i + 1];
                juce::String outputXmlPath = args[i + 2];
                int code = MusiqueBox::AudioEngine::performSinglePluginScan(pluginPath, outputXmlPath);
                std::exit(code);
            }
            if (arg == "--headless" || arg == "--mcp") {
                headless = true;
            }
            if (arg == "--enable-file-ipc") {
                enableFileIpc = true;
            }
            if (arg == "--project-root" && i + 1 < args.size()) {
                projectRootPath = args[i + 1].toStdString();
            }
            if (MusiqueBox::isSupportedProjectFile(juce::File(arg))) {
                openPath = arg.toStdString();
            }
        }
        MusiqueBox::gIsHeadlessTesting = headless;

        // R33 #1: opening Tocco while it is already open shows the open one instead of
        // starting a second copy beside it. (A song file opened while Tocco runs still gets
        // its own window; that copy cannot touch the AI connection -- McpServer's IPC lock.)
        if (!headless && openPath.empty() && std::getenv("TOCCO_IPC_IN_PROJECT") == nullptr
            && MusiqueBox::instanceLockHeld(MusiqueBox::toccoApplicationDataDirectory().getChildFile("ipc"))) {
            logMessage("Tocco is already open: bringing that window forward instead of starting a second copy.");
            bringRunningToccoForward();
            quit();
            return;
        }

        while (projectRootPath.find('"') != std::string::npos) {
            projectRootPath.erase(projectRootPath.find('"'), 1);
        }


        mProject = std::make_unique<MusiqueBox::ProjectState>();

        juce::File sandboxDir;
        if (!projectRootPath.empty()) {
            sandboxDir = juce::File(projectRootPath);
        } else if (MusiqueBox::hasToccoApplicationDataOverride()) {
            sandboxDir = MusiqueBox::toccoApplicationDataDirectory().getChildFile("projects");
        } else {
            sandboxDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
        }
        if (!sandboxDir.exists()) {
            sandboxDir.createDirectory();
        }
        mProject->sandboxProjectRoot = sandboxDir.getFullPathName().toStdString();

        // The tripwire records real-time violations into a lock-free ring and does
        // no work on the audio thread. Somebody off that thread has to read the
        // ring, or the violations sit there unseen -- which is the shape of the
        // failure R25 exists to fix. Started before the engine so the very first
        // callback is already being watched.
        MusiqueBox::RealTimeTripwireReporter::start();

        logMessage("Starting Tocco Application... (headless=" + std::string(headless ? "true" : "false") + ")");

        logMessage("Allocating AudioEngine...");
        try {
            mEngine = std::make_unique<MusiqueBox::AudioEngine>();
            logMessage("AudioEngine allocated successfully.");
        } catch (const std::exception& ex) {
            logMessage("EXCEPTIONAL ERROR in AudioEngine constructor: " + std::string(ex.what()));
            quit();
            return;
        }

        logMessage("Allocating UndoStack & ShadowStateBuffer...");
        mUndoStack = std::make_unique<MusiqueBox::UndoStack>(100);
        mShadowBuffer = std::make_unique<MusiqueBox::ShadowStateBuffer>();

        logMessage("Scanning ServiceRegistry directory...");
        bool serviceRegOk = MusiqueBox::ServiceRegistry::getInstance().scanDefaultServicesDirectory();
        logMessage("ServiceRegistry scan result: " + std::string(serviceRegOk ? "true" : "false"));

        logMessage("Starting GuestServiceClient...");
        mGuestClient = std::make_unique<MusiqueBox::GuestServiceClient>(*mProject);
        try {
            bool ok = mGuestClient->startGuest();
            logMessage("GuestServiceClient startGuest returned: " + std::string(ok ? "true" : "false"));
        } catch (const std::exception& ex) {
            logMessage("EXCEPTIONAL ERROR in startGuest: " + std::string(ex.what()));
        }

        if (headless) {
            std::cerr << "Tocco Version " << MusiqueBox::getVersion() << " - Running in HEADLESS MCP Agent mode.\n";
            logMessage("Starting Headless MCP Server...");
            mMcpServer = std::make_unique<MusiqueBox::McpServer>(*mProject, *mEngine, *mUndoStack, *mShadowBuffer, true, enableFileIpc);
            mEngine->prepareToPlay(44100.0, 512);
            mMcpServer->startServer();
        } else {
            std::cerr << "Tocco Version " << MusiqueBox::getVersion() << " - Launching GUI window...\n";
            logMessage("Initializing GUI McpServer and AudioEngine...");
            
            try {
                logMessage("Constructing GUI McpServer...");
                mMcpServer = std::make_unique<MusiqueBox::McpServer>(*mProject, *mEngine, *mUndoStack, *mShadowBuffer, false, enableFileIpc);
                logMessage("GUI McpServer constructed. Calling prepareToPlay...");
                mEngine->prepareToPlay(44100.0, 512);
                logMessage("prepareToPlay completed. McpServer thread starts once the window is up.");
            } catch (const std::exception& ex) {
                logMessage("EXCEPTIONAL ERROR in McpServer init: " + std::string(ex.what()));
                quit();
                return;
            }

            try {
                logMessage("Setting global scale factor to 1.0f...");
                juce::Desktop::getInstance().setGlobalScaleFactor(1.0f);
                logMessage("Creating MainWindow...");
                mMainWindow = std::make_unique<MainWindow>("Tocco", *mProject, *mEngine, *mUndoStack);
                logMessage("MainWindow instantiated cleanly.");

                mMainWindow->setUsingNativeTitleBar(true);
                logMessage("setUsingNativeTitleBar done.");
                mMainWindow->centreWithSize(1280, 720);
                logMessage("centreWithSize done.");
                mMainWindow->setVisible(true);
                logMessage("setVisible(true) done.");
                mMainWindow->toFront(true);
                if (!openPath.empty() && juce::File(openPath).existsAsFile()) {
                    if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(mMainWindow->getContentComponent())) {
                        logMessage("Auto-loading command line project file: " + openPath);
                        mainComp->openProjectFile(openPath);
                    }
                } else if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(mMainWindow->getContentComponent())) {
                    mainComp->offerSessionRestore();
                }
                if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(mMainWindow->getContentComponent())) {
                    // F59 s1: an agent edit never lands on top of a half-finished drag.
                    juce::Component::SafePointer<MusiqueBox::MainComponent> safeMain(mainComp);
                    mMcpServer->onBeforeAgentEdit = [safeMain] {
                        if (safeMain != nullptr) {
                            safeMain->flushPluginEditorChanges();
                            safeMain->cancelArrangeGesture();
                        }
                    };
                }
                // F53 Q11: open the control channel only now. Every command is answered
                // on this (message) thread, which is busy until startup is over --
                // the window, the audio device, session restore, and whatever they
                // queued. Started earlier, the server published its token and took
                // requests that then waited behind all of it with their 10 s clock
                // running; a cold first launch ran out of time (run 25). Queued last,
                // so it runs after everything startup queued, once the loop is free.
                juce::MessageManager::callAsync([this]() {
                    if (mMcpServer == nullptr) return;
                    mMcpServer->startServer();
                    logMessage("McpServer thread started.");
                });
                logMessage("initialise completed cleanly! Entering JUCE message loop...");
            } catch (const std::exception& ex) {
                logMessage("EXCEPTIONAL ERROR creating MainWindow inside initialise: " + std::string(ex.what()));
                quit();
            } catch (...) {
                logMessage("UNKNOWN EXCEPTIONAL ERROR creating MainWindow inside initialise.");
                quit();
            }
        }
    }

    void shutdown() override {
        logMessage("shutdown entered");
        // The companion singleton outlives the song. Drain its HTTP worker and
        // release held notes while the project, engine and Undo stack still exist.
        auto& remote = MusiqueBox::RemoteService::instance();
        remote.setEnabled(false, mProject.get(), mEngine.get());
        remote.bindContext(nullptr, nullptr, nullptr);
        // Stopped before the engine goes away, so the last violations of the run
        // are folded and written rather than lost with the process.
        MusiqueBox::RealTimeTripwireReporter::stop();

        if (mProject) {
            if (mMainWindow) {
                if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(mMainWindow->getContentComponent())) {
                    mainComp->saveSessionState();
                }
            }
            if (mUndoStack) {
                logMessage(MusiqueBox::saveHistoryOnQuit(*mProject, *mUndoStack,
                                                         MusiqueBox::JobQueue::getSharedJobQueue()));
            }
        }

        mMainWindow.reset();
        mMcpServer.reset();
        mGuestClient.reset();
        mShadowBuffer.reset();
        mUndoStack.reset();
        mEngine.reset();
        mProject.reset();
        juce::LookAndFeel::setDefaultLookAndFeel(nullptr);
        logMessage("shutdown completed");
    }

    void systemRequestedQuit() override {
        logMessage("systemRequestedQuit entered");
        quit();
    }

    /** The hidden test copy: its own data folder, headless audio, one runner, then quit. */
    void runControlCheckChild(MusiqueBox::ControlCheckChildArgs args) {
        std::string dataRootError;
        if (!MusiqueBox::useControlCheckDataRoot(args)
            || !MusiqueBox::ensureToccoApplicationDataDirectory(dataRootError)) {
            setApplicationReturnValue(4);
            quit();
            return;
        }
#ifndef TOCCO_TESTING
        // Cutting a production route on purpose is a test instrument only.
        args.plantedCase.clear();
#endif
        MusiqueBox::gIsHeadlessTesting = true;
        juce::LookAndFeel::setDefaultLookAndFeel(&mGlobalLnf);
        MusiqueBox::startControlCheckChild(args, [](int exitCode) {
            if (auto* app = juce::JUCEApplicationBase::getInstance()) {
                app->setApplicationReturnValue(exitCode);
                app->quit();
            }
        });
    }

    void logMessage(const std::string& msg) {
        writeGlobalAppLog("App", msg);
    }

private:
    MusiqueBox::MetalLookAndFeel mGlobalLnf;
    std::unique_ptr<MusiqueBox::ProjectState> mProject;
    std::unique_ptr<MusiqueBox::AudioEngine> mEngine;
    std::unique_ptr<MusiqueBox::UndoStack> mUndoStack;
    std::unique_ptr<MusiqueBox::ShadowStateBuffer> mShadowBuffer;
    std::unique_ptr<MusiqueBox::GuestServiceClient> mGuestClient;
    std::unique_ptr<MusiqueBox::McpServer> mMcpServer;
    std::unique_ptr<MainWindow> mMainWindow;
};

START_JUCE_APPLICATION(ToccoApplication)
