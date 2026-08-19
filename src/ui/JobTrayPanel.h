/**
 * JobTrayPanel.h — Non-modal Jobs Tray & Panel for Tocco DAW (F17 Sitting 2)
 *
 * Displays active/queued job indicator in status bar area and opens a non-modal
 * slide-out drawer showing progress, ETA counting down, and cancellation buttons.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <engine/JobQueue.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {

class JobTrayPanel : public juce::Component, public juce::Timer {
public:
    JobTrayPanel(JobQueue& jobQueue)
        : mJobQueue(jobQueue) {
        setOpaque(false);
        mToggleButton.setButtonText("Jobs: 0");
        mToggleButton.setColour(juce::TextButton::buttonColourId, juce::Colours::transparentBlack);
        mToggleButton.setColour(juce::TextButton::textColourOffId, juce::Colours::grey);
        mToggleButton.onClick = [this]() {
            mPanelVisible = !mPanelVisible;
            mDrawerPanel.setVisible(mPanelVisible);
            if (mPanelVisible) {
                mDrawerPanel.toFront(true);
            }
            resized();
        };
        addAndMakeVisible(mToggleButton);

        mDrawerPanel.setJobQueue(&mJobQueue);
        mDrawerPanel.setVisible(false);
        addAndMakeVisible(mDrawerPanel);

        startTimer(200); // 5 Hz refresh for progress & ETA
    }

    ~JobTrayPanel() override {
        stopTimer();
    }

    void timerCallback() override {
        int busyCount = mJobQueue.getBusyCount();
        if (busyCount > 0) {
            mSpinnerAngle += 0.2f;
            if (mSpinnerAngle >= juce::MathConstants<float>::twoPi) {
                mSpinnerAngle -= juce::MathConstants<float>::twoPi;
            }
            mToggleButton.setButtonText("Jobs: " + juce::String(busyCount));
            mToggleButton.setColour(juce::TextButton::textColourOffId, kStatusOk);
        } else {
            mToggleButton.setButtonText("Jobs: 0");
            mToggleButton.setColour(juce::TextButton::textColourOffId, juce::Colours::grey);
        }
        mToggleButton.repaint();
        if (mPanelVisible) {
            mDrawerPanel.repaint();
        }
    }

    void resized() override {
        auto bounds = getLocalBounds();
        mToggleButton.setBounds(bounds.removeFromLeft(90).reduced(2));

        if (mPanelVisible) {
            // Position drawer panel popping up above status tray
            mDrawerPanel.setBounds(0, -220, 320, 215);
        }
    }

    class DrawerPanel : public juce::Component {
    public:
        DrawerPanel() {
            setOpaque(true);
        }

        void setJobQueue(JobQueue* queue) { mQueue = queue; }

        void paint(juce::Graphics& g) override {
            const Finish& f = MetalLookAndFeel::activeFinish(*this);
            auto r = getLocalBounds().toFloat();

            g.fillAll(f.c);
            g.setColour(f.line);
            g.drawRect(r, 1.5f);

            g.setFont(juce::Font(13.0f, juce::Font::bold));
            g.setColour(f.ink);
            g.drawText("Active & Recent Jobs", 10, 8, 200, 20, juce::Justification::left);

            if (!mQueue) return;

            auto jobs = mQueue->listJobs();
            if (jobs.empty()) {
                g.setFont(juce::Font(12.0f, juce::Font::italic));
                g.setColour(f.ink.withAlpha(0.6f));
                g.drawText("No active or recent background jobs.", 10, 40, 290, 20, juce::Justification::left);
                return;
            }

            int y = 35;
            for (size_t i = 0; i < jobs.size() && i < 4; ++i) {
                const auto& j = jobs[i];
                auto jobRect = juce::Rectangle<float>(10.0f, (float)y, 298.0f, 40.0f);

                g.setColour(f.b);
                g.fillRoundedRectangle(jobRect, 3.0f);

                g.setFont(juce::Font(11.0f, juce::Font::bold));
                g.setColour(f.ink);
                g.drawText(j.title + " (" + jobStatusToString(j.status) + ")", 16, y + 4, 200, 16, juce::Justification::left);

                // Progress Bar
                auto barRect = juce::Rectangle<float>(16.0f, (float)(y + 22), 200.0f, 10.0f);
                g.setColour(juce::Colours::black.withAlpha(0.4f));
                g.fillRoundedRectangle(barRect, 2.0f);

                auto fillRect = barRect;
                float progVal = std::clamp(static_cast<float>(j.progress), 0.0f, 1.0f);
                fillRect.setWidth(barRect.getWidth() * progVal);
                g.setColour(j.status == JobStatus::Failed ? kStatusError : (j.status == JobStatus::Done ? kStatusOk : f.glow));
                g.fillRoundedRectangle(fillRect, 2.0f);

                // ETA text
                if (j.status == JobStatus::Running && j.costEstimateSec > 0) {
                    int remSec = std::max(0, static_cast<int>(j.costEstimateSec * (1.0f - progVal)));
                    g.setFont(juce::Font(10.0f, juce::Font::plain));
                    g.setColour(f.ink.withAlpha(0.6f));
                    g.drawText("ETA ~" + juce::String(remSec) + "s", 220, y + 4, 80, 16, juce::Justification::left);
                }

                y += 44;
            }
        }

    private:
        JobQueue* mQueue{nullptr};
    };

private:
    JobQueue& mJobQueue;
    juce::TextButton mToggleButton;
    DrawerPanel mDrawerPanel;
    bool mPanelVisible{false};
    float mSpinnerAngle{0.0f};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(JobTrayPanel)
};

} // namespace MusiqueBox
