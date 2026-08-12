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

class MainWindow : public juce::DocumentWindow {
public:
    MainWindow(juce::String name, MusiqueBox::ProjectState& project, 
               MusiqueBox::AudioEngine& engine, MusiqueBox::UndoStack& undoStack)
        : DocumentWindow(name, juce::Colours::black, DocumentWindow::allButtons) {
        setUsingNativeTitleBar(true);
        auto* mainComp = new MusiqueBox::MainComponent(project, engine, undoStack);
        setContentOwned(mainComp, true);
        setResizable(true, true);
        setResizeLimits(1024, 640, 8192, 8192);
        setVisible(true);
    }

    ~MainWindow() override {
    }

    void closeButtonPressed() override {
        if (auto* mainComp = dynamic_cast<MusiqueBox::MainComponent*>(getContentComponent())) {
            mainComp->triggerExit();
        } else {
            juce::MessageManager::getInstance()->stopDispatchLoop();
        }
    }
};

int main(int argc, char* argv[]) {
    std::vector<std::string> args(argv, argv + argc);
    bool headless = false;
    
    for (const auto& arg : args) {
        if (arg == "--headless" || arg == "--mcp") {
            headless = true;
        }
    }
    
    std::string projectRootPath;
    for (size_t i = 0; i < args.size(); ++i) {
        if (args[i] == "--project-root" && i + 1 < args.size()) {
            projectRootPath = args[i + 1];
        }
    }
    // Clean any stray double quotes (e.g. from Windows backslash escaping traps like "%~dp0")
    while (projectRootPath.find('"') != std::string::npos) {
        projectRootPath.erase(projectRootPath.find('"'), 1);
    }
    
    juce::initialiseJuce_GUI();
    {
        // Initialize shared DAW resources
        MusiqueBox::ProjectState project;
        
        juce::File sandboxDir;
        if (!projectRootPath.empty()) {
            sandboxDir = juce::File(projectRootPath);
        } else {
            sandboxDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
        }
        if (!sandboxDir.exists()) {
            sandboxDir.createDirectory();
        }
        project.sandboxProjectRoot = sandboxDir.getFullPathName().toStdString();

        MusiqueBox::AudioEngine engine;
        MusiqueBox::UndoStack undoStack(100);
        MusiqueBox::ShadowStateBuffer shadowBuffer;
        
        MusiqueBox::GuestServiceClient guestClient(project);
        guestClient.startGuest();
        
        engine.prepareToPlay(44100.0, 512);
        
        if (headless) {
            std::cerr << "Tocco Version 0.1.0-mvp\n";
            std::cerr << "Running in HEADLESS MCP Agent mode.\n";
            
            MusiqueBox::McpServer mcpServer(project, engine, undoStack, shadowBuffer, true);
            mcpServer.startServer();
            juce::MessageManager::getInstance()->runDispatchLoop();
            mcpServer.stopServer();
        } else {
            std::cout << "Tocco Version 0.1.0-mvp\n";
            std::cout << "Launching GUI window...\n";
            
            MusiqueBox::McpServer mcpServer(project, engine, undoStack, shadowBuffer, false);
            mcpServer.startServer();
            
            MainWindow window("Tocco", project, engine, undoStack);
            // 1280 wide is the width the Metal UI design was drawn at; below
            // ~1240 the toolbar wraps to its two-row fallback.
            int defaultW = 1280;
            int defaultH = 720;
            if (auto* display = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay()) {
                auto area = display->userArea;
                int maxW = area.getWidth() - 40;
                int maxH = area.getHeight() - 80;
                if (defaultW > maxW) defaultW = maxW;
                if (defaultH > maxH) defaultH = maxH;
            }
            window.centreWithSize(defaultW, defaultH);
            juce::MessageManager::getInstance()->runDispatchLoop();
            
            mcpServer.stopServer();
        }
    }
    juce::shutdownJuce_GUI();
    
    return 0;
}
