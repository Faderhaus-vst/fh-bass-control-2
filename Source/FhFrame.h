#pragma once

// Fenster von FH Bass Control 2 im Look der FH Profi-Linie (2-themes/HANDOFF.md §1), ohne das Kit zu ändern:
// pb::pro::Editor ist fest 960 x 600 mit neutralem Grund. Bass Control 2 braucht 1200 x 860, warmen Grund und zwei
// Schimmer (oben und unten). Dieser Rahmen baut Kopf und Fuß wie der Kit-Editor (gleiche Maße, gleiche Bauteile:
// PresetCapsule, Pills, Session für A/B und Undo/Redo, Bypass-Dimmung, Hell/Dunkel nach Windows), nur mit eigener
// Designgröße. Fenster frei skalierbar mit festem Seitenverhältnis, Breite gemerkt im State (proEditorWidth).

#include "FhPro.h"
#include "PbPlugin.h"
#include "PbI18n.h"

namespace bc2ui
{
    namespace pro = pb::pro;

    /** Amber (dunkel #FFA235, hell #A85300, kleine Schrift hell #9A4C00). */
    inline pro::Accent amber() { return { juce::Colour (0xffffa235), juce::Colour (0xffa85300), juce::Colour (0xff9a4c00) }; }

    /** Tokens der Profi-Linie mit warmem Grund (dunkel #18171A -> #0E0D0E, hell #FBFAF8 -> #EEECE8). */
    inline const pro::Tokens& warmTokens (bool dark)
    {
        static const pro::Tokens d = []
        {
            auto t = pro::Tokens::get (true);
            t.bgTop = juce::Colour (0xff18171a);
            t.bgBottom = juce::Colour (0xff0e0d0e);
            t.glowBase = t.bgBottom;
            t.panel = juce::Colour::fromFloatRGBA (8.0f / 255.0f, 8.0f / 255.0f, 9.0f / 255.0f, 0.55f);
            t.chipBg = juce::Colour (0xff0e0c0c);
            return t;
        }();
        static const pro::Tokens l = []
        {
            auto t = pro::Tokens::get (false);
            t.bgTop = juce::Colour (0xfffbfaf8);
            t.bgBottom = juce::Colour (0xffeeece8);
            t.glowBase = t.bgBottom;
            t.panel = juce::Colours::white.withAlpha (0.72f);
            return t;
        }();
        return dark ? d : l;
    }

    inline pro::Look warmLook (bool dark, bool bypassed = false)
    {
        auto l = pro::Look::make (dark, amber(), bypassed);
        l.t = &warmTokens (dark);
        return l;
    }

    //==============================================================================
    class Frame : public juce::AudioProcessorEditor,
                  private juce::Timer,
                  private juce::ChangeListener,
                  private pb::i18n::Listener
    {
    public:
        static constexpr int designW = 1200, designH = 860, headH = 48, footH = 30;
        static constexpr int contentY = headH + 1, contentH = designH - headH - 1 - footH - 1;   // 49, 780
        static constexpr int minW = 840, maxW = 2400;

        explicit Frame (pb::Processor& p)
            : juce::AudioProcessorEditor (p), processor (p), session (pro::Session::of (p)), root (*this)
        {
            addAndMakeVisible (root);
            setLookAndFeel (&lookAndFeel);
            updateLook();
            ds::Theme::get().addChangeListener (this);

            const int saved = (int) p.params.state.getProperty ("proEditorWidth", designW);
            setResizable (true, true);
            setResizeLimits (minW, minW * designH / designW, maxW, maxW * designH / designW);
            if (auto* c = getConstrainer())
                c->setFixedAspectRatio ((double) designW / (double) designH);
            const int w = juce::jlimit (minW, maxW, saved);
            setSize (w, w * designH / designW);
        }

        ~Frame() override
        {
            stopTimer();
            ds::Theme::get().removeChangeListener (this);
            setLookAndFeel (nullptr);
        }

        /** Fläche des Plugins (Design-Pixel 1200 x 780 unter der Kopflinie). Wird bei Bypass gedimmt. */
        juce::Component& content()                 { return root.content; }
        const pro::Look& look() const              { return root.look; }
        float getScale() const                     { return (float) getWidth() / (float) designW; }
        void setHintKey (const juce::String& k)    { root.footer.hintKey = k; root.footer.repaint(); }

        void resized() override
        {
            const float s = getScale();
            root.setTransform (juce::AffineTransform::scale (s));
            root.setBounds (0, 0, designW, designH);
            lookAndFeel.setLook (root.look, s);
            if (getWidth() >= minW)
                processor.params.state.setProperty ("proEditorWidth", getWidth(), nullptr);
        }

        void paint (juce::Graphics& g) override { g.fillAll (root.look.tokens().bgBottom); }

        /** Strg+S/Cmd+S: Preset speichern wie das Speichern-Symbol der Kapsel. */
        bool keyPressed (const juce::KeyPress& key) override
        {
            if (! pro::isSaveShortcut (key))
                return false;
            root.header.presets.save();
            return true;
        }

    protected:
        /** Inhalt neu anordnen (nach Sprachwechsel). */
        virtual void layoutContent() {}
        /** 30-Hz-Takt (Message-Thread). */
        virtual void tick() {}

        /** Erst aufrufen, wenn die Unterklasse fertig gebaut ist (Timer ruft tick()). */
        void start()
        {
            setWantsKeyboardFocus (true);   // Strg+S: Klicks holen den Fokus hierher, Tasten aus Kindern steigen auf
            timerCallback();
            startTimerHz (30);
        }

        pb::Processor& processor;

    private:
        //==========================================================================
        class Content : public juce::Component, public pro::LookHolder
        {
        public:
            Content() { setInterceptsMouseClicks (false, true); }
        };

        class Header : public juce::Component, public juce::SettableTooltipClient
        {
        public:
            explicit Header (Frame& f) : frame (f), presets (f.processor.presets(), f.session)
            {
                addAndMakeVisible (presets);
            }

            void resized() override { presets.setBounds (presetArea().toNearestInt()); }

            juce::Rectangle<float> bypassBox() const   { return { (float) designW - 12.0f - 30.0f, 9.0f, 30.0f, 30.0f }; }
            juce::Rectangle<float> latencyBox() const
            {
                if (! frame.processor.showsLatency())
                    return bypassBox().withWidth (0.0f).translated (-10.0f, 0.0f);
                // Feste Breite (Platz für "888.8 ms"), sonst verschiebt eine längere Latenz die ganze Kopfzeile
                const auto f = pro::font (11.5f, pro::Weight::semiBold, 0.0f, true);
                const float w = std::ceil (juce::jmax (pro::textWidth (f, "888.8 ms"), pro::textWidth (f, latencyText)) + 18.0f);
                return { bypassBox().getX() - 10.0f - w, 13.0f, w, 22.0f };
            }
            juce::Rectangle<float> redoBox() const     { return { latencyBox().getX() - 10.0f - 28.0f, 10.0f, 28.0f, 28.0f }; }
            juce::Rectangle<float> undoBox() const     { return { redoBox().getX() - 10.0f - 28.0f, 10.0f, 28.0f, 28.0f }; }
            juce::Rectangle<float> abBox() const
            {
                const float w = pro::Pills::itemWidth ("A", 8, 12.0f) + 2.0f + pro::Pills::itemWidth ("B", 8, 12.0f);
                return { undoBox().getX() - 10.0f - w, 13.0f, w, 22.0f };
            }
            float leftEnd() const
            {
                return 16.0f + 20.0f + 10.0f + pro::textWidth (pro::font (12.0f, pro::Weight::bold, 0.2f), "FH") + 7.0f
                       + pro::textWidth (pro::font (21.0f, pro::Weight::bold, -0.01f), headName());
            }
            juce::Rectangle<float> presetArea() const
            {
                const float l = leftEnd() + 10.0f, r = abBox().getX() - 10.0f, w = (float) pro::PresetCapsule::width;
                return { l + juce::jmax (0.0f, (r - l - w) * 0.5f), 0.0f, w, (float) headH };
            }

            static juce::String headName()
            {
                auto n = juce::String (JucePlugin_Name).upToLastOccurrenceOf (" (test)", false, false);
                if (n.startsWith ("FH ") || n.startsWith ("PB "))
                    n = n.substring (3);
                return n;
            }

            void paint (juce::Graphics& g) override
            {
                using namespace juce;
                const auto& look = frame.look();
                const auto& T = look.tokens();
                const auto mouse = getMouseXYRelative().toFloat();
                const bool over = isMouseOver (true);

                static const Path mark = Drawable::parseSVGPath (
                    "M2.5 8.35C2.5 7.88 2.83 7.3 3.23 7.06L9.38 3.37C9.72 3.17 10.28 3.17 10.62 3.37L16.77 7.06C17.17 7.3 17.5 7.88 17.5 8.35"
                    "V14.35C17.5 15.26 16.76 16 15.85 16H4.15C3.24 16 2.5 15.26 2.5 14.35ZM7 10.5C6.45 10.5 6 10.95 6 11.5C6 12.05 6.45 12.5 7 12.5"
                    "H13C13.55 12.5 14 12.05 14 11.5C14 10.95 13.55 10.5 13 10.5ZM11 17.25V18.5C11 19.05 10.55 19.5 10 19.5C9.45 19.5 9 19.05 9 18.5"
                    "V17.25ZM10 0.5C10.55 0.5 11 0.95 11 1.5V2.02L10.81 1.9C10.37 1.61 9.63 1.61 9.19 1.9L9 2.02V1.5C9 0.95 9.45 0.5 10 0.5Z");
                g.setColour (T.text);
                g.fillPath (mark, AffineTransform::translation (16.0f, 14.0f));

                const auto fhFont = pro::font (12.0f, pro::Weight::bold, 0.2f);
                const auto nameFont = pro::font (21.0f, pro::Weight::bold, -0.01f);
                const float baseline = 24.0f + (nameFont.getAscent() - nameFont.getDescent()) * 0.5f;
                g.setFont (fhFont);
                g.setColour (T.muted);
                g.drawSingleLineText ("FH", 46, roundToInt (baseline));
                g.setFont (nameFont);
                g.setColour (look.accText());
                g.drawSingleLineText (headName(), roundToInt (46.0f + pro::textWidth (fhFont, "FH") + 7.0f), roundToInt (baseline));

                pro::Pills::draw (g, abBox(), { "A", "B" }, frame.session.activeSlot(), 22, 8, 12.0f, 2.0f, look);

                for (int i = 0; i < 2; ++i)
                {
                    const auto box = i == 0 ? undoBox() : redoBox();
                    const bool can = i == 0 ? frame.session.canUndo() : frame.session.canRedo();
                    if (over && can && box.contains (mouse))
                    {
                        g.setColour (T.ctrl);
                        g.fillRoundedRectangle (box, 6.0f);
                    }
                    const auto ic = box.withSizeKeepingCentre (14.0f, 14.0f);
                    Path p = Drawable::parseSVGPath (i == 0 ? "M5 4L2.5 6.5 5 9M3 6.5h6.5a3.5 3.5 0 0 1 0 7H7"
                                                            : "M11 4l2.5 2.5L11 9M13 6.5H6.5a3.5 3.5 0 0 0 0 7H9");
                    p.applyTransform (AffineTransform::scale (14.0f / 16.0f).translated (ic.getX(), ic.getY()));
                    g.setColour (can ? T.muted : T.muted.withMultipliedAlpha (0.45f));
                    g.strokePath (p, PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded));
                }

                if (frame.processor.showsLatency())
                {
                    const auto lb = latencyBox();
                    g.setColour (T.ctrl);
                    g.fillRoundedRectangle (lb, 11.0f);
                    pro::drawText (g, latencyText, lb, pro::font (11.5f, pro::Weight::semiBold, 0.0f, true), T.muted);
                }

                const auto bb = bypassBox();
                const auto acc = warmLook (look.dark).acc();
                Path circle;
                circle.addEllipse (bb.reduced (0.75f));
                if (! bypassed)
                {
                    DropShadow (acc.withAlpha (0.35f), 10, {}).drawForPath (g, circle);
                    g.setColour (acc.withAlpha (look.dark ? 0.14f : 0.10f));
                    g.fillPath (circle);
                }
                g.setColour (bypassed ? T.line2 : acc);
                g.strokePath (circle, PathStrokeType (1.5f));
                Path power = Drawable::parseSVGPath ("M8 2v5.5M4.4 4.6a5 5 0 1 0 7.2 0");
                const auto pi = bb.withSizeKeepingCentre (14.0f, 14.0f);
                power.applyTransform (AffineTransform::scale (14.0f / 16.0f).translated (pi.getX(), pi.getY()));
                g.setColour (bypassed ? T.faint : acc);
                g.strokePath (power, PathStrokeType (1.8f, PathStrokeType::curved, PathStrokeType::rounded));
            }

            void mouseMove (const juce::MouseEvent&) override { repaint(); }
            void mouseExit (const juce::MouseEvent&) override { repaint(); }

            void mouseUp (const juce::MouseEvent& e) override
            {
                if (! e.mouseWasClicked())
                    return;
                const auto p = e.position;
                if (bypassBox().expanded (2.0f).contains (p))
                {
                    if (auto* b = frame.processor.getBypassParameter())
                    {
                        b->beginChangeGesture();
                        b->setValueNotifyingHost (b->getValue() > 0.5f ? 0.0f : 1.0f);
                        b->endChangeGesture();
                    }
                }
                else if (undoBox().contains (p)) frame.session.undo();
                else if (redoBox().contains (p)) frame.session.redo();
                else if (abBox().contains (p))
                    frame.session.selectSlot (p.x < abBox().getX() + pro::Pills::itemWidth ("A", 8, 12.0f) + 1.0f ? 0 : 1);
                repaint();
            }

            juce::String getTooltip() override
            {
                const auto p = getMouseXYRelative().toFloat();
                if (bypassBox().contains (p))  return pb::tr ("kit.bypass.tip");
                if (latencyBox().contains (p)) return pb::tr ("kit.latency.tip");
                if (undoBox().contains (p))    return pb::tr ("pro.undo");
                if (redoBox().contains (p))    return pb::tr ("pro.redo");
                if (abBox().contains (p))      return pb::tr ("pro.ab.tip");
                return {};
            }

            Frame& frame;
            pro::PresetCapsule presets;
            juce::String latencyText { "0 ms" };
            bool bypassed = false;
        };

        class Footer : public juce::Component
        {
        public:
            explicit Footer (Frame& f) : frame (f) { setInterceptsMouseClicks (false, false); }

            float meterX() const { return (float) getWidth() - 10.0f - 44.0f; }

            void paint (juce::Graphics& g) override
            {
                const auto& look = frame.look();
                const auto& T = look.tokens();
                if (hintKey.isNotEmpty())
                    pro::drawText (g, pb::tr (hintKey), { 10.0f, 0.0f, meterX() - 22.0f, (float) getHeight() }, pro::font (12.0f), T.muted,
                                   juce::Justification::centredLeft);
                for (int i = 0; i < 2; ++i)
                {
                    const auto track = juce::Rectangle<float> (meterX(), (float) getHeight() * 0.5f - 4.5f + (float) i * 6.0f, 44.0f, 3.0f);
                    g.setColour (T.track);
                    g.fillRoundedRectangle (track, 1.5f);
                    const float level = juce::jlimit (0.0f, 1.0f, ((i == 0 ? inDb : outDb) + 60.0f) / 60.0f);
                    if (level > 0.0f)
                    {
                        g.setColour (i == 0 ? T.faint : look.acc());
                        g.fillRoundedRectangle (track.withWidth (juce::jmax (2.0f, 44.0f * level)), 1.5f);
                    }
                }
            }

            Frame& frame;
            juce::String hintKey;
            float inDb = -100.0f, outDb = -100.0f;
        };

        class Root : public juce::Component, public pro::LookHolder
        {
        public:
            explicit Root (Frame& f) : header (f), footer (f)
            {
                setSize (designW, designH);
                addAndMakeVisible (content);
                addAndMakeVisible (header);
                addAndMakeVisible (footer);
                content.setBounds (0, contentY, designW, contentH);
                header.setBounds (0, 0, designW, headH);
                footer.setBounds (0, designH - footH, designW, footH);
            }

            void paint (juce::Graphics& g) override
            {
                using namespace juce;
                const auto& T = look.tokens();
                const auto acc = warmLook (look.dark).acc();
                const auto b = getLocalBounds().toFloat();
                g.setGradientFill (ColourGradient::vertical (T.bgTop, 0.0f, T.bgBottom, b.getHeight()));
                g.fillRect (b);

                // Zwei Schimmer (Mockup sWin): unten 70 % x 40 % bei 50 % / 112 %, A(.16) / A(.10), aus bis 70 %;
                // oben 90 % x 60 % bei 50 % / -12 %, A(.12) / A(.08), aus bis 60 %
                const auto glow = [&] (float wRel, float hRel, float cyRel, float alpha, double stop)
                {
                    const float rx = wRel * b.getWidth(), ry = hRel * b.getHeight();
                    const Point<float> c (b.getCentreX(), cyRel * b.getHeight());
                    Graphics::ScopedSaveState s (g);
                    g.addTransform (AffineTransform::scale (1.0f, ry / rx, c.x, c.y));
                    ColourGradient grad (acc.withAlpha (alpha), c, acc.withAlpha (0.0f), c.translated (rx, 0.0f), true);
                    grad.addColour (stop, acc.withAlpha (0.0f));
                    g.setGradientFill (grad);
                    g.fillRect (Rectangle<float> (c.x - rx, c.y - rx, 2.0f * rx, 2.0f * rx));
                };
                glow (0.7f, 0.4f, 1.12f, look.dark ? 0.16f : 0.10f, 0.7);
                glow (0.9f, 0.6f, -0.12f, look.dark ? 0.12f : 0.08f, 0.6);

                ColourGradient rail (acc.withAlpha (0.0f), 0.0f, 0.0f, acc.withAlpha (0.0f), b.getWidth(), 0.0f, false);
                rail.addColour (0.3, acc.withAlpha (0.9f));
                rail.addColour (0.7, acc.withAlpha (0.9f));
                g.setGradientFill (rail);
                g.fillRect (0.0f, 0.0f, b.getWidth(), 2.0f);

                g.setColour (T.line);
                g.fillRect (0.0f, (float) headH, b.getWidth(), 1.0f);
                g.setColour (T.footBg);
                g.fillRect (0.0f, (float) (designH - footH), b.getWidth(), (float) footH);
                g.setColour (T.line);
                g.fillRect (0.0f, (float) (designH - footH - 1), b.getWidth(), 1.0f);
            }

            Content content;
            Header header;
            Footer footer;
        };

        //==========================================================================
        void updateLook()
        {
            bool bypassed = false;
            if (auto* b = processor.getBypassParameter())
                bypassed = b->getValue() > 0.5f;
            const bool dark = ds::isDark();
            root.look = warmLook (dark);
            root.content.look = warmLook (dark, bypassed);
            root.content.setAlpha (bypassed ? 0.4f : 1.0f);
            root.header.bypassed = bypassed;
            lookAndFeel.setLook (root.look, getScale());
        }

        void changeListenerCallback (juce::ChangeBroadcaster*) override
        {
            updateLook();
            root.repaint();
        }

        void languageChanged() override
        {
            pb::applyLanguage (root);
            layoutContent();
            root.repaint();
        }

        void timerCallback() override
        {
            bool bypassed = false;
            if (auto* b = processor.getBypassParameter())
                bypassed = b->getValue() > 0.5f;
            if (bypassed != root.content.look.bypassed || ds::isDark() != root.look.dark)
            {
                updateLook();
                root.repaint();
            }

            const auto sr = processor.getProcessingSampleRate();
            const double ms = processor.getLatencySamples() > 0 && sr > 0.0 ? processor.getLatencySamples() * 1000.0 / sr : 0.0;
            const auto text = pro::fmt::latency (ms);
            if (text != root.header.latencyText)
            {
                root.header.latencyText = text;
                root.header.resized();
                root.header.repaint();
            }

            const auto follow = [] (float& shown, float peak)
            {
                const float db = juce::Decibels::gainToDecibels (peak, -100.0f);
                shown = db >= shown ? db : juce::jmax (db, shown - 60.0f / 9.0f);
            };
            follow (root.footer.inDb, processor.getAndResetInputPeak());
            follow (root.footer.outDb, processor.getAndResetOutputPeak());
            root.footer.repaint (juce::Rectangle<int> (juce::roundToInt (root.footer.meterX()) - 2, 0, 50, footH));
            root.header.repaint (root.header.abBox().getUnion (root.header.redoBox()).toNearestInt().expanded (2));

            tick();
        }

        pro::Session& session;
        pro::LookAndFeel lookAndFeel;
        Root root;
        juce::TooltipWindow tooltips { this, 600 };
    };
}
