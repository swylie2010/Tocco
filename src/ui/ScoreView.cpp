#include <ui/ScoreView.h>
#include <state/CommandVocabulary.h>
#include <juce_gui_extra/juce_gui_extra.h>

namespace MusiqueBox {

ScoreView::ScoreView(ProjectState& project, std::function<void()> onCloseCallback)
    : mProject(project), mOnClose(onCloseCallback)
{
    addAndMakeVisible(mCloseButton);
    mCloseButton.onClick = [this] { if (mOnClose) mOnClose(); };

    addAndMakeVisible(mPrintButton);
    mPrintButton.onClick = [this] { printScore(); };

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
    mZoomSlider.setPopupDisplayEnabled(true, false, this);
    mZoomSlider.setTooltip("Score zoom percentage");
    mZoomSlider.addListener(this);

    addAndMakeVisible(mZoomLabel);
    mZoomLabel.setText("Zoom", juce::dontSendNotification);
    mZoomLabel.setColour(juce::Label::textColourId, juce::Colours::white);

    loadVerovio();
}

ScoreView::~ScoreView() {
    mTrackSelector.removeListener(this);
    mZoomSlider.removeListener(this);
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

void ScoreView::refreshScore() {
    if (!mVerovioLoaded || !mToolkit) return;

    std::string errorMsg;
    std::string xml = ExportMusicXmlCommand::generateMusicXml(mProject, mSelectedTrackId, errorMsg);
    if (xml.empty()) {
        mCurrentDrawable.reset();
        mTotalPages = 1;
        mCurrentPage = 1;
        updatePageLabel();
        repaint();
        return;
    }

    std::string jsonOptions = "{\"pageHeight\":2970,\"pageWidth\":2100,\"pageMarginTop\":150,\"pageMarginLeft\":150,\"pageMarginRight\":150,\"pageMarginBottom\":150,\"scale\":" + std::to_string(static_cast<int>(mZoomScale)) + "}";
    mToolkit->SetOptions(jsonOptions);

    if (mToolkit->LoadData(xml)) {
        mTotalPages = mToolkit->GetPageCount();
        if (mCurrentPage > mTotalPages) mCurrentPage = mTotalPages;
        if (mCurrentPage < 1) mCurrentPage = 1;
        renderCurrentPage();
    }
}

void ScoreView::renderCurrentPage() {
    if (!mToolkit) return;
    
    mCurrentSvg = mToolkit->RenderToSVG(mCurrentPage);
    mCurrentDrawable = juce::Drawable::createFromSVGString(mCurrentSvg);
    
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
    bounds.removeFromTop(40); // space for toolbar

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
}

void ScoreView::resized() {
    auto bounds = getLocalBounds();
    auto topBar = bounds.removeFromTop(40).reduced(5);

    mCloseButton.setBounds(topBar.removeFromRight(80));
    topBar.removeFromRight(10);
    mPrintButton.setBounds(topBar.removeFromRight(80));
    
    topBar.removeFromRight(30);
    mZoomSlider.setBounds(topBar.removeFromRight(120));
    mZoomLabel.setBounds(topBar.removeFromRight(50));

    topBar.removeFromLeft(10);
    mTrackSelector.setBounds(topBar.removeFromLeft(180));

    // Centered navigation elements
    int centerWidth = 200;
    int startX = (getWidth() - centerWidth) / 2;
    mPrevPageButton.setBounds(startX, 5, 30, 30);
    mPageLabel.setBounds(startX + 35, 5, 100, 30);
    mNextPageButton.setBounds(startX + 140, 5, 30, 30);
}

void ScoreView::printScore() {
    if (!mToolkit) return;

    mFileChooser = std::make_unique<juce::FileChooser>(
        "Export PDF File",
        juce::File::getSpecialLocation(juce::File::userDocumentsDirectory),
        "*.pdf"
    );
    mFileChooser->launchAsync(juce::FileBrowserComponent::saveMode | juce::FileBrowserComponent::canSelectFiles,
        [this](const juce::FileChooser& fc) {
            juce::File outputFile = fc.getResult();
            if (outputFile.getFullPathName().isEmpty()) return;
            
            // Write SVGs to temporary HTML
            juce::File tempHtml = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_score_print.html");
            std::unique_ptr<juce::FileOutputStream> out(tempHtml.createOutputStream());
            if (!out) {
                juce::AlertWindow::showMessageBoxAsync (
                    juce::MessageBoxIconType::WarningIcon,
                    "Print Error",
                    "Failed to create temporary file for printing.",
                    "OK"
                );
                return;
            }

            auto writeRaw = [&](const std::string& s) {
                out->write(s.data(), s.size());
            };

            writeRaw("<!DOCTYPE html><html><head><style>@page{size:A4 portrait;margin:0;}body{margin:0;padding:0;}");
            writeRaw(".page{width:210mm;height:297mm;page-break-after:always;display:flex;justify-content:center;align-items:center;}");
            writeRaw("svg{width:100%;height:100%;}</style></head><body>");

            for (int p = 1; p <= mTotalPages; ++p) {
                writeRaw("<div class=\"page\">" + mToolkit->RenderToSVG(p) + "</div>");
            }
            writeRaw("</body></html>");
            out.reset(); // close stream

            // Resolve Microsoft Edge path from Registry if on Windows
            juce::String edgePath;
#if JUCE_WINDOWS
            edgePath = juce::WindowsRegistry::getValue ("HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\msedge.exe\\");
#endif
            juce::File edgeExe (edgePath);
            if (!edgeExe.existsAsFile()) {
                edgeExe = juce::File ("C:\\Program Files (x86)\\Microsoft\\Edge\\Application\\msedge.exe");
            }

            if (!edgeExe.existsAsFile()) {
                juce::AlertWindow::showMessageBoxAsync (
                    juce::MessageBoxIconType::WarningIcon,
                    "Print Error",
                    "Microsoft Edge was not found on this system. Edge is required to print to PDF.",
                    "OK"
                );
                tempHtml.deleteFile();
                return;
            }

            // Execute Edge print-to-pdf
            juce::StringArray args;
            args.add(edgeExe.getFullPathName());
            args.add("--headless");
            args.add("--disable-gpu");
            args.add("--print-to-pdf=" + outputFile.getFullPathName());
            args.add(tempHtml.getFullPathName());

            juce::ChildProcess proc;
            bool runSuccess = false;
            if (proc.start(args)) {
                if (proc.waitForProcessToFinish(-1)) {
                    if (proc.getExitCode() == 0) {
                        runSuccess = true;
                    }
                }
            }

            if (!runSuccess) {
                juce::AlertWindow::showMessageBoxAsync (
                    juce::MessageBoxIconType::WarningIcon,
                    "Print Error",
                    "Failed to export PDF using Microsoft Edge.",
                    "OK"
                );
            }
            
            tempHtml.deleteFile();
        });
}

} // namespace MusiqueBox
