/**
 * Main application entry point for MusiqueBox.
 * Initializes core DAW resources and dispatches either the headless MCP
 * stdio server loop or the native JUCE GUI window message loop.
 */
#include <iostream>
#include <string>
#include <vector>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <agent/GuestServiceClient.h>
#include <state/UndoStack.h>
#include <shadow/ShadowStateBuffer.h>
#include <ui/MainComponent.h>
#include <ui/MetalLookAndFeel.h>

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

class MainWindow : public juce::DocumentWindow {
public:
    juce::BorderSize<int> getBorderThickness() const override {
        return juce::BorderSize<int>(4);
    }

    MainWindow(juce::String name, MusiqueBox::ProjectState& project, 
               MusiqueBox::AudioEngine& engine, MusiqueBox::UndoStack& undoStack)
        : DocumentWindow(name, juce::Colour(0xff181926), DocumentWindow::allButtons, true) {
        writeGlobalAppLog("MainWindow", "DocumentWindow base constructor (addToDesktop=true) completed.");
        try {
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
        } catch (const std::exception& ex) {
            writeGlobalAppLog("MainWindow", "EXCEPTIONAL ERROR inside MainWindow constructor: " + std::string(ex.what()));
        } catch (...) {
            writeGlobalAppLog("MainWindow", "UNKNOWN EXCEPTIONAL ERROR inside MainWindow constructor.");
        }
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



class ToccoApplication : public juce::JUCEApplication {
public:
    ToccoApplication() {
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
    const juce::String getApplicationVersion() override { return "0.1.0"; }
    bool moreThanOneInstanceAllowed() override { return true; }

    void initialise(const juce::String& commandLine) override {
#if JUCE_WINDOWS
        _set_se_translator(sehTranslator);
#endif
        juce::LookAndFeel::setDefaultLookAndFeel(&mGlobalLnf);
        std::cout << "[ToccoApp] ToccoApplication::initialise entered. CLI: " << commandLine << std::endl;
        
        auto args = getCommandLineParameterArray();
        bool headless = false;
        bool enableFileIpc = false;
        std::string projectRootPath;

        for (int i = 0; i < args.size(); ++i) {
            auto arg = args[i];
            if (arg == "--headless" || arg == "--mcp") {
                headless = true;
            }
            if (arg == "--enable-file-ipc") {
                enableFileIpc = true;
            }
            if (arg == "--project-root" && i + 1 < args.size()) {
                projectRootPath = args[i + 1].toStdString();
            }
        }

        while (projectRootPath.find('"') != std::string::npos) {
            projectRootPath.erase(projectRootPath.find('"'), 1);
        }

        mProject = std::make_unique<MusiqueBox::ProjectState>();

        juce::File sandboxDir;
        if (!projectRootPath.empty()) {
            sandboxDir = juce::File(projectRootPath);
        } else {
            sandboxDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
        }
        if (!sandboxDir.exists()) {
            sandboxDir.createDirectory();
        }
        mProject->sandboxProjectRoot = sandboxDir.getFullPathName().toStdString();

        juce::File logDir = sandboxDir.getChildFile("logs");
        logDir.createDirectory();
        mLogFile = logDir.getChildFile("tocco_app.log");

        logMessage("Starting Tocco Application... (headless=" + std::string(headless ? "true" : "false") + ")");
        juce::LookAndFeel::setDefaultLookAndFeel(&mGlobalLnf);
        logMessage("Default global LookAndFeel set to MetalLookAndFeel.");

#if JUCE_WINDOWS
        OleInitialize(NULL);
#endif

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

        logMessage("Starting GuestServiceClient...");
        mGuestClient = std::make_unique<MusiqueBox::GuestServiceClient>(*mProject);
        try {
            bool ok = mGuestClient->startGuest();
            logMessage("GuestServiceClient startGuest returned: " + std::string(ok ? "true" : "false"));
        } catch (const std::exception& ex) {
            logMessage("EXCEPTIONAL ERROR in startGuest: " + std::string(ex.what()));
        }

        if (headless) {
            std::cout << "Tocco Version 0.1.0-mvp\nRunning in HEADLESS MCP Agent mode.\n";
            logMessage("Starting Headless MCP Server...");
            mMcpServer = std::make_unique<MusiqueBox::McpServer>(*mProject, *mEngine, *mUndoStack, *mShadowBuffer, true, enableFileIpc);
            mEngine->prepareToPlay(44100.0, 512);
            mMcpServer->startServer();
        } else {
            std::cout << "Tocco Version 0.1.0-mvp\nLaunching GUI window...\n";
            logMessage("Initializing GUI McpServer and AudioEngine...");
            
            try {
                logMessage("Constructing GUI McpServer...");
                mMcpServer = std::make_unique<MusiqueBox::McpServer>(*mProject, *mEngine, *mUndoStack, *mShadowBuffer, false, enableFileIpc);
                logMessage("GUI McpServer constructed. Calling prepareToPlay...");
                mEngine->prepareToPlay(44100.0, 512);
                logMessage("prepareToPlay completed. Starting McpServer thread...");
                mMcpServer->startServer();
                logMessage("McpServer thread started.");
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

    void logMessage(const std::string& msg) {
        writeGlobalAppLog("App", msg);
    }

private:
    MusiqueBox::MetalLookAndFeel mGlobalLnf;
    juce::File mLogFile;
    std::unique_ptr<MusiqueBox::ProjectState> mProject;
    std::unique_ptr<MusiqueBox::AudioEngine> mEngine;
    std::unique_ptr<MusiqueBox::UndoStack> mUndoStack;
    std::unique_ptr<MusiqueBox::ShadowStateBuffer> mShadowBuffer;
    std::unique_ptr<MusiqueBox::GuestServiceClient> mGuestClient;
    std::unique_ptr<MusiqueBox::McpServer> mMcpServer;
    std::unique_ptr<MainWindow> mMainWindow;
};

START_JUCE_APPLICATION(ToccoApplication)
