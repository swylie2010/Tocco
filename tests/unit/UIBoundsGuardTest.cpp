#include <catch2/catch_test_macros.hpp>
#include <ui/MainComponent.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <vector>
#include <string>
#include <typeinfo>

#include "TestFixtures.h"

namespace MusiqueBox {

struct BoundsValidationResult {
    bool valid{true};
    std::string failureMessage;
};

static BoundsValidationResult checkValidBoundsRecursive(juce::Component& comp, juce::Component* parent = nullptr) {
    juce::Rectangle<int> localParent = parent ? parent->getLocalBounds() : comp.getLocalBounds();

    for (int i = 0; i < comp.getNumChildComponents(); ++i) {
        auto* child = comp.getChildComponent(i);
        if (child != nullptr && child->isVisible()) {
            auto bounds = child->getBounds();

            // Exclude scrollable viewport content from parent container clipping checks
            bool isViewportContent = false;
            for (auto* cur = child; cur != nullptr; cur = cur->getParentComponent()) {
                if (dynamic_cast<juce::Viewport*>(cur) != nullptr ||
                    std::string(typeid(*cur).name()).find("Viewport") != std::string::npos) {
                    isViewportContent = true;
                    break;
                }
            }

            std::string textInfo;
            if (auto* b = dynamic_cast<juce::Button*>(child)) textInfo = " Button text: " + b->getButtonText().toStdString();
            else if (auto* cb = dynamic_cast<juce::ComboBox*>(child)) textInfo = " ComboBox text: " + cb->getText().toStdString();

            std::string compName = typeid(*child).name();

            // 1. Non-empty bounds
            if (bounds.isEmpty()) {
                return {false, "Child component " + compName + textInfo + " at index " + std::to_string(i) + " of parent " + typeid(comp).name() + " has empty bounds (" + std::to_string(bounds.getWidth()) + "x" + std::to_string(bounds.getHeight()) + ")"};
            }

            // 2. Contained within parent local bounds (unless viewport content)
            if (!isViewportContent && parent != nullptr) {
                if (bounds.getX() < 0 || bounds.getY() < 0 || bounds.getRight() > localParent.getWidth() || bounds.getBottom() > localParent.getHeight()) {
                    return {false, "Child component " + compName + textInfo + " at index " + std::to_string(i) + " is not contained in parent bounds (" + std::to_string(localParent.getWidth()) + "x" + std::to_string(localParent.getHeight()) + "). Child bounds: x=" + std::to_string(bounds.getX()) + " y=" + std::to_string(bounds.getY()) + " w=" + std::to_string(bounds.getWidth()) + " h=" + std::to_string(bounds.getHeight())};
                }
            }

            // 3. Min height guard for interactive controls (Button, ComboBox, Slider)
            if (dynamic_cast<juce::Button*>(child) != nullptr ||
                dynamic_cast<juce::ComboBox*>(child) != nullptr ||
                dynamic_cast<juce::Slider*>(child) != nullptr) {
                if (bounds.getHeight() < 14) {
                    return {false, "Interactive component " + compName + textInfo + " height (" + std::to_string(bounds.getHeight()) + "px) degenerated below 14px floor"};
                }
            }

            // Recurse into child
            auto childRes = checkValidBoundsRecursive(*child, &comp);
            if (!childRes.valid) {
                return childRes;
            }
        }
    }
    return {true, ""};
}

class UnlaidOutFixtureComponent : public juce::Component {
public:
    UnlaidOutFixtureComponent() {
        mChild.setVisible(true);
        // mChild has default bounds (0, 0, 0, 0) and is visible
        addAndMakeVisible(mChild);
        setSize(200, 200);
    }
private:
    juce::TextButton mChild{ "TestUnlaidOut" };
};

TEST_CASE("UI Bounds Guard: Recursive window-walking guard on MainComponent", "[ui][bounds_guard]") {
    juce::ScopedJuceInitialiser_GUI guiInit;

    ProjectState project;
    Track t1;
    t1.id = "track_1";
    t1.name = "MIDI Track";
    t1.type = TrackType::Midi;
    t1.rowHeight = 60.0f;
    project.tracks.push_back(t1);

    Track t2;
    t2.id = "track_2";
    t2.name = "Audio Track";
    t2.type = TrackType::Audio;
    t2.rowHeight = 60.0f;
    project.tracks.push_back(t2);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;

    struct WindowDim { int w; int h; };
    std::vector<WindowDim> sizes = {
        { 800, 600 },
        { 1280, 720 },
        { 1920, 1080 }
    };

    std::vector<float> rowHeights = { 45.0f, 60.0f };

    for (const auto& sz : sizes) {
        for (float rh : rowHeights) {
            project.tracks[0].rowHeight = rh;
            project.tracks[1].rowHeight = rh;
            mainComp.setSize(sz.w, sz.h);
            mainComp.resized();
            
            auto res = checkValidBoundsRecursive(mainComp, nullptr);
            INFO("Size " << sz.w << "x" << sz.h << " rh=" << rh << " Failure: " << res.failureMessage);
            REQUIRE(res.valid);
        }
    }

    mainComp.setSize(1280, 720);
    mainComp.toggleListenPanel();
    mainComp.resized();
    auto listenRes = checkValidBoundsRecursive(mainComp, nullptr);
    REQUIRE(listenRes.valid);
    REQUIRE(mainComp.getListenPanel() != nullptr);
    REQUIRE(mainComp.getListenPanel()->isVisible());
    REQUIRE_FALSE(mainComp.getListenPanel()->getBounds().isEmpty());

    auto geomMap = mainComp.collectGeometries();
    for (const auto& [name, rectVec] : geomMap) {
        if (rectVec.size() >= 4) {
            float w = rectVec[2];
            float h = rectVec[3];
            INFO("Geometry map entry: " << name << " w=" << w << " h=" << h);
            REQUIRE(w > 0.0f);
            REQUIRE(h > 0.0f);
        }
    }
}

TEST_CASE("UI Bounds Guard: UnlaidOutFixtureComponent triggers guard failure", "[ui][bounds_guard]") {
    UnlaidOutFixtureComponent fixture;
    auto res = checkValidBoundsRecursive(fixture, nullptr);
    REQUIRE_FALSE(res.valid);
    REQUIRE(res.failureMessage.find("TestUnlaidOut") != std::string::npos);
}

} // namespace MusiqueBox
