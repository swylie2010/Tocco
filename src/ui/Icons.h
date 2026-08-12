#pragma once
#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {

class Icons {
public:
    enum IconType {
        Play,
        Stop,
        Record,
        Split,
        Snap,
        Click,
        Keys,
        Loops,
        Automation,
        Mixer,
        Undo,
        Audio,
        CountIn,
        Help
    };

    static juce::Path getPathForIcon(IconType type) {
        juce::Path p;
        switch (type) {
            case Play:
                p.startNewSubPath(8.0f, 5.5f);
                p.lineTo(8.0f, 18.5f);
                p.lineTo(18.0f, 12.0f);
                p.closeSubPath();
                break;
            case Stop:
                p.addRoundedRectangle(7.0f, 7.0f, 10.0f, 10.0f, 1.5f);
                break;
            case Record:
                p.addEllipse(6.5f, 6.5f, 11.0f, 11.0f);
                break;
            case Split:
                p.addEllipse(3.6f, 4.6f, 4.8f, 4.8f);
                p.addEllipse(3.6f, 14.6f, 4.8f, 4.8f);
                p.startNewSubPath(8.1f, 8.3f); p.lineTo(19.0f, 16.6f);
                p.startNewSubPath(8.1f, 15.7f); p.lineTo(19.0f, 7.4f);
                break;
            case Snap:
                p.startNewSubPath(7.0f, 4.0f);
                p.lineTo(7.0f, 11.0f);
                p.cubicTo(7.0f, 13.76f, 9.24f, 16.0f, 12.0f, 16.0f);
                p.cubicTo(14.76f, 16.0f, 17.0f, 13.76f, 17.0f, 11.0f);
                p.lineTo(17.0f, 4.0f);
                p.startNewSubPath(7.0f, 8.0f); p.lineTo(10.5f, 8.0f);
                p.startNewSubPath(13.5f, 8.0f); p.lineTo(17.0f, 8.0f);
                break;
            case Click:
                p.startNewSubPath(9.5f, 3.5f);
                p.lineTo(14.5f, 3.5f);
                p.lineTo(18.0f, 20.0f);
                p.lineTo(6.0f, 20.0f);
                p.closeSubPath();
                p.startNewSubPath(11.5f, 14.5f);
                p.lineTo(16.0f, 7.0f);
                p.addEllipse(15.2f, 5.1f, 2.4f, 2.4f);
                break;
            case Keys:
                p.addRoundedRectangle(4.0f, 5.0f, 16.0f, 14.0f, 1.5f);
                p.startNewSubPath(9.3f, 5.0f); p.lineTo(9.3f, 13.0f);
                p.startNewSubPath(14.7f, 5.0f); p.lineTo(14.7f, 13.0f);
                break;
            case Loops:
                p.startNewSubPath(19.5f, 13.5f);
                p.cubicTo(19.5f, 17.64f, 16.14f, 21.0f, 12.0f, 21.0f);
                p.cubicTo(7.86f, 21.0f, 4.5f, 17.64f, 4.5f, 13.5f);
                p.cubicTo(4.5f, 9.36f, 7.86f, 6.0f, 12.0f, 6.0f);
                p.cubicTo(14.5f, 6.0f, 16.7f, 7.2f, 17.7f, 7.2f);
                p.startNewSubPath(20.0f, 3.5f);
                p.lineTo(20.0f, 8.0f);
                p.lineTo(15.5f, 8.0f);
                break;
            case Automation:
                p.startNewSubPath(3.0f, 16.0f);
                p.cubicTo(6.5f, 16.0f, 8.5f, 8.0f, 12.0f, 8.0f);
                p.cubicTo(15.5f, 8.0f, 17.5f, 16.0f, 21.0f, 16.0f);
                p.addEllipse(5.1f, 11.6f, 2.8f, 2.8f);
                p.addEllipse(16.1f, 11.6f, 2.8f, 2.8f);
                break;
            case Mixer:
                p.startNewSubPath(6.0f, 4.0f); p.lineTo(6.0f, 20.0f);
                p.startNewSubPath(12.0f, 4.0f); p.lineTo(12.0f, 20.0f);
                p.startNewSubPath(18.0f, 4.0f); p.lineTo(18.0f, 20.0f);
                p.startNewSubPath(4.0f, 13.5f); p.lineTo(8.0f, 13.5f);
                p.startNewSubPath(10.0f, 7.5f); p.lineTo(14.0f, 7.5f);
                p.startNewSubPath(16.0f, 16.0f); p.lineTo(20.0f, 16.0f);
                break;
            case Undo:
                p.startNewSubPath(8.0f, 5.0f);
                p.lineTo(4.0f, 9.0f);
                p.lineTo(8.0f, 13.0f);
                p.startNewSubPath(4.0f, 9.0f);
                p.lineTo(13.5f, 9.0f);
                p.cubicTo(17.1f, 9.0f, 20.0f, 11.9f, 20.0f, 15.5f);
                p.lineTo(20.0f, 19.0f);
                break;
            case Audio:
                p.startNewSubPath(4.0f, 10.0f); p.lineTo(4.0f, 14.0f);
                p.startNewSubPath(8.0f, 7.0f); p.lineTo(8.0f, 17.0f);
                p.startNewSubPath(12.0f, 4.0f); p.lineTo(12.0f, 20.0f);
                p.startNewSubPath(16.0f, 8.0f); p.lineTo(16.0f, 16.0f);
                p.startNewSubPath(20.0f, 10.5f); p.lineTo(20.0f, 13.5f);
                break;
            case CountIn:
                p.addEllipse(5.0f, 5.0f, 14.0f, 14.0f);
                p.startNewSubPath(12.0f, 2.0f); p.lineTo(12.0f, 5.0f);
                p.startNewSubPath(10.0f, 2.0f); p.lineTo(14.0f, 2.0f);
                p.startNewSubPath(12.0f, 12.0f); p.lineTo(12.0f, 8.0f);
                p.startNewSubPath(12.0f, 12.0f); p.lineTo(15.0f, 12.0f);
                break;
            case Help:
                p.addEllipse(3.0f, 3.0f, 18.0f, 18.0f);
                p.startNewSubPath(9.0f, 9.0f);
                p.cubicTo(9.0f, 6.5f, 15.0f, 6.5f, 15.0f, 9.0f);
                p.cubicTo(15.0f, 11.0f, 12.0f, 12.0f, 12.0f, 14.0f);
                p.startNewSubPath(12.0f, 16.5f); p.lineTo(12.0f, 17.0f);
                break;
        }
        return p;
    }

    static void drawIcon(juce::Graphics& g, IconType type, juce::Rectangle<float> bounds,
                         juce::Colour mainColour, bool drawShadow = true)
    {
        juce::Path p = getPathForIcon(type);
        
        // Scale and center the path within the bounds
        auto pathBounds = p.getBounds();
        float scale = std::min(bounds.getWidth() / 24.0f, bounds.getHeight() / 24.0f);
        p.applyTransform(juce::AffineTransform::scale(scale)
                         .translated(bounds.getX() + (bounds.getWidth() - 24.0f * scale) * 0.5f,
                                     bounds.getY() + (bounds.getHeight() - 24.0f * scale) * 0.5f));

        if (drawShadow) {
            // 2a Etched: 1px white drop shadow below
            g.setColour(juce::Colours::white.withAlpha(0.6f));
            juce::Path shadowPath = p;
            shadowPath.applyTransform(juce::AffineTransform::translation(0.0f, 1.0f));
            if (type == Play || type == Stop || type == Record) {
                g.fillPath(shadowPath);
            } else {
                g.strokePath(shadowPath, juce::PathStrokeType(2.0f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
            }
        }

        // Main icon draw
        g.setColour(mainColour);
        if (type == Play || type == Stop || type == Record) {
            g.fillPath(p);
        } else {
            g.strokePath(p, juce::PathStrokeType(2.0f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));
        }
    }
};

} // namespace MusiqueBox
