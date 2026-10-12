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
#include <vector>

#include <agent/GuestServiceClient.h>
#include <state/CommandVocabulary.h>

namespace MusiqueBox {

/**
 * The jobs the drawer lists, in the order it lists them: work waiting or running
 * first (in queue order), then stopped work that can be resumed, then finished
 * work, newest first.
 * WHY: the queue keeps every job of the session. Listed oldest-first, the drawer
 * showed four long-finished jobs forever, so a new export had no row and no
 * Cancel button (found by Check My Controls, 2026-09-16).
 * Input: the queue. Output: a snapshot copy. No side effects.
 */
inline std::vector<Job> jobsForDrawer(const JobQueue& queue) {
    auto jobs = queue.listJobs();
    const auto rank = [](JobStatus status) {
        if (status == JobStatus::Running || status == JobStatus::Queued) return 0;
        return status == JobStatus::Unfinished ? 1 : 2;
    };
    std::vector<Job> ordered;
    ordered.reserve(jobs.size());
    for (int wanted = 0; wanted <= 1; ++wanted)
        for (const auto& job : jobs)
            if (rank(job.status) == wanted) ordered.push_back(job);
    for (auto it = jobs.rbegin(); it != jobs.rend(); ++it)
        if (rank(it->status) == 2) ordered.push_back(*it);
    return ordered;
}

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
            if (mPanelVisible) {
                if (auto* topComp = getTopLevelComponent()) {
                    if (mDrawerPanel.getParentComponent() != topComp) {
                        topComp->addAndMakeVisible(mDrawerPanel);
                    }
                    int drawerH = getDrawerHeight();
                    auto pt = topComp->getLocalPoint(this, juce::Point<int>(getWidth() - 280, -drawerH));
                    mDrawerPanel.setBounds(pt.x, pt.y, 280, drawerH);
                    mDrawerPanel.setVisible(true);
                    mDrawerPanel.toFront(true);
                    mDrawerPanel.refreshButtons();
                } else {
                    mDrawerPanel.setVisible(true);
                }
            } else {
                mDrawerPanel.setVisible(false);
            }
            resized();
        };
        addAndMakeVisible(mToggleButton);

        mDrawerPanel.setJobQueue(&mJobQueue);
        mDrawerPanel.setVisible(false);

        startTimer(200); // 5 Hz refresh for progress & ETA
    }

    ~JobTrayPanel() override {
        stopTimer();
    }

    void setOnResumeJob(std::function<void(const std::string&)> cb) {
        mDrawerPanel.setOnResumeJob(cb);
    }
    void setOnDiscardJob(std::function<void(const std::string&)> cb) {
        mDrawerPanel.setOnDiscardJob(cb);
    }

    /** The "Jobs: N" button that opens and closes the drawer. */
    juce::TextButton& drawerToggleButton() { return mToggleButton; }

    /** The Cancel button the drawer is showing for this job right now, or nullptr
        when the drawer offers none (closed, job finished, or job not listed). */
    juce::Button* cancelButtonForJob(const std::string& jobId) { return mDrawerPanel.cancelButtonFor(jobId); }

    int getDrawerHeight() const {
        auto jobs = jobsForDrawer(mJobQueue);
        if (jobs.empty()) return 85;
        size_t count = std::min(jobs.size(), (size_t)4);
        int h = static_cast<int>(35 + 44 * count + 10);
        if (jobs.size() > 4) {
            h += 22;
        }
        return h;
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
            mDrawerPanel.refreshButtons();
            mDrawerPanel.repaint();
        }
    }

    void resized() override {
        auto bounds = getLocalBounds();
        mToggleButton.setBounds(bounds.removeFromLeft(90).reduced(2));

        if (mPanelVisible) {
            if (auto* topComp = getTopLevelComponent()) {
                int drawerH = getDrawerHeight();
                auto pt = topComp->getLocalPoint(this, juce::Point<int>(getWidth() - 280, -drawerH));
                mDrawerPanel.setBounds(pt.x, pt.y, 280, drawerH);
            }
        }
    }

    class DrawerPanel : public juce::Component {
    public:
        DrawerPanel() {
            setOpaque(true);
        }

        void setJobQueue(JobQueue* queue) { mQueue = queue; }
        juce::Button* cancelButtonFor(const std::string& jobId) {
            for (auto& button : mActionButtons)
                if (button->getComponentID() == juce::String("cancel:" + jobId)) return button.get();
            return nullptr;
        }
        void setOnResumeJob(std::function<void(const std::string&)> cb) { mOnResumeJob = cb; }
        void setOnDiscardJob(std::function<void(const std::string&)> cb) { mOnDiscardJob = cb; }

        void refreshButtons() {
            mActionButtons.clear();
            if (!mQueue) return;

            auto jobs = jobsForDrawer(*mQueue);
            int y = 35;
            for (size_t i = 0; i < jobs.size() && i < 4; ++i) {
                const auto& j = jobs[i];
                std::string jobId = j.jobId;
                if (j.status == JobStatus::Queued || j.status == JobStatus::Running) {
                    auto btn = std::make_unique<juce::TextButton>("Cancel");
                    // Named per job so a screen reader (and Check My Controls) can
                    // tell WHICH job this Cancel stops.
                    btn->setComponentID("cancel:" + jobId);
                    btn->setTitle("Cancel " + j.title);
                    btn->setColour(juce::TextButton::buttonColourId, juce::Colours::red.withAlpha(0.25f));
                    btn->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
                    btn->setBounds(205, y + 16, 65, 18);
                    btn->onClick = [this, jobId]() {
                        CancelJobCommand command(jobId, mQueue,
                            GuestServiceClient::getActiveInstance());
                        ProjectState runtimeOnly;
                        command.execute(runtimeOnly);
                    };
                    addAndMakeVisible(btn.get());
                    mActionButtons.push_back(std::move(btn));
                } else if (j.status == JobStatus::Unfinished) {
                    auto btnResume = std::make_unique<juce::TextButton>("Resume");
                    btnResume->setColour(juce::TextButton::buttonColourId, juce::Colours::green.withAlpha(0.35f));
                    btnResume->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
                    btnResume->setBounds(135, y + 16, 60, 18);
                    btnResume->onClick = [this, jobId]() {
                        if (mOnResumeJob) {
                            mOnResumeJob(jobId);
                        } else if (mQueue != nullptr) {
                            ResumeJobCommand cmd(jobId, mQueue);
                            ProjectState dummy;
                            cmd.execute(dummy);
                        }
                    };
                    addAndMakeVisible(btnResume.get());
                    mActionButtons.push_back(std::move(btnResume));

                    auto btnDiscard = std::make_unique<juce::TextButton>("Discard");
                    btnDiscard->setColour(juce::TextButton::buttonColourId, juce::Colours::red.withAlpha(0.25f));
                    btnDiscard->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
                    btnDiscard->setBounds(200, y + 16, 65, 18);
                    btnDiscard->onClick = [this, jobId]() {
                        if (mOnDiscardJob) {
                            mOnDiscardJob(jobId);
                        } else if (mQueue != nullptr) {
                            DiscardJobCommand cmd(jobId, mQueue);
                            ProjectState dummy;
                            cmd.execute(dummy);
                        }
                    };
                    addAndMakeVisible(btnDiscard.get());
                    mActionButtons.push_back(std::move(btnDiscard));
                }
                y += 44;
            }
        }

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

            auto jobs = jobsForDrawer(*mQueue);
            if (jobs.empty()) {
                g.setFont(juce::Font(12.0f, juce::Font::italic));
                g.setColour(f.ink.withAlpha(0.6f));
                g.drawText("No active or recent background jobs.", 10, 40, 260, 20, juce::Justification::left);
                return;
            }

            int y = 35;
            for (size_t i = 0; i < jobs.size() && i < 4; ++i) {
                const auto& j = jobs[i];
                auto jobRect = juce::Rectangle<float>(10.0f, (float)y, 260.0f, 40.0f);

                g.setColour(f.b);
                g.fillRoundedRectangle(jobRect, 3.0f);

                g.setFont(juce::Font(11.0f, juce::Font::bold));
                g.setColour(f.ink);
                g.drawText(j.title + " (" + jobStatusToString(j.status) + ")", 16, y + 4, 200, 16, juce::Justification::left);

                // Progress Bar (not while waiting for memory: the words take its place, on the
                // panel's own background, where the Finish's ink colour is measured to read).
                const bool waiting = j.status == JobStatus::Running && !j.waitingFor.empty();
                float progVal = std::clamp(static_cast<float>(j.progress), 0.0f, 1.0f);
                if (!waiting) {
                    auto barRect = juce::Rectangle<float>(16.0f, (float)(y + 22), 200.0f, 10.0f);
                    g.setColour(juce::Colours::black.withAlpha(0.4f));
                    g.fillRoundedRectangle(barRect, 2.0f);
                    auto fillRect = barRect;
                    fillRect.setWidth(barRect.getWidth() * progVal);
                    g.setColour(j.status == JobStatus::Failed ? kStatusError : (j.status == JobStatus::Done ? kStatusOk : f.glow));
                    g.fillRoundedRectangle(fillRect, 2.0f);
                }

                // ETA / Error text
                if (j.status == JobStatus::Failed && !j.error.empty()) {
                    g.setFont(juce::Font(10.0f, juce::Font::italic));
                    g.setColour(kStatusError);
                    g.drawText("ERROR: " + j.error, 16, y + 22, 240, 16, juce::Justification::left);
                } else if (waiting) {
                    // F53 s3: paused for memory -- the words replace the bar, not an ETA that is not moving.
                    g.setFont(juce::Font(12.0f, juce::Font::plain));
                    g.setColour(f.ink);
                    g.drawText("Waiting for memory", 16, y + 20, 185, 16, juce::Justification::left);
                } else if (j.status == JobStatus::Running && j.costEstimateSec > 0) {
                    int remSec = std::max(0, static_cast<int>(j.costEstimateSec * (1.0f - progVal)));
                    g.setFont(juce::Font(10.0f, juce::Font::plain));
                    g.setColour(f.ink.withAlpha(0.6f));
                    g.drawText("ETA ~" + juce::String(remSec) + "s", 220, y + 4, 80, 16, juce::Justification::left);
                }

                y += 44;
            }

            if (jobs.size() > 4) {
                int hiddenCount = static_cast<int>(jobs.size() - 4);
                g.setFont(juce::Font(11.0f, juce::Font::italic));
                g.setColour(f.ink.withAlpha(0.7f));
                g.drawText("+" + juce::String(hiddenCount) + " more job(s) hidden", 10, y + 2, 260, 18, juce::Justification::centred);
            }
        }

    private:
        JobQueue* mQueue{nullptr};
        std::function<void(const std::string&)> mOnResumeJob;
        std::function<void(const std::string&)> mOnDiscardJob;
        std::vector<std::unique_ptr<juce::TextButton>> mActionButtons;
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
