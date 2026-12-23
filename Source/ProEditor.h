#pragma once

// Editor von FH Bass Control 2 nach 2-themes/HANDOFF.md §1 (Mockup BassControl2.dc.html, Fenster 1200 x 860,
// Inhalt 1200 x 780 unter der Kopflinie). Aufbau des bisherigen Plugins im Look der Profi-Linie:
//   oben    Spektrum (Original grau, was hinzukommt in Amber), Grundton- und Sub-Markierung mit Chips,
//           Tracking-Bereich als Leiste mit zwei ziehbaren Griffen (Range Low / Range High)
//   Mitte   Pitch History (erkannte Tonhöhe grau, Sub in Amber) | Pitch Tracking in einer Reihe
//   unten   sechs Modulspalten (Leucht-Schild = an/aus, Mini-Anzeige 50 hoch, Regler; aus = Deckkraft 0,42)
//   Fuß     Input, Dry/Wet, EQ, Output, Auto Gain, LIMITER, DELTA
// Alle Koordinaten in Design-Pixeln wie im Mockup (Inhalt-Koordinaten = Mockup-SVG-Koordinaten).

#include "FhFrame.h"
#include "BassControl2Dsp.h"
#include "BassCurves.h"
#include <functional>
#include <memory>
#include <vector>

namespace bc2ui
{
    inline float rawValue (juce::AudioProcessorValueTreeState& p, const juce::String& id)
    {
        auto* v = p.getRawParameterValue (id);
        return v != nullptr ? v->load() : 0.0f;
    }

    /** "55 Hz", "27.5 Hz", "65.4 Hz" (Mockup: auf 0,1 gerundet, ohne ".0"); ab 1 kHz wie fmt::hz. */
    inline juce::String hzShort (double hz)
    {
        if (hz >= 1000.0)
            return pro::fmt::hz ((float) hz);
        const double r = std::round (hz * 10.0) / 10.0;
        return pro::fmt::number (r, std::abs (r - std::round (r)) < 0.05 ? 0 : 1) + " Hz";
    }

    inline void dashed (juce::Graphics& g, juce::Point<float> a, juce::Point<float> b, juce::Colour c, float w, float on, float off)
    {
        juce::Path line, d;
        line.startNewSubPath (a);
        line.lineTo (b);
        const float pattern[] = { on, off };
        juce::PathStrokeType (w).createDashedStroke (d, line, pattern, 2);
        g.setColour (c);
        g.fillPath (d);
    }

    inline void chevron (juce::Graphics& g, juce::Rectangle<float> box, bool right, juce::Colour c)
    {
        juce::Path p;
        const auto m = box.getCentre();
        const float dx = right ? -1.8f : 1.8f;
        p.startNewSubPath (m.x + dx, m.y - 3.6f);
        p.lineTo (m.x - dx, m.y);
        p.lineTo (m.x + dx, m.y + 3.6f);
        g.setColour (c);
        g.strokePath (p, juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    //==============================================================================
    /** Drehregler mit schmaler Trefferfläche (die Kit-Fläche ist für lange Namen breiter als die Spalten hier). */
    class SmallKnob : public pro::Knob
    {
    public:
        using pro::Knob::Knob;
        bool hitTest (int x, int y) override
        {
            return std::abs (x - getWidth() / 2) <= (getKnobSize() + 12) / 2 + 10 && y >= 0;
        }
    };

    //==============================================================================
    /** ‹ Wert › - Kapsel mit Beschriftung darüber (Mockup CD(): 26 hoch, Radius 13, Rand line2, Füllung ctrl,
        Wert 12,5/700 in Akzent bzw. hell text). Pfeile schalten eine Stufe weiter (rundum), Mitte öffnet die Liste. */
    class Stepper : public juce::Component,
                    public juce::SettableTooltipClient,
                    private juce::AudioProcessorParameter::Listener,
                    private juce::AsyncUpdater
    {
    public:
        Stepper (juce::AudioProcessorValueTreeState& s, const juce::String& id, const juce::String& captionKey, int capsuleWidth)
            : param (s, id), caption (captionKey), capW (capsuleWidth)
        {
            if (param) param.get()->addListener (this);
        }
        ~Stepper() override
        {
            if (param) param.get()->removeListener (this);
            cancelPendingUpdate();
        }

        void setTipKey (const juce::String& k)   { tipKey = k; }
        juce::String getTooltip() override       { return tipKey.isNotEmpty() ? pb::tr (tipKey) : param.name(); }

        static float capLine()                   { return pro::lineHeight (10.0f); }
        int totalWidth() const
        {
            return juce::jmax (capW, (int) std::ceil (pro::textWidth (pro::font (10.0f, pro::Weight::bold, 0.13f), pro::upper (pb::tr (caption)))) + 4);
        }
        /** Mockup: top = cy - 20, Mitte waagerecht bei x. */
        void place (int x, int cy)
        {
            const int w = totalWidth();
            setBounds (x - w / 2, cy - 20, w, (int) std::ceil (capLine()) + 6 + 26);
        }

        juce::Rectangle<float> capsule() const
        {
            return { ((float) getWidth() - (float) capW) * 0.5f, (float) std::ceil (capLine()) + 6.0f, (float) capW, 26.0f };
        }

        void paint (juce::Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto& T = look.tokens();
            pro::drawText (g, pro::upper (pb::tr (caption)), { 0.0f, 0.0f, (float) getWidth(), capLine() },
                           pro::font (10.0f, pro::Weight::bold, 0.13f), T.muted);
            const auto c = capsule();
            g.setColour (isMouseOver() ? T.ctrlHi : T.ctrl);
            g.fillRoundedRectangle (c, 13.0f);
            g.setColour (T.line2);
            g.drawRoundedRectangle (c.reduced (0.5f), 12.5f, 1.0f);
            chevron (g, c.withWidth (12.0f).translated (4.0f, 0.0f), false, T.faint);
            chevron (g, c.withTrimmedLeft (c.getWidth() - 12.0f).translated (-4.0f, 0.0f), true, T.faint);
            // schmale Kapseln (Sättigung, Sub): Schrift bis 10,5 px verkleinern, damit der Wert nicht in die Pfeile läuft
            const auto text = param.text();
            const auto area = c.reduced (15.0f, 0.0f);
            float px = 12.5f;
            while (px > 10.5f && pro::textWidth (pro::font (px, pro::Weight::bold), text) > area.getWidth())
                px -= 0.5f;
            pro::drawText (g, text, area, pro::font (px, pro::Weight::bold), look.dark ? look.accText() : T.text);
        }

        void mouseEnter (const juce::MouseEvent&) override { repaint(); }
        void mouseExit (const juce::MouseEvent&) override  { repaint(); }

        void mouseUp (const juce::MouseEvent& e) override
        {
            const auto c = capsule();
            if (! e.mouseWasClicked() || ! c.contains (e.position) || param.numChoices() < 2)
                return;
            if (e.position.x < c.getX() + 20.0f)       step (-1);
            else if (e.position.x > c.getRight() - 20.0f) step (1);
            else                                        showList();
        }

        void mouseWheelMove (const juce::MouseEvent&, const juce::MouseWheelDetails& w) override
        {
            if (w.deltaY != 0.0f)
                step (w.deltaY > 0.0f ? -1 : 1);
        }

    private:
        int index() const { return juce::roundToInt (param.plain()); }

        void step (int d)
        {
            const int n = param.numChoices();
            param.setOncePlain ((float) ((index() + d + n) % n));
        }

        void showList()
        {
            juce::PopupMenu m;
            const auto items = param.choices();
            for (int i = 0; i < items.size(); ++i)
                m.addItem (i + 1, items[i], true, i == index());
            auto* lnf = dynamic_cast<pro::LookAndFeel*> (&getLookAndFeel());
            auto options = lnf != nullptr ? lnf->menuOptions (*this) : juce::PopupMenu::Options().withTargetComponent (this);
            m.showMenuAsync (options, [safe = juce::Component::SafePointer<Stepper> (this)] (int r)
            {
                if (auto* s = safe.getComponent(); s != nullptr && r > 0)
                    s->param.setOncePlain ((float) (r - 1));
            });
        }

        void parameterValueChanged (int, float) override  { triggerAsyncUpdate(); }
        void parameterGestureChanged (int, bool) override {}
        void handleAsyncUpdate() override                  { repaint(); }

        pro::ParamRef param;
        juce::String caption, tipKey;
        int capW;
    };

    //==============================================================================
    // Geometrie aus dem Mockup (Inhalt-Koordinaten)
    namespace geo
    {
        constexpr float X0 = 40.0f, X1 = 1140.0f;
        inline float fx (double hz)  { return X0 + (float) (std::log (hz / 20.0) / std::log (1000.0)) * (X1 - X0); }
        inline double hzAt (float x) { return 20.0 * std::pow (1000.0, (double) ((x - X0) / (X1 - X0))); }
        inline float specY (float db) { return 24.0f + (-db / 72.0f) * 104.0f; }
        inline float histY (double note) { return 276.0f - (float) ((note - 12.0) / 36.0) * 72.0f; }

        constexpr int colW[6] = { 224, 150, 150, 214, 214, 176 };
        inline int colX (int i) { int x = 16; for (int k = 0; k < i; ++k) x += colW[k] + 8; return x; }
    }

    enum class Mod { sub, boost, reso, sat, comp, out };

    //==============================================================================
    /** Alles Gezeichnete hinter den Bedienelementen: Spektrum, Pitch History, Titel, Trennlinien, Mini-Anzeigen.
        Maus nur auf der Tracking-Leiste (Griffe Range Low / Range High waagerecht ziehen, Doppelklick = Standard). */
    class Scope : public juce::Component, public juce::SettableTooltipClient
    {
    public:
        Scope (juce::AudioProcessorValueTreeState& p, BassControl2Dsp& d)
            : params (p), dsp (&d), lo (p, "rangeLo"), hi (p, "rangeHi")
        {
            history.resize (historySize);
            setMouseCursor (juce::MouseCursor::LeftRightResizeCursor);
        }

        /** Für das Editor-Bild: Verlauf und Spektrum aus einem DSP, der vorher mit einem Testsignal lief. */
        void showStatic (BassControl2Dsp& source)
        {
            dsp = &source;
            smoother.reset();
            pull();
            capture (0.0, true);
            staticView = true;
        }

        void update()
        {
            if (! staticView)
                pull();
            // nur was sich bewegt: Pitch History und Mini-Anzeigen (das Spektrum zeichnet der Bildtakt); ein volles
            // repaint() würde jedes Mal auch alle Regler darüber neu zeichnen
            repaint (14, 194, 284, 92);
            repaint (0, 336, getWidth(), 54);
        }

        /** Je Bild: nur das Spektrum (dt = Sekunden seit dem letzten). */
        void advance (double dt)
        {
            if (staticView)
                return;
            capture (dt, false);
            repaint (0, 0, getWidth(), 168);
        }

        BassControl2Dsp::Frame latest() const { return history[(size_t) ((head + historySize - 1) % historySize)]; }

        //==========================================================================
        bool hitTest (int x, int y) override
        {
            const float x0 = geo::fx (lo.plain()) - 12.0f, x1 = geo::fx (hi.plain()) + 12.0f;
            return y >= 142 && y <= 166 && (float) x >= x0 && (float) x <= x1;
        }

        juce::String getTooltip() override { return pb::tr ("tip.range"); }

        void mouseMove (const juce::MouseEvent& e) override { setHover (pick (e.position.x)); }
        void mouseExit (const juce::MouseEvent&) override   { setHover (nullptr); }

        void mouseDown (const juce::MouseEvent& e) override
        {
            drag = pick (e.position.x);
            if (drag != nullptr)
                drag->begin();
        }
        void mouseDrag (const juce::MouseEvent& e) override
        {
            if (drag == nullptr)
                return;
            double hz = geo::hzAt (juce::jlimit (geo::X0, geo::X1, e.position.x));
            if (drag == &lo) hz = juce::jmin (hz, (double) hi.plain() / 1.25);
            else             hz = juce::jmax (hz, (double) lo.plain() * 1.25);
            drag->setPlain ((float) hz);
            repaint();
        }
        void mouseUp (const juce::MouseEvent&) override
        {
            if (drag != nullptr)
                drag->end();
            drag = nullptr;
        }
        void mouseDoubleClick (const juce::MouseEvent& e) override
        {
            if (auto* p = pick (e.position.x))
                p->reset();
        }

        //==========================================================================
        void paint (juce::Graphics& g) override
        {
            const auto& look = pro::lookOf (*this);
            const auto visible = [&g] (int y, int h) { return g.clipRegionIntersects ({ 0, y, 100000, h }); };
            if (visible (0, 168))    paintSpectrum (g, look);
            if (visible (194, 92))   paintHistory (g, look);
            paintFrame (g, look);
            if (visible (336, 54))
                for (int i = 0; i < 6; ++i)
                    paintModule (g, look, (Mod) i);
        }

    private:
        //==========================================================================
        static juce::Font labelFont (float px = 9.5f, float em = 0.0f) { return pro::font (px, pro::Weight::bold, em); }

        void label (juce::Graphics& g, const juce::String& text, float x, float y, juce::Colour c, float px = 9.5f, float em = 0.0f,
                    int align = 0) const   // align: 0 links, 1 Mitte, 2 rechts (x = Bezugskante)
        {
            const auto f = labelFont (px, em);
            const float w = pro::textWidth (f, text) + 2.0f;
            const float left = align == 0 ? x : align == 1 ? x - w * 0.5f : x - w;
            pro::drawText (g, text, { left, y, w, pro::lineHeight (px) }, f, c, juce::Justification::centredLeft);
        }

        /** Chip im Spektrum (Mockup chip(): 20 hoch, Radius 10, 11/700, Rand bd), mittig über x. */
        void chip (juce::Graphics& g, const pro::Look& look, const juce::String& text, float cx, float top, juce::Colour border) const
        {
            const auto f = pro::font (11.0f, pro::Weight::bold, 0.0f, true);
            const float w = std::ceil (pro::textWidth (f, text) + 20.0f);
            const float x = juce::jlimit (24.0f, 1176.0f - w, cx - w * 0.5f);
            const juce::Rectangle<float> r (x, top, w, 20.0f);
            g.setColour (look.dark ? juce::Colour::fromFloatRGBA (14 / 255.0f, 12 / 255.0f, 12 / 255.0f, 0.88f) : juce::Colours::white.withAlpha (0.92f));
            g.fillRoundedRectangle (r, 10.0f);
            g.setColour (border);
            g.drawRoundedRectangle (r.reduced (0.5f), 9.5f, 1.0f);
            pro::drawText (g, text, r, f, look.tokens().text);
        }

        void paintSpectrum (juce::Graphics& g, const pro::Look& look) const
        {
            using namespace juce;
            const auto& T = look.tokens();
            const auto acc = look.acc(), txt = look.accText();
            const Rectangle<float> panel (16.0f, 10.0f, 1168.0f, 156.0f);
            g.setColour (T.panel);
            g.fillRoundedRectangle (panel, 12.0f);
            g.setColour (T.line2);
            g.drawRoundedRectangle (panel.reduced (0.5f), 11.5f, 1.0f);

            static const std::pair<double, const char*> FT[] = { { 20, "20" }, { 50, "50" }, { 100, "100" }, { 200, "200" }, { 500, "500" },
                                                                 { 1000, "1k" }, { 2000, "2k" }, { 5000, "5k" }, { 10000, "10k" }, { 20000, "20k" } };
            g.setColour (T.grid);
            for (auto& [hz, t] : FT)
                g.fillRect (geo::fx (hz) - 0.5f, 20.0f, 1.0f, 112.0f);
            for (int db = 0; db >= -72; db -= 24)
                g.fillRect (geo::X0, geo::specY ((float) db) - 0.5f, geo::X1 - geo::X0, 1.0f);
            for (auto& [hz, t] : FT)
                label (g, t, geo::fx (hz), 134.0f, T.faint, 9.5f, 0.0f, 1);
            for (int db = 0; db >= -72; db -= 24)
                label (g, db == 0 ? String ("0") : pro::fmt::realMinus (String (db)), 1168.0f, geo::specY ((float) db) - 6.0f, T.faint, 9.5f, 0.0f, 2);

            // Tracking-Bereich: Tönung im Spektrum
            const float rx0 = geo::fx (lo.plain()), rx1 = geo::fx (hi.plain());
            g.setColour (look.A (0.05f));
            g.fillRect (rx0, 20.0f, rx1 - rx0, 112.0f);

            // Original (grau mit Fläche) und was hinzukommt (Fläche in Akzent)
            const double binHz = bc2curves::Spectrum::binHz (sampleRate);
            const auto pathOf = [&] (const std::vector<float>& db, Path& outline)
            {
                std::vector<float> levels, scratch;
                for (float x = geo::X0; x <= geo::X1 + 0.5f; x += 2.0f)
                    levels.push_back (bc2curves::levelAt (db, geo::hzAt (x - 1.0f), geo::hzAt (x + 1.0f), binHz));
                pb::smooth::gaussian (levels, 2.2f, scratch);
                std::vector<Point<float>> pts;
                for (size_t i = 0; i < levels.size(); ++i)
                    pts.push_back ({ geo::X0 + 2.0f * (float) i, jlimit (24.0f, 132.0f, geo::specY (levels[i])) });
                pb::smooth::addCurve (outline, pts);
                Path fill;
                fill.startNewSubPath (geo::X0, 132.0f);
                pb::smooth::addCurve (fill, pts, false);
                fill.lineTo (geo::X1, 132.0f);
                fill.closeSubPath();
                return fill;
            };
            {
                Graphics::ScopedSaveState s (g);
                g.reduceClipRegion (Rectangle<int> (40, 18, 1100, 115));
                Path origLine, addLine;
                const auto origFill = pathOf (dryDb, origLine);
                const auto grey = look.dark ? Colour (200, 206, 214) : Colour (60, 66, 74);
                g.setColour (grey.withAlpha (look.dark ? 0.10f : 0.08f));
                g.fillPath (origFill);
                g.setColour (grey.withAlpha (0.45f));
                g.strokePath (origLine, PathStrokeType (1.2f, PathStrokeType::curved, PathStrokeType::rounded));
                const auto addFill = pathOf (addDb, addLine);
                g.setColour (look.A (look.dark ? 0.30f : 0.22f));
                g.fillPath (addFill);
                g.setColour (acc);
                g.strokePath (addLine, PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded));
            }

            // Grundton (gestrichelt, muted) und Sub (Akzent) mit Chips
            const auto f = latest();
            const bool subOn = rawValue (params, "subOn") > 0.5f;
            if (f.f0 > 0.0f)
                dashed (g, { geo::fx (f.f0), 30.0f }, { geo::fx (f.f0), 132.0f }, T.muted, 1.0f, 3.0f, 4.0f);
            if (subOn && f.subHz > 0.0f && f.subHz >= 20.0f)
            {
                g.setColour (acc);
                g.fillRect (geo::fx (f.subHz) - 0.7f, 30.0f, 1.4f, 102.0f);
            }
            if (f.f0 > 0.0f)
                chip (g, look, noteText() + "  \xc2\xb7  " + hzShort (f.f0), geo::fx (f.f0), 26.0f, T.line2);
            if (subOn && f.subHz > 0.0f && f.f0 > 0.0f)
            {
                const int st = roundToInt (12.0 * std::log2 (f.subHz / f.f0));
                const String off = st == 0 ? String ("0") : (st > 0 ? "+" : String (CharPointer_UTF8 ("\xe2\x88\x92"))) + String (std::abs (st));
                chip (g, look, pro::upper (pb::tr ("label.sub")) + " " + off + " " + pb::tr ("unit.st") + "  \xc2\xb7  " + hzShort (f.subHz),
                      geo::fx (jmax (20.0f, f.subHz)), 50.0f, acc);
            }

            // Titel und Legende
            label (g, pro::upper (pb::tr ("label.spectrum")), 30.0f, 18.0f, T.muted, 9.5f, 0.16f);
            const auto added = String (CharPointer_UTF8 ("\xe2\x80\x94 ")) + pro::upper (pb::tr ("label.added"));
            const auto orig = String (CharPointer_UTF8 ("\xe2\x80\x94 ")) + pro::upper (pb::tr ("label.original"));
            const float addW = pro::textWidth (labelFont (9.5f, 0.1f), added);
            label (g, added, 1146.0f - addW, 18.0f, txt, 9.5f, 0.1f);
            label (g, orig, 1146.0f - addW - 16.0f, 18.0f, T.muted, 9.5f, 0.1f, 2);

            // Tracking-Leiste mit Griffen 8 x 12
            {
                Path bar;
                bar.startNewSubPath (rx0, 155.0f);
                bar.lineTo (rx1, 155.0f);
                g.setColour (acc.withAlpha (0.85f));
                g.strokePath (bar, PathStrokeType (3.0f, PathStrokeType::curved, PathStrokeType::rounded));
                for (auto* h : { &lo, &hi })
                {
                    const float k = (h == hover || h == drag) ? pro::interact::hoverGrow : 1.0f;
                    const float x = geo::fx (h->plain());
                    g.setColour (acc);
                    g.fillRoundedRectangle (Rectangle<float> (8.0f * k, 12.0f * k).withCentre ({ x, 155.0f }), 3.0f);
                }
                const auto text = pro::upper (pb::tr ("label.trackingRange")) + "  \xc2\xb7  " + pro::fmt::hz (lo.plain())
                                  + String (CharPointer_UTF8 (" \xe2\x80\x93 ")) + pro::fmt::hz (hi.plain());
                const float tw = pro::textWidth (labelFont (9.5f, 0.1f), text);
                const float tx = rx1 + 12.0f + tw < 1176.0f ? rx1 + 12.0f : rx0 - 12.0f - tw;
                label (g, text, tx, 149.0f, txt, 9.5f, 0.1f);
            }
        }

        juce::String noteText() const
        {
            const auto n = smoother.noteLabel();
            return n.isNotEmpty() ? n : juce::String (juce::CharPointer_UTF8 ("\xe2\x80\x93"));
        }

        void paintHistory (juce::Graphics& g, const pro::Look& look) const
        {
            using namespace juce;
            const auto& T = look.tokens();
            const Rectangle<float> panel (16.0f, 196.0f, 280.0f, 88.0f);
            g.setColour (T.panel);
            g.fillRoundedRectangle (panel, 10.0f);
            g.setColour (T.line2);
            g.drawRoundedRectangle (panel.reduced (0.5f), 9.5f, 1.0f);
            static const std::pair<int, const char*> rows[] = { { 48, "C3" }, { 36, "C2" }, { 24, "C1" } };
            for (auto& [n, t] : rows)
            {
                g.setColour (T.grid);
                g.fillRect (24.0f, geo::histY (n) - 0.5f, 232.0f, 1.0f);
                label (g, t, 288.0f, geo::histY (n) - 6.0f, T.faint, 9.5f, 0.0f, 2);
            }

            // Verlauf: erkannte Tonhöhe (muted) und Sub (Akzent), rollt nach links, jetzt = rechts (x 256)
            const auto noteOf = [] (float hz) { return 69.0 + 12.0 * std::log2 (hz / 440.0); };
            const auto yOf = [&] (float hz) { return jlimit (204.0f, 280.0f, geo::histY (noteOf (hz))); };
            const auto curve = [&] (bool sub)
            {
                Path p;
                bool drawing = false;
                constexpr int steps = 116;
                for (int i = 0; i <= steps; ++i)
                {
                    const int k = (int) std::round ((double) i / steps * (historySize - 1));
                    const auto& fr = history[(size_t) ((head + k) % historySize)];
                    const float hz = sub ? fr.subHz : fr.f0;
                    if (hz <= 0.0f)
                    {
                        drawing = false;
                        continue;
                    }
                    const float x = 24.0f + 232.0f * (float) i / steps, y = yOf (hz);
                    if (! drawing) p.startNewSubPath (x, y);
                    else           p.lineTo (x, y);
                    drawing = true;
                }
                return p;
            };
            const bool subOn = rawValue (params, "subOn") > 0.5f;
            g.setColour (T.muted);
            g.strokePath (curve (false), PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded));
            if (subOn)
            {
                g.setColour (look.acc());
                g.strokePath (curve (true), PathStrokeType (2.0f, PathStrokeType::curved, PathStrokeType::rounded));
                const auto f = latest();
                if (f.subHz > 0.0f)
                    g.fillEllipse (Rectangle<float> (7.0f, 7.0f).withCentre ({ 256.0f, yOf (f.subHz) }));
            }

            // PITCH  A1  55 Hz (Grundlinie gemeinsam)
            const auto f = latest();
            const auto capF = pro::font (10.5f, pro::Weight::bold, 0.13f), noteF = pro::font (15.0f, pro::Weight::bold),
                       hzF = pro::font (11.5f, pro::Weight::bold, 0.0f, true);
            const float base = 202.0f + noteF.getAscent();
            float x = 24.0f;
            const auto cap = pro::upper (pb::tr ("label.pitch"));
            g.setFont (capF);  g.setColour (T.muted);         g.drawSingleLineText (cap, roundToInt (x), roundToInt (base));
            x += pro::textWidth (capF, cap) + 8.0f;
            const auto note = noteText();
            g.setFont (noteF); g.setColour (T.text);          g.drawSingleLineText (note, roundToInt (x), roundToInt (base));
            x += pro::textWidth (noteF, note) + 8.0f;
            if (f.f0 > 0.0f)
            {
                g.setFont (hzF); g.setColour (look.accText()); g.drawSingleLineText (hzShort (f.f0), roundToInt (x), roundToInt (base));
            }
        }

        void paintFrame (juce::Graphics& g, const pro::Look& look) const
        {
            const auto& T = look.tokens();
            label (g, pro::upper (pb::tr ("label.pitchHistory")), 16.0f, 178.0f, T.muted, 10.5f, 0.16f);
            label (g, pro::upper (pb::tr ("module.pitch")), 316.0f, 178.0f, T.muted, 10.5f, 0.16f);
            g.setColour (T.line);
            g.fillRect (16.0f, 296.0f, 1168.0f, 1.0f);
            g.fillRect (16.0f, 664.0f, 1168.0f, 1.0f);
            for (int i = 1; i < 6; ++i)
                g.fillRect ((float) geo::colX (i) - 4.0f, 306.0f, 1.0f, 340.0f);
            // Output Filter hat kein An/Aus: nur der Titel (Mockup: 10/700, Sperrung 0,14 em, muted)
            label (g, pro::upper (pb::tr ("module.out")), (float) geo::colX (5) + 12.0f, 312.0f, T.muted, 10.0f, 0.14f);
        }

        bool isOn (Mod m) const
        {
            static const char* ids[] = { "subOn", "boostOn", "resoOn", "satOn", "compOn" };
            return m == Mod::out || rawValue (params, ids[(int) m]) > 0.5f;
        }

        /** Mini-Anzeige 50 hoch (Mockup disp()): Sub = Filter um die Sub-Frequenz, Boost = Glocke, Resonanz = Spitze,
            Sättigung = Kennlinie, Kompression = Kennlinie mit Threshold, Ausgang = EQ mit Hochpass. Echte DSP-Kurven. */
        void paintModule (juce::Graphics& g, const pro::Look& look, Mod m) const
        {
            using namespace juce;
            const auto& T = look.tokens();
            const int i = (int) m;
            const Rectangle<float> box ((float) geo::colX (i) + 8.0f, 338.0f, (float) geo::colW[i] - 16.0f, 50.0f);
            const bool on = isOn (m);

            Graphics::ScopedSaveState save (g);
            if (! on)
                g.beginTransparencyLayer (0.5f);
            g.setColour (look.dark ? Colour::fromFloatRGBA (8 / 255.0f, 8 / 255.0f, 9 / 255.0f, 0.55f) : Colours::white.withAlpha (0.75f));
            g.fillRoundedRectangle (box, 8.0f);
            {
                Graphics::ScopedSaveState clip (g);
                Path rr;
                rr.addRoundedRectangle (box, 8.0f);
                g.reduceClipRegion (rr);
                g.setColour (T.grid);
                for (int k = 1; k < 4; ++k)
                    g.fillRect (box.getX() + box.getWidth() * (float) k / 4.0f, box.getY(), 1.0f, box.getHeight());
                paintCurve (g, look, m, box.reduced (1.0f, 3.0f), on);
            }
            g.setColour (T.line2);
            g.drawRoundedRectangle (box.reduced (0.5f), 7.5f, 1.0f);
            if (! on)
                g.endTransparencyLayer();
        }

        void paintCurve (juce::Graphics& g, const pro::Look& look, Mod m, juce::Rectangle<float> plot, bool on) const
        {
            using namespace juce;
            const auto& T = look.tokens();
            const auto lineC = on ? look.acc() : T.faint;
            const auto fillC = on ? look.A (look.dark ? 0.22f : 0.16f) : (look.dark ? Colours::white.withAlpha (0.04f) : Colours::black.withAlpha (0.04f));
            const auto f = latest();
            const double f0 = f.f0 > 0.0f ? f.f0 : 55.0;   // ohne Tonhöhe: Form bei A1

            const auto stroke = [&] (const Path& p)
            {
                g.setColour (lineC);
                g.strokePath (p, PathStrokeType (1.6f, PathStrokeType::curved, PathStrokeType::rounded));
            };

            if (m == Mod::sat)
            {
                const int mode = (int) rawValue (params, "satMode");
                const float drive = std::pow (10.0f, rawValue (params, "satDrive") / 20.0f);
                const float bias = rawValue (params, "satBias") / 100.0f, even = rawValue (params, "satEven"), shape = rawValue (params, "satShape");
                constexpr int n = 120;
                float ys[n + 1], peak = 1.0e-6f;
                for (int k = 0; k <= n; ++k)
                {
                    ys[k] = BassControl2Dsp::saturate (-1.0f + 2.0f * (float) k / (float) n, mode, drive, bias, even, shape);
                    peak = jmax (peak, std::abs (ys[k]));
                }
                Path p;
                for (int k = 0; k <= n; ++k)
                {
                    const float x = plot.getX() + plot.getWidth() * (float) k / (float) n, y = plot.getCentreY() - ys[k] / peak * plot.getHeight() * 0.46f;
                    if (k == 0) p.startNewSubPath (x, y);
                    else        p.lineTo (x, y);
                }
                stroke (p);
                return;
            }

            if (m == Mod::comp)
            {
                const double thr = rawValue (params, "compThreshold"), ratio = rawValue (params, "compRatio");
                const double knee = bc2curves::compKnee ((int) rawValue (params, "compMode"));
                const double makeup = rawValue (params, "compMakeup") > 0.5f ? bc2curves::compMakeup (thr, ratio) : 0.0;
                const auto xFor = [&] (double db) { return plot.getX() + plot.getWidth() * (float) ((db + 60.0) / 60.0); };
                const auto yFor = [&] (double db) { return plot.getBottom() - plot.getHeight() * (float) ((db + 60.0) / 60.0); };
                Path p;
                for (int k = 0; k <= 120; ++k)
                {
                    const double in = -60.0 + 0.5 * k;
                    const float x = xFor (in), y = jlimit (plot.getY() - 2.0f, plot.getBottom(), yFor (bc2curves::compOutDb (in, thr, ratio, knee, makeup)));
                    if (k == 0) p.startNewSubPath (x, y);
                    else        p.lineTo (x, y);
                }
                dashed (g, { xFor (thr), plot.getY() - 3.0f }, { xFor (thr), plot.getBottom() + 3.0f }, T.faint, 1.0f, 3.0f, 3.0f);
                stroke (p);
                const double level = bc2curves::toDb (f.level);
                if (on && level > -60.0)
                {
                    g.setColour (T.text);
                    g.fillEllipse (Rectangle<float> (5.0f, 5.0f).withCentre ({ xFor (level), yFor (bc2curves::compOutDb (level, thr, ratio, knee, makeup)) }));
                }
                return;
            }

            // Frequenzkurven
            const bool full = m == Mod::out;
            const double fLo = 20.0, fHi = full ? 20000.0 : 320.0;
            const auto hzAt = [&] (float x) { return fLo * std::pow (fHi / fLo, (double) ((x - plot.getX()) / plot.getWidth())); };
            float lo = -20.0f, hi = 20.0f;
            std::function<double (double)> curve;
            switch (m)
            {
                case Mod::sub:
                {
                    const float offset = rawValue (params, "pitchMode") > 1.5f ? bc2::zeroLatencyOffset (rawValue (params, "subOffset"))
                                                                              : (float) roundToInt (rawValue (params, "subOffset"));
                    const double sub = f.subHz > 0.0f ? f.subHz : f0 * std::pow (2.0, offset / 12.0);
                    const double width = rawValue (params, "subWidth"), level = rawValue (params, "subLevel");
                    const int slope = (int) rawValue (params, "subSlope");
                    curve = [=] (double fr) { return bc2curves::subDb (fr, sub, width, slope, level); };
                    lo = -42.0f; hi = 12.0f;
                    break;
                }
                case Mod::boost:
                {
                    const double gain = rawValue (params, "boostGain"), q = rawValue (params, "boostQ");
                    curve = [=] (double fr) { return bc2curves::boostDb (fr, f0, gain, q); };
                    hi = jmax (6.0f, 1.25f * std::abs ((float) gain));
                    lo = -hi;
                    break;
                }
                case Mod::reso:
                {
                    const double inten = rawValue (params, "resoIntensity"), drive = rawValue (params, "resoDrive"), mix = rawValue (params, "resoMix");
                    const int slope = (int) rawValue (params, "resoSlope");
                    curve = [=] (double fr) { return bc2curves::resoDb (fr, f0, inten, slope, drive, mix); };
                    hi = jmax (6.0f, 1.25f * (float) bc2curves::resoDb (55.0, 55.0, inten, slope, drive, mix));
                    lo = -hi / 3.0f;
                    break;
                }
                case Mod::out:
                default:
                {
                    eq.set (rawValue (params, "eqSub"), rawValue (params, "eqLow"), rawValue (params, "eqHigh"),
                            rawValue (params, "hpOn") > 0.5f, rawValue (params, "hpFreq"), sampleRate);
                    curve = [this] (double fr) { return eq.db (fr); };
                    lo = -30.0f; hi = 6.0f;
                    break;
                }
            }
            const auto yFor = [&] (double db) { return plot.getBottom() - plot.getHeight() * (jlimit (lo - 4.0f, hi + 2.0f, (float) db) - lo) / (hi - lo); };

            if (m == Mod::sub)   // 0-dB-Linie gestrichelt
                dashed (g, { plot.getX(), yFor (0.0) }, { plot.getRight(), yFor (0.0) }, T.faint, 1.0f, 3.0f, 3.0f);
            if (m == Mod::out && rawValue (params, "monoOn") > 0.5f)
            {
                const float x = plot.getX() + plot.getWidth() * (float) (std::log (rawValue (params, "monoFreq") / fLo) / std::log (fHi / fLo));
                dashed (g, { x, plot.getY() - 3.0f }, { x, plot.getBottom() + 3.0f }, T.faint, 1.0f, 3.0f, 3.0f);
            }

            Path line, fill;
            const float base = plot.getBottom() + 3.0f;
            fill.startNewSubPath (plot.getX(), base);
            for (float x = plot.getX(); x <= plot.getRight() + 0.5f; x += 1.5f)
            {
                const float y = yFor (curve (hzAt (x)));
                if (x == plot.getX()) line.startNewSubPath (x, y);
                else                  line.lineTo (x, y);
                fill.lineTo (x, y);
            }
            fill.lineTo (plot.getRight(), base);
            fill.closeSubPath();
            if (m != Mod::out)
            {
                g.setColour (fillC);
                g.fillPath (fill);
            }
            stroke (line);
        }

        //==========================================================================
        pro::ParamRef* pick (float x)
        {
            const float a = std::abs (x - geo::fx (lo.plain())), b = std::abs (x - geo::fx (hi.plain()));
            if (std::min (a, b) > 14.0f)
                return nullptr;
            return a <= b ? &lo : &hi;
        }

        void setHover (pro::ParamRef* h)
        {
            if (h != hover)
            {
                hover = h;
                repaint (0, 140, getWidth(), 30);
            }
        }

        void pull()
        {
            BassControl2Dsp::Frame buf[256];
            for (int k = 0; k < 16; ++k)
            {
                const int n = dsp->popFrames (buf, 256);
                for (int i = 0; i < n; ++i)
                {
                    // nur die Anzeige glätten (Linie, Note, Hz und Verlauf ruhig), der Klang bleibt schnell
                    auto fr = buf[i];
                    const float shown = smoother.push (fr.f0, BassControl2Dsp::frameSeconds);
                    if (fr.f0 > 0.0f && shown > 0.0f && fr.subHz > 0.0f)
                        fr.subHz *= shown / fr.f0;
                    fr.f0 = shown;
                    history[(size_t) head] = fr;
                    head = (head + 1) % historySize;
                }
                if (n < 256)
                    break;
            }
        }

        void capture (double dt, bool instant)
        {
            sampleRate = dsp->getSampleRate() > 0.0 ? dsp->getSampleRate() : 48000.0;
            const int end = dsp->ringWrite.load (std::memory_order_acquire);
            analyser.analyse (dsp->ringDry.data(), BassControl2Dsp::ringSize, end, fresh);
            smoothInto (dryDb, dt, instant);
            analyser.analyse (dsp->ringAdd.data(), BassControl2Dsp::ringSize, end, fresh);
            smoothInto (addDb, dt, instant);
        }

        void smoothInto (std::vector<float>& shown, double dt, bool instant)
        {
            if (instant || shown.size() != fresh.size())
            {
                shown = fresh;
                return;
            }
            // Anstieg schnell, Abfall ruhig, unabhängig von der Bildrate
            const float up = pb::smooth::approach (dt, 25.0f), down = pb::smooth::approach (dt, 250.0f);
            for (size_t k = 0; k < shown.size(); ++k)
                shown[k] += (fresh[k] - shown[k]) * (fresh[k] > shown[k] ? up : down);
        }

        static constexpr int historySize = 800;   // 4 s à 5 ms

        juce::AudioProcessorValueTreeState& params;
        BassControl2Dsp* dsp;
        pro::ParamRef lo, hi;
        pro::ParamRef* hover = nullptr;
        pro::ParamRef* drag = nullptr;
        std::vector<BassControl2Dsp::Frame> history;
        int head = 0;
        bc2curves::Spectrum analyser;
        std::vector<float> fresh, dryDb, addDb;
        double sampleRate = 48000.0;
        bc2curves::PitchSmoother smoother;
        mutable bc2curves::OutputEq eq;
        bool staticView = false;
    };

    //==============================================================================
    class Editor : public Frame
    {
    public:
        Editor (pb::Processor& p, BassControl2Dsp& live, BassControl2Dsp* demo)
            : Frame (p), params (p.params), scope (p.params, live)
        {
            content().addAndMakeVisible (scope);
            scope.setBounds (0, 0, designW, contentH);
            build();
            setHintKey ("hint.bc2");
            if (demo != nullptr)
                scope.showStatic (*demo);
            layoutContent();
            tick();
            start();
            clock = std::make_unique<pb::smooth::FrameClock> (scope, [this] (double dt) { scope.advance (dt); });
        }

    protected:
        void layoutContent() override
        {
            for (auto& place : placers)
                place();
        }

        void tick() override
        {
            scope.update();
            for (auto& m : modules)
            {
                const bool on = rawValue (params, m.power) > 0.5f;
                for (auto* c : m.parts)
                {
                    if (auto* ctl = dynamic_cast<pro::Control*> (c))
                        ctl->setActive (on);
                    else
                        c->setInterceptsMouseClicks (on, on);
                    c->setAlpha (on ? 1.0f : 0.42f);
                }
            }
        }

    private:
        struct Module
        {
            juce::String power;
            std::vector<juce::Component*> parts;
        };

        template <typename C>
        C& own (std::unique_ptr<C> c)
        {
            auto& r = *c;
            content().addAndMakeVisible (r);
            owned.push_back (std::move (c));
            return r;
        }

        SmallKnob& knob (const juce::String& id, const juce::String& captionKey, const juce::String& tip, int size, int x, int cy)
        {
            auto& k = own (std::make_unique<SmallKnob> (params, id, size));
            if (captionKey.isNotEmpty()) k.setCaptionKey (captionKey);
            if (tip.isNotEmpty())        k.setTooltipKey (tip);
            placers.push_back ([&k, x, cy, size] { k.setTopCentre (x, cy - (size + 12) / 2); });
            return k;
        }

        Stepper& stepper (const juce::String& id, const juce::String& captionKey, const juce::String& tip, int x, int cy, int w)
        {
            auto& s = own (std::make_unique<Stepper> (params, id, captionKey, w));
            s.setTipKey (tip);
            placers.push_back ([&s, x, cy] { s.place (x, cy); });
            return s;
        }

        pro::GlowTag& tag (const juce::String& id, const juce::String& textKey, const juce::String& tip, int x, int top, bool centred)
        {
            auto& t = own (std::make_unique<pro::GlowTag> (params, id, textKey));
            if (tip.isNotEmpty()) t.setTooltipKey (tip);
            placers.push_back ([&t, x, top, centred]
            {
                if (centred) t.setTopCentre (x, top);
                else         t.setBounds (x, top, t.preferredSize().x, t.preferredSize().y);
            });
            return t;
        }

        void build()
        {
            // Pitch Tracking (Reihe bei y 242)
            constexpr int PY = 242;
            stepper ("pitchMode", "label.mode", "tip.pitchMode", 356, PY - 12, 80);
            tag ("octaveLock", "label.octaveLock", "tip.octaveLock", 356, 262, true);
            const std::tuple<const char*, const char*, const char*, int> row[] = {
                { "rangeLo", "label.rangeLo", "tip.range", 446 }, { "rangeHi", "label.rangeHi", "tip.range", 530 },
                { "confidence", "label.confidence", "tip.confidence", 614 }, { "noiseGate", "label.noiseGate", "tip.noiseGate", 698 },
                { "transient", "label.transient", "tip.transient", 782 }, { "glide", "label.glide", "tip.glide", 866 } };
            for (auto& [id, cap, tip, x] : row)
                knob (id, cap, tip, 40, x, PY);
            stepper ("key", "label.key", "tip.scale", 990, 218, 84);
            stepper ("scale", "label.scale", "tip.scale", 1110, 218, 104);
            stepper ("fallback", "label.fallback", "tip.fallback", 990, 268, 84);
            stepper ("manualNote", "label.manual", "tip.manual", 1110, 268, 104);

            // Module: Kopf-Schild, Reihen ab y 428 im Abstand 84 (Mockup MODS)
            struct Item { char kind; const char* id; const char* cap; const char* tip; };
            struct Spec { const char* power; const char* title; const char* tip; std::vector<std::vector<Item>> rows; };
            const Spec specs[6] = {
                { "subOn", "module.sub", "tip.subOn",
                  { { { 'k', "subOffset", "label.offset", "tip.subOffset" }, { 'k', "subLevel", "label.level", "tip.subLevel" }, { 'k', "subWidth", "label.width", "tip.subWidth" } },
                    { { 'd', "subSlope", "label.slope", "tip.subSlope" }, { 'k', "gateThreshold", "label.gate", "tip.gate" }, { 'd', "gateMode", "label.gateMode", "tip.gateMode" } },
                    { { 'k', "gateAttack", "label.attack", "tip.gateAttack" }, { 'k', "gateRelease", "label.release", "tip.gateRelease" } } } },
                { "boostOn", "module.boost", "tip.boostOn",
                  { { { 'k', "boostGain", "label.gain", "tip.boostGain" }, { 'k', "boostQ", "label.q", "tip.boostQ" } } } },
                { "resoOn", "module.reso", "tip.resoOn",
                  { { { 'k', "resoIntensity", "label.intensity", "tip.resoIntensity" }, { 'd', "resoSlope", "label.slope", "tip.resoSlope" } },
                    { { 'k', "resoDrive", "label.drive", "tip.resoDrive" }, { 'k', "resoMix", "label.mix", "tip.resoMix" } } } },
                { "satOn", "module.sat", "tip.satOn",
                  { { { 'd', "satMode", "label.mode", "tip.satMode" }, { 'k', "satDrive", "label.drive", "tip.satDrive" }, { 'k', "satBias", "label.bias", "tip.satBias" } },
                    { { 'd', "satQuality", "label.quality", "tip.satQuality" }, { 'k', "satEven", "label.evenOdd", "tip.satEven" }, { 'k', "satShape", "label.shape", "tip.satShape" } },
                    { { 'd', "satTarget", "label.target", "tip.satTarget" }, { 'k', "satNarrow", "label.narrow", "tip.satNarrow" } } } },
                { "compOn", "module.comp", "tip.compOn",
                  { { { 'd', "compMode", "label.mode", "tip.compMode" }, { 'k', "compThreshold", "label.threshold", "tip.compThreshold" }, { 'k', "compRatio", "label.ratio", "tip.compRatio" } },
                    { { 'k', "compAttack", "label.attack", "tip.compAttack" }, { 'k', "compRelease", "label.release", "tip.compRelease" }, { 'k', "compMix", "label.parallel", "tip.compMix" } },
                    { { 't', "compMakeup", "label.autoMakeup", "tip.compMakeup" } } } },
                { nullptr, "module.out", nullptr,
                  { { { 't', "hpOn", "label.hp", "tip.hp" }, { 'k', "hpFreq", "label.freq", "tip.hp" } },
                    { { 't', "monoOn", "label.mono", "tip.mono" }, { 'k', "monoFreq", "label.freq", "tip.mono" } },
                    { { 'k', "ceiling", "label.ceiling", "tip.ceiling" } } } } };

            for (int mi = 0; mi < 6; ++mi)
            {
                const auto& M = specs[mi];
                const int x0 = geo::colX (mi), w = geo::colW[mi];
                const bool out = M.power == nullptr;
                Module mod;
                if (! out)
                {
                    tag (M.power, M.title, M.tip, x0 + 8, 306, false);
                    mod.power = M.power;
                }
                for (size_t ri = 0; ri < M.rows.size(); ++ri)
                {
                    const auto& r = M.rows[ri];
                    const int cy = 428 + (int) ri * 84, n = (int) r.size();
                    const float sw2 = (float) w / (float) juce::jmax (n, w < 200 ? 2 : 3);
                    for (int ii = 0; ii < n; ++ii)
                    {
                        const auto& it = r[(size_t) ii];
                        float xc = (float) x0 + (w < 200 ? (n == 1 && it.kind == 'k' ? (float) w * 0.5f : sw2 * (float) ii + sw2 * 0.5f)
                                                          : sw2 * (float) ii + sw2 * 0.5f);
                        if (out && n == 2) xc = it.kind == 't' ? (float) x0 + 6.0f : (float) (x0 + w - 34);
                        if (out && n == 1) xc = (float) (x0 + w - 34);
                        const int x = juce::roundToInt (xc);
                        juce::Component* c = nullptr;
                        if (it.kind == 'k')
                        {
                            auto& k = knob (it.id, it.cap, it.tip, 36, x, cy);
                            if (juce::String (it.id) == "subWidth")
                                k.setFormatter ([] (float v) { return pro::fmt::number (v, 1) + " " + pb::tr ("unit.oct"); });
                            c = &k;
                        }
                        else if (it.kind == 'd') c = &stepper (it.id, it.cap, it.tip, x, cy, juce::jmin (juce::roundToInt (sw2) - 8, 84));
                        else                     c = &tag (it.id, it.cap, it.tip, x, cy - 12, ! out);
                        if (! out)
                            mod.parts.push_back (c);
                    }
                }
                if (! out)
                    modules.push_back (std::move (mod));
            }

            // Untere Reihe (y 712)
            constexpr int BY = 712;
            knob ("inGain", {}, {}, 38, 330, BY);
            knob ("dryWet", {}, {}, 46, 420, BY);
            knob ("eqSub", {}, {}, 38, 510, BY);
            knob ("eqLow", {}, {}, 38, 590, BY);
            knob ("eqHigh", {}, {}, 38, 670, BY);
            knob ("outGain", {}, {}, 38, 760, BY);
            stepper ("autoGain", "label.autoGain", "tip.autoGain", 880, BY - 8, 96);
            tag ("limiter", "label.limiter", "tip.ceiling", 980, BY - 12, false);
            tag ("delta", "label.delta", "tip.delta", 1080, BY - 12, false);
        }

        juce::AudioProcessorValueTreeState& params;
        Scope scope;
        std::vector<std::unique_ptr<juce::Component>> owned;
        std::vector<std::function<void()>> placers;
        std::vector<Module> modules;
        std::unique_ptr<pb::smooth::FrameClock> clock;   // zuletzt: wird zuerst gelöscht
    };
}
