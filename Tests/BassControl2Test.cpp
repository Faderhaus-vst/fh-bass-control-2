// Messprogramm für PB Bass Control 2 - läuft im Release-CI, Release nur wenn alles grün ist.
#include "BassControl2Dsp.h"
#include "BassCurves.h"
#include "PbTest.h"

namespace
{
    using Settings = BassControl2Dsp::Settings;
    constexpr double twoPi = juce::MathConstants<double>::twoPi;

    /** Alles aus: nur Dry/Wet und Pegel. */
    Settings neutral()
    {
        Settings s;
        s.subOn = false;
        return s;
    }

    /** Nur die Sub-Schicht hören (Delta), Pegel 0 dB. */
    Settings subOnly (float offset = -12.0f)
    {
        Settings s;
        s.subOn = true;
        s.subOffset = offset;
        s.subLevelDb = 0.0f;
        s.delta = true;
        s.gateDb = -70.0f;
        return s;
    }

    /** Signal mit beliebigem Frequenzverlauf (phasenstetig). hz(t) in Hz. */
    template <typename F>
    pbtest::Buffer sweep (F hz, double seconds, double sr, float amplitude = 0.5f)
    {
        auto b = pbtest::silence (seconds, sr);
        double ph = 0.0;
        for (int i = 0; i < b.getNumSamples(); ++i)
        {
            const float v = amplitude * (float) std::sin (ph);
            b.setSample (0, i, v);
            b.setSample (1, i, v);
            ph += twoPi * hz (i / sr) / sr;
        }
        return b;
    }

    void run (BassControl2Dsp& dsp, pbtest::Buffer& b, const Settings& s, const juce::MidiBuffer* midi = nullptr, int block = 512)
    {
        for (int pos = 0; pos < b.getNumSamples(); pos += block)
        {
            const int len = juce::jmin (block, b.getNumSamples() - pos);
            juce::AudioBuffer<float> view (b.getArrayOfWritePointers(), b.getNumChannels(), pos, len);
            if (midi != nullptr)
            {
                juce::MidiBuffer part;
                for (const auto m : *midi)
                    if (m.samplePosition >= pos && m.samplePosition < pos + len)
                        part.addEvent (m.getMessage(), m.samplePosition - pos);
                dsp.process (view, s, &part);
            }
            else
                dsp.process (view, s);
        }
    }

    /** Frequenz aus steigenden Nulldurchgängen (interpoliert) im Bereich [start, start+len). */
    double zeroCrossHz (const pbtest::Buffer& b, int start, int len, double sr)
    {
        const float* x = b.getReadPointer (0);
        double first = -1.0, last = -1.0;
        int count = 0;
        for (int i = start + 1; i < start + len && i < b.getNumSamples(); ++i)
            if (x[i - 1] < 0.0f && x[i] >= 0.0f)
            {
                const double t = i - 1 + (double) x[i - 1] / ((double) x[i - 1] - (double) x[i]);
                if (first < 0.0) first = t;
                last = t;
                ++count;
            }
        return count >= 2 ? (count - 1) * sr / (last - first) : 0.0;
    }

    /** Größte zweite Differenz - ein Knacks (Sprung in Wert oder Steigung) fällt hier sofort auf. */
    float maxCurvature (const pbtest::Buffer& b, int start, int len)
    {
        const float* x = b.getReadPointer (0);
        float m = 0.0f;
        for (int i = juce::jmax (2, start); i < start + len && i < b.getNumSamples(); ++i)
            m = juce::jmax (m, std::abs (x[i] - 2.0f * x[i - 1] + x[i - 2]));
        return m;
    }

    double semitones (double a, double b) { return a > 0.0 && b > 0.0 ? 12.0 * std::log2 (a / b) : 99.0; }

    /** Verzögerung, bei der das Ausgangssignal am besten auf dem Eingang liegt (tieffrequentes Gemisch:
        IIR-Oversampling ist nicht linearphasig, die Laufzeit im Bass ist die maßgebliche). */
    int measuredLatency (double sr, const Settings& s)
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto x = pbtest::silence (0.6, sr);
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            const float v = 0.3f * (float) (std::sin (twoPi * 97.0 * i / sr) + std::sin (twoPi * 311.0 * i / sr + 0.4)
                                            + 0.5 * std::sin (twoPi * 1013.0 * i / sr));
            x.setSample (0, i, v);
            x.setSample (1, i, v);
        }
        const auto ref = x;
        run (dsp, x, s);
        int best = 0;
        double bestErr = 1.0e30;
        for (int lag = 0; lag < 2000; ++lag)
        {
            double e = 0.0;
            for (int i = (int) (0.3 * sr); i < (int) (0.5 * sr); i += 3)
            {
                const double d = x.getSample (0, i) - ref.getSample (0, i - lag);
                e += d * d;
            }
            if (e < bestErr) { bestErr = e; best = lag; }
        }
        return best;
    }
}

/** Anzeige: Kurven und Spektrum gegen den DSP. Eigene Funktion (nicht inline), damit der Stapelrahmen von main()
    nicht weiter wächst - dort liegen schon viele DSPs. */
#ifdef _MSC_VER
static __declspec(noinline) void displayChecks (pbtest::Report& r, double sr)
#else
__attribute__ ((noinline)) static void displayChecks (pbtest::Report& r, double sr)
#endif
{
    {
        // Anzeige: Kurven der Module entsprechen dem DSP
        namespace cv = bc2curves;
        r.check (pbtest::near ((float) cv::boostDb (55.0, 55.0, 12.0, 2.0), 12.0f, 0.05f) && std::abs (cv::boostDb (220.0, 55.0, 12.0, 2.0)) < 1.0,
                 "Kurve Grundton-Boost: +12 dB auf f0, " + pbtest::fmt ((float) cv::boostDb (220.0, 55.0, 12.0, 2.0)) + " dB zwei Oktaven darüber");
        const double subPeak = cv::subDb (27.5, 27.5, 2.0, bc2::slope48, -3.0), subFar = cv::subDb (27.5 * 4.0, 27.5, 2.0, bc2::slope48, -3.0);
        r.check (pbtest::near ((float) subPeak, -3.0f, 0.1f) && subFar < -40.0,
                 "Kurve Sub-Schicht: Pegel auf der Sub-Frequenz " + pbtest::fmt ((float) subPeak) + " dB, zwei Oktaven darüber " + pbtest::fmt ((float) subFar) + " dB");
        r.check (cv::resoDb (55.0, 55.0, 0.8, 1, 0.0, 0.5) > cv::resoDb (110.0, 55.0, 0.8, 1, 0.0, 0.5) + 6.0,
                 "Kurve Resonanz: Spitze auf f0 (" + pbtest::fmt ((float) cv::resoDb (55.0, 55.0, 0.8, 1, 0.0, 0.5)) + " dB)");
        r.check (pbtest::near ((float) cv::compOutDb (-60.0, -18.0, 4.0, 0.0, 0.0), -60.0f, 0.01f)
                     && pbtest::near ((float) cv::compOutDb (0.0, -18.0, 4.0, 0.0, 0.0), -13.5f, 0.01f),
                 "Kurve Kompression: unter Threshold 1:1, 0 dB rein -> -13,5 dB (Ratio 4)");
        bool monotone = true;
        float prev = -10.0f;
        for (int k = 0; k <= 100; ++k)
        {
            const float y = BassControl2Dsp::saturate (-1.0f + 0.02f * (float) k, bc2::satTube, 4.0f, 0.0f, 0.3f, 0.3f);
            monotone = monotone && y >= prev;
            prev = y;
        }
        r.check (monotone && std::abs (BassControl2Dsp::saturate (0.0f, bc2::satTube, 4.0f, 0.3f, 0.3f, 0.3f)) < 1.0e-6f,
                 "Kurve Sättigung (Röhre): steigend, durch den Nullpunkt");

        // Ausgangs-EQ: Kurve gegen den gemessenen DSP (Sub-Shelf +6 dB bei 40 Hz, Hochpass 60 Hz bei 40 Hz)
        for (bool hp : { false, true })
        {
            auto owned = std::make_unique<BassControl2Dsp>();   // auf dem Heap: main() hat schon viele DSPs auf dem Stapel
            auto& dsp = *owned;
            dsp.prepare (sr, 512, 2);
            auto s = neutral();
            s.eqSubDb = 6.0f;
            s.hpOn = hp;
            s.hpHz = 60.0f;
            auto x = pbtest::sine (40.0, 1.5, sr, 0.25f);
            run (dsp, x, s);
            const float measured = pbtest::toDb (pbtest::magnitudeAt (x, 40.0, sr, 0, (int) (0.8 * sr), (int) (0.5 * sr)) / 0.25f);
            cv::OutputEq eq;
            eq.set (6.0, 0.0, 0.0, hp, 60.0, sr);
            r.check (pbtest::near (measured, (float) eq.db (40.0), 0.5f), juce::String ("Kurve Ausgangs-EQ") + (hp ? " mit Hochpass" : "")
                                                                         + ": 40 Hz gemessen " + pbtest::fmt (measured) + " dB, Kurve " + pbtest::fmt ((float) eq.db (40.0)) + " dB");
        }
    }

    {
        // Anzeige: ruhige Grundton-Anzeige (nur Anzeige, der DSP bleibt schnell)
        bc2curves::PitchSmoother sm;
        constexpr double dt = BassControl2Dsp::frameSeconds;
        const auto st = [] (double a, double b) { return 12.0 * std::log2 (a / b); };
        for (int k = 0; k < 100; ++k) sm.push (55.0f, dt);
        double worst = 0.0;
        for (int k = 0; k < 40; ++k)
            worst = juce::jmax (worst, std::abs (st (sm.push (k < 2 ? 110.0f : 55.0f, dt), 55.0)));   // 10 ms Oktav-Fehlerkennung
        r.check (worst < 0.05, "Grundton-Anzeige: kurze Oktav-Fehlerkennung flackert nicht durch (" + pbtest::fmt ((float) worst, 3) + " HT)");

        double lo = 99.0, hi = -99.0;
        bool labelSteady = true;
        for (int k = 0; k < 300; ++k)
        {
            const double v = st (sm.push (k % 2 == 0 ? 55.0f : 56.6f, dt), 55.0);   // Zittern um eine halbe Note
            if (k > 150) { lo = juce::jmin (lo, v); hi = juce::jmax (hi, v); labelSteady = labelSteady && sm.noteLabel() == "A1"; }
        }
        r.check (hi - lo < 0.1 && labelSteady, "Grundton-Anzeige: Zittern geglättet (Schwankung " + pbtest::fmt ((float) (hi - lo), 3) + " HT, Name bleibt A1)");

        for (int k = 0; k < 200; ++k) sm.push (55.0f, dt);
        double prev = -99.0, at150 = 0.0;
        bool monotone = true;
        for (int k = 0; k < 60; ++k)
        {
            const double v = st (sm.push (82.41f, dt), 55.0);
            monotone = monotone && v >= prev - 1.0e-3;   // float-Rauschen
            prev = v;
            if (k == 39) at150 = v;   // 200 ms nach dem Sprung
        }
        r.check (monotone && std::abs (at150 - 7.0) < 0.15 && sm.noteLabel() == "E2",
                 "Grundton-Anzeige: neuer Ton nach 200 ms erreicht (" + pbtest::fmt ((float) at150, 2) + " von 7 HT, " + sm.noteLabel() + (monotone ? "" : ", springt zurück") + "), gleitet ohne Überschwingen");

        double lag = 0.0;
        for (int k = 0; k < 100; ++k)
        {
            const double want = 82.41 * std::pow (2.0, 5.0 * k / 100.0 / 12.0);   // Glide +5 HT in 0,5 s
            lag = juce::jmax (lag, std::abs (st (sm.push ((float) want, dt), want)));
        }
        r.check (lag < 1.5, "Grundton-Anzeige folgt einem Glide (größter Abstand " + pbtest::fmt ((float) lag, 2) + " HT)");
    }

    {
        // Anzeige: Spektrum zeigt das Original auf dem Grundton und den Sub darunter (aus den Ringen des DSP)
        auto owned = std::make_unique<BassControl2Dsp>();
        auto& dsp = *owned;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        auto x = pbtest::sine (55.0, 1.0, sr, 0.5f);
        run (dsp, x, s);
        bc2curves::Spectrum spec;
        std::vector<float> dryDb, addDb;
        const int end = dsp.ringWrite.load();
        spec.analyse (dsp.ringDry.data(), BassControl2Dsp::ringSize, end, dryDb);
        spec.analyse (dsp.ringAdd.data(), BassControl2Dsp::ringSize, end, addDb);
        const auto peakHz = [&] (const std::vector<float>& db)
        {
            const auto it = std::max_element (db.begin(), db.end());
            return (double) std::distance (db.begin(), it) * bc2curves::Spectrum::binHz (sr);
        };
        const double fd = peakHz (dryDb), fa = peakHz (addDb);
        const float levelDry = *std::max_element (dryDb.begin(), dryDb.end());
        const double bin = bc2curves::Spectrum::binHz (sr);
        r.check (std::abs (fd - 55.0) <= bin && std::abs (fa - 27.5) <= bin && pbtest::near (levelDry, -6.0f, 1.5f),
                 "Spektrum: Original bei " + pbtest::fmt ((float) fd, 1) + " Hz (" + pbtest::fmt (levelDry) + " dBFS), hinzugefügt bei "
                     + pbtest::fmt ((float) fa, 1) + " Hz");
    }

}

int main()
{
    pbtest::Report r ("PB Bass Control 2");
    constexpr double sr = 48000.0;

    //--- Grundlagen -------------------------------------------------------------------------
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto x = pbtest::silence (0.5, sr);
        run (dsp, x, Settings {});
        r.check (pbtest::peak (x) < 1.0e-6f, "Stille bleibt still (Standard)");
    }

    {
        // alles neutral: Ausgang = Eingang (um die Latenz verzögert)
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        auto x = pbtest::sine (220.0, 0.5, sr, 0.5f);
        auto ref = x;
        run (dsp, x, s);
        const int lat = dsp.getLatencySamples();
        float err = 0.0f;
        for (int i = lat + 2000; i < x.getNumSamples(); ++i)
            err = juce::jmax (err, std::abs (x.getSample (0, i) - ref.getSample (0, i - lat)));
        r.check (err < 1.0e-4f, "Module aus: Ausgang = Eingang (Abweichung " + pbtest::fmt (err, 6) + ")");
    }

    //--- Latenz je Modus ----------------------------------------------------------------------
    for (int mode : { bc2::pitchAuto, bc2::pitchMidi, bc2::pitchZero })
        for (int q : { bc2::quality1x, bc2::quality2x, bc2::quality4x })
        {
            auto s = neutral();
            s.pitchMode = mode;
            s.satQuality = q;
            BassControl2Dsp probe;
            probe.prepare (sr, 512, 2);
            const int reported = probe.latencyFor (mode, q);
            auto warm = pbtest::silence (0.05, sr);
            run (probe, warm, s);
            const int measured = measuredLatency (sr, s);
            const bool expectedZero = mode != bc2::pitchAuto && q == bc2::quality1x;
            r.check (measured == reported && probe.getLatencySamples() == reported && (! expectedZero || reported == 0),
                     "Latenz Modus " + juce::String (mode) + ", Qualität " + juce::String (q) + ": gemeldet " + juce::String (reported)
                         + ", gemessen " + juce::String (measured));
        }
    r.check (BassControl2Dsp::lookaheadFor (48000.0) == 960 && BassControl2Dsp::lookaheadFor (44100.0) == 882,
             "Automatisch: 20 ms Vorausschau (960 / 882 Samples)");

    //--- Sub folgt der Tonhöhe ------------------------------------------------------------------
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        auto x = pbtest::sine (55.0, 1.0, sr, 0.5f);
        run (dsp, x, s);
        const double f = zeroCrossHz (x, (int) (0.5 * sr), (int) (0.5 * sr), sr);
        const float amp = pbtest::peak (x, (int) (0.5 * sr));
        r.check (std::abs (semitones (f, 27.5)) < 0.05, "Sub -12: 55 Hz -> " + pbtest::fmt ((float) f, 2) + " Hz (Soll 27,5)");
        r.check (pbtest::near (pbtest::toDb (amp), pbtest::toDb (0.5f), 1.0f), "Sub-Pegel 0 dB = Grundton-Pegel: " + pbtest::fmt (pbtest::toDb (amp)) + " dBFS (Soll -6)");
    }

    for (float offset : { -24.0f, 7.0f, 12.0f })
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (offset);
        s.subWidthOct = 3.0f;
        auto x = pbtest::sine (80.0, 1.0, sr, 0.5f);
        run (dsp, x, s);
        const double want = 80.0 * std::pow (2.0, offset / 12.0);
        const double f = zeroCrossHz (x, (int) (0.5 * sr), (int) (0.5 * sr), sr);
        r.check (std::abs (semitones (f, want)) < 0.08, "Versatz " + juce::String ((int) offset) + ": 80 Hz -> " + pbtest::fmt ((float) f, 2)
                                                       + " Hz (Soll " + pbtest::fmt ((float) want, 2) + ")");
    }

    {
        // Sprungnoten: A1 -> E2 -> C2, ohne Knacken, Sub landet auf der neuen Note
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        const double notes[] = { 55.0, 82.41, 65.41 };
        auto x = sweep ([&] (double t) { return notes[juce::jmin (2, (int) (t / 0.6))]; }, 1.8, sr, 0.5f);
        run (dsp, x, s);
        bool freqOk = true;
        juce::String detail;
        for (int k = 0; k < 3; ++k)
        {
            const double f = zeroCrossHz (x, (int) ((k * 0.6 + 0.25) * sr), (int) (0.3 * sr), sr);
            freqOk = freqOk && std::abs (semitones (f, notes[k] * 0.5)) < 0.1;
            detail << pbtest::fmt ((float) f, 1) << " ";
        }
        r.check (freqOk, "Sprungnoten: Sub auf jeder Note (" + detail.trim() + " Hz)");
        const float curv = maxCurvature (x, (int) (0.3 * sr), (int) (1.5 * sr));
        r.check (curv < 2.0e-3f, "Sprungnoten ohne Knacken (zweite Differenz " + pbtest::fmt (curv, 5) + " < 0.002)");
        r.check (pbtest::allFinite (x), "Sprungnoten: keine ungültigen Werte");
    }

    {
        // Gleitnote 40 -> 80 Hz in 0,5 s (808-Glide): Sub folgt innerhalb eines halben Halbtons, ohne Knacken
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        const auto hz = [] (double t) { return t < 0.4 ? 40.0 : t < 0.9 ? 40.0 * std::pow (2.0, (t - 0.4) / 0.5) : 80.0; };
        auto x = sweep (hz, 1.3, sr, 0.5f);
        run (dsp, x, s);
        const int lat = dsp.getLatencySamples();
        double worst = 0.0;
        for (double t = 0.45; t < 0.8; t += 0.05)
        {
            const int start = (int) (t * sr) + lat;
            const double f = zeroCrossHz (x, start, (int) (0.1 * sr), sr);
            const double want = 0.5 * std::sqrt (hz (t) * hz (t + 0.1));
            worst = juce::jmax (worst, std::abs (semitones (f, want)));
        }
        r.check (worst < 0.6, "Gleitnote: Sub folgt (größte Abweichung " + pbtest::fmt ((float) worst, 2) + " Halbtöne < 0,6)");
        const float curv = maxCurvature (x, (int) (0.3 * sr), (int) (0.9 * sr));
        r.check (curv < 1.0e-3f, "Gleitnote ohne Knacken (zweite Differenz " + pbtest::fmt (curv, 5) + ")");
    }

    {
        // Ausrichtung pro Note: Sub (Versatz 0) liegt nach dem Einsatz in Phase mit dem Grundton
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (0.0f);
        auto x = pbtest::silence (1.0, sr);
        for (int i = (int) (0.3 * sr); i < x.getNumSamples(); ++i)
        {
            const float v = 0.5f * (float) std::sin (twoPi * 70.0 * (i - 0.3 * sr) / sr + 1.0);
            x.setSample (0, i, v);
            x.setSample (1, i, v);
        }
        auto ref = x;
        run (dsp, x, s);
        const int lat = dsp.getLatencySamples();
        double dot = 0.0, ea = 0.0, eb = 0.0;
        for (int i = (int) (0.6 * sr); i < (int) (0.95 * sr); ++i)
        {
            const double a = x.getSample (0, i), b = ref.getSample (0, i - lat);
            dot += a * b; ea += a * a; eb += b * b;
        }
        const double corr = dot / std::sqrt (ea * eb + 1.0e-20);
        r.check (corr > 0.95, "Sub pro Note an der Phase des Grundtons ausgerichtet (Korrelation " + pbtest::fmt ((float) corr, 3) + ")");
    }

    //--- Grundton-Boost -------------------------------------------------------------------------
    for (double f0 : { 50.0, 90.0 })
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.boostOn = true;
        s.boostDb = 12.0f;
        s.boostQ = 4.0f;
        auto make = [&]
        {
            auto b = pbtest::silence (1.5, sr);
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const float v = 0.25f * (float) std::sin (twoPi * f0 * i / sr) + 0.25f * (float) std::sin (twoPi * 4.0 * f0 * i / sr);
                b.setSample (0, i, v);
                b.setSample (1, i, v);
            }
            return b;
        };
        auto x = make();
        const auto in = make();
        run (dsp, x, s);
        const int start = (int) (0.8 * sr), len = (int) (0.6 * sr);
        const float gF = pbtest::toDb (pbtest::magnitudeAt (x, f0, sr, 0, start, len) / pbtest::magnitudeAt (in, f0, sr, 0, start, len));
        const float g4 = pbtest::toDb (pbtest::magnitudeAt (x, 4.0 * f0, sr, 0, start, len) / pbtest::magnitudeAt (in, 4.0 * f0, sr, 0, start, len));
        r.check (pbtest::near (gF, 12.0f, 1.0f) && std::abs (g4) < 1.5f,
                 "Grundton-Boost auf " + juce::String ((int) f0) + " Hz: Grundton " + pbtest::fmt (gF) + " dB (Soll +12), 4. Oberton " + pbtest::fmt (g4) + " dB");
    }

    {
        // Boost wandert mit: Sprung 50 -> 75 Hz, danach sitzt er auf 75 Hz
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.boostOn = true;
        s.boostDb = -12.0f;
        s.boostQ = 3.0f;
        auto x = sweep ([] (double t) { return t < 0.6 ? 50.0 : 75.0; }, 1.4, sr, 0.5f);
        run (dsp, x, s);
        const float g = pbtest::toDb (pbtest::magnitudeAt (x, 75.0, sr, 0, (int) (0.9 * sr), (int) (0.4 * sr)) / 0.5f);
        r.check (pbtest::near (g, -12.0f, 1.5f), "Grundton-Boost folgt der Note (75 Hz: " + pbtest::fmt (g) + " dB, Soll -12)");
    }

    //--- MIDI-Modus -----------------------------------------------------------------------------
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (0.0f);
        s.pitchMode = bc2::pitchMidi;
        // Eingang: Akkord (A2 + C#3 + E3), MIDI sagt: Bass ist A1 (33); später C2 (36) + G2 dazu (mehrstimmig)
        auto x = pbtest::silence (1.6, sr);
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            float v = 0.0f;
            for (double f : { 110.0, 138.6, 164.8 })
                v += 0.2f * (float) std::sin (twoPi * f * i / sr);
            x.setSample (0, i, v);
            x.setSample (1, i, v);
        }
        juce::MidiBuffer m;
        m.addEvent (juce::MidiMessage::noteOn (1, 33, (juce::uint8) 100), 100);
        m.addEvent (juce::MidiMessage::noteOff (1, 33), (int) (0.8 * sr));
        m.addEvent (juce::MidiMessage::noteOn (1, 43, (juce::uint8) 100), (int) (0.8 * sr));
        m.addEvent (juce::MidiMessage::noteOn (1, 36, (juce::uint8) 100), (int) (0.8 * sr) + 10);
        run (dsp, x, s, &m);
        const double f1 = zeroCrossHz (x, (int) (0.3 * sr), (int) (0.4 * sr), sr);
        const double f2 = zeroCrossHz (x, (int) (1.1 * sr), (int) (0.4 * sr), sr);
        r.check (std::abs (semitones (f1, 55.0)) < 0.05, "MIDI: Sub auf der MIDI-Note A1 (" + pbtest::fmt ((float) f1, 2) + " Hz, Soll 55)");
        r.check (std::abs (semitones (f2, 65.41)) < 0.05, "MIDI mehrstimmig: tiefste Note C2 (" + pbtest::fmt ((float) f2, 2) + " Hz, Soll 65,41)");
        r.check (dsp.getLatencySamples() == 0, "MIDI: Latenz 0");
        const float curv = maxCurvature (x, (int) (0.2 * sr), (int) (1.3 * sr));
        r.check (curv < 3.0e-3f, "MIDI: Notenwechsel ohne Knacken (zweite Differenz " + pbtest::fmt (curv, 5) + ")");
    }

    {
        // Pitchbend +2 Halbtöne
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (0.0f);
        s.pitchMode = bc2::pitchMidi;
        auto x = pbtest::sine (110.0, 0.8, sr, 0.5f);
        juce::MidiBuffer m;
        m.addEvent (juce::MidiMessage::noteOn (1, 33, (juce::uint8) 100), 0);
        m.addEvent (juce::MidiMessage::pitchWheel (1, 16383), 10);
        run (dsp, x, s, &m);
        const double f = zeroCrossHz (x, (int) (0.4 * sr), (int) (0.35 * sr), sr);
        r.check (std::abs (semitones (f, 55.0 * std::pow (2.0, 2.0 / 12.0))) < 0.05, "MIDI: Pitchbend +2 (" + pbtest::fmt ((float) f, 2) + " Hz)");
    }

    //--- Zero Latency -----------------------------------------------------------------------------
    for (float offset : { -12.0f, -24.0f, 5.0f })
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (offset);
        s.pitchMode = bc2::pitchZero;
        auto x = sweep ([] (double t) { return t < 0.7 ? 60.0 : 90.0; }, 1.4, sr, 0.5f);
        run (dsp, x, s);
        const double ratio = std::pow (2.0, bc2::zeroLatencyOffset (offset) / 12.0);
        const double f1 = zeroCrossHz (x, (int) (0.3 * sr), (int) (0.35 * sr), sr);
        const double f2 = zeroCrossHz (x, (int) (1.0 * sr), (int) (0.35 * sr), sr);
        const float curv = maxCurvature (x, (int) (0.2 * sr), (int) (1.1 * sr));
        r.check (std::abs (semitones (f1, 60.0 * ratio)) < 0.1 && std::abs (semitones (f2, 90.0 * ratio)) < 0.1 && dsp.getLatencySamples() == 0,
                 "Zero Latency, Versatz " + juce::String ((int) offset) + " -> " + juce::String ((int) bc2::zeroLatencyOffset (offset)) + ": "
                     + pbtest::fmt ((float) f1, 2) + " / " + pbtest::fmt ((float) f2, 2) + " Hz, Latenz 0");
        r.check (curv < 2.0e-3f, "Zero Latency " + juce::String ((int) offset) + ": ohne Knacken (zweite Differenz " + pbtest::fmt (curv, 5) + ")");
    }

    //--- Kalibrierung -----------------------------------------------------------------------------
    {
        // Fallback Manuell: ohne Tonhöhe (Rauschen) spielt der Sub die manuelle Note
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (0.0f);
        s.fallback = bc2::fallbackManual;
        s.manualNote = 36.0f;   // C2
        s.confidence = 0.9f;
        auto x = pbtest::noise (1.0, sr, 0.3f);
        run (dsp, x, s);
        const double f = zeroCrossHz (x, (int) (0.5 * sr), (int) (0.45 * sr), sr);
        r.check (std::abs (semitones (f, 65.41)) < 0.3, "Fallback Manuell bei Rauschen: " + pbtest::fmt ((float) f, 2) + " Hz (Soll 65,41)");
    }

    {
        // Noise Gate: leiser Ton unter der Schwelle -> keine Tonhöhe, kein Sub (Fallback Halten)
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        s.noiseGateDb = -30.0f;
        auto x = pbtest::sine (60.0, 0.8, sr, 0.01f);   // -40 dBFS
        run (dsp, x, s);
        r.check (! dsp.hasPitch() && pbtest::peak (x, (int) (0.3 * sr)) < 1.0e-4f, "Noise Gate -30 dB: Ton bei -40 dBFS bleibt ohne Sub");
    }

    {
        // Skala: 58 Hz (zwischen A# und B) in C-Dur -> B1 (61,7 Hz)
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (0.0f);
        s.scale = 2;   // Dur
        s.key = 0;
        auto x = pbtest::sine (59.0, 1.0, sr, 0.5f);
        run (dsp, x, s);
        const double f = zeroCrossHz (x, (int) (0.5 * sr), (int) (0.45 * sr), sr);
        r.check (std::abs (semitones (f, 61.74)) < 0.05, "Skala C-Dur: 59 Hz -> " + pbtest::fmt ((float) f, 2) + " Hz (B1 61,74)");
    }

    {
        // Gate perkussiv: Sub klingt bei gehaltenem Ton ab
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = subOnly (-12.0f);
        s.gateMode = bc2::gatePercussive;
        s.gateReleaseMs = 100.0f;
        auto x = pbtest::sine (60.0, 1.5, sr, 0.5f);
        run (dsp, x, s);
        const int lat = dsp.getLatencySamples();
        const float early = pbtest::peak (x, lat + (int) (0.05 * sr), (int) (0.1 * sr));
        const float late = pbtest::peak (x, lat + (int) (1.0 * sr), (int) (0.3 * sr));
        r.check (early > 0.2f && late < 0.01f, "Gate perkussiv: Anschlag " + pbtest::fmt (pbtest::toDb (early)) + " dB, nach 1 s "
                                                   + pbtest::fmt (pbtest::toDb (late)) + " dB");
    }

    //--- Ausgang ----------------------------------------------------------------------------------
    {
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = Settings {};
        s.inputDb = 18.0f;
        s.satOn = true;
        s.satDriveDb = 12.0f;
        s.limiterOn = true;
        s.ceilingDb = -1.0f;
        auto x = sweep ([] (double) { return 50.0; }, 1.0, sr, 0.9f);
        run (dsp, x, s);
        const float pk = pbtest::peakDb (x, (int) (0.05 * sr));   // nach dem Einblenden des Schalters
        r.check (pk <= -1.0f + 0.001f, "Brickwall-Limiter: Spitze " + pbtest::fmt (pk, 3) + " dB <= -1 dB");
    }

    {
        // Mono unter 150 Hz: gegenphasiger 50-Hz-Ton (nur Seite) verschwindet, 2 kHz bleibt stereo
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.monoOn = true;
        s.monoHz = 150.0f;
        auto x = pbtest::silence (1.0, sr);
        for (int i = 0; i < x.getNumSamples(); ++i)
        {
            const float lo = 0.4f * (float) std::sin (twoPi * 50.0 * i / sr), hi = 0.2f * (float) std::sin (twoPi * 2000.0 * i / sr);
            x.setSample (0, i, lo + hi);
            x.setSample (1, i, -lo - hi);
        }
        run (dsp, x, s);
        const float lo = pbtest::magnitudeAt (x, 50.0, sr, 0, (int) (0.5 * sr), (int) (0.5 * sr));
        const float hi = pbtest::magnitudeAt (x, 2000.0, sr, 0, (int) (0.5 * sr), (int) (0.5 * sr));
        r.check (pbtest::toDb (lo / 0.4f) < -30.0f && std::abs (pbtest::toDb (hi / 0.2f)) < 0.5f,
                 "Mono-Bass 150 Hz: Seite bei 50 Hz " + pbtest::fmt (pbtest::toDb (lo / 0.4f)) + " dB, 2 kHz " + pbtest::fmt (pbtest::toDb (hi / 0.2f)) + " dB");
    }

    {
        // Auto-Gain (LUFS): +9 dB Ausgang wird ausgeglichen
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.outputDb = 9.0f;
        s.autoGain = bc2::autoGainLufs;
        auto x = pbtest::sine (100.0, 4.0, sr, 0.1f);
        run (dsp, x, s);
        const float level = pbtest::rmsDb (x, (int) (3.0 * sr), (int) (0.9 * sr)) - pbtest::toDb (0.1f / std::sqrt (2.0f));
        r.check (std::abs (level) < 0.5f, "Auto-Gain LUFS gleicht +9 dB aus: " + pbtest::fmt (level) + " dB");
    }

    {
        // Hochpass 100 Hz: 30 Hz deutlich leiser
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.hpOn = true;
        s.hpHz = 100.0f;
        auto x = pbtest::sine (30.0, 1.0, sr, 0.5f);
        run (dsp, x, s);
        r.check (pbtest::toDb (pbtest::peak (x, (int) (0.5 * sr)) / 0.5f) < -35.0f, "Hochpass 100 Hz: 30 Hz um mehr als 35 dB gedämpft");
    }

    {
        // Kompression: lauter Ton wird abgesenkt (Eigen, Ratio 4, ohne Makeup)
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        auto s = neutral();
        s.compOn = true;
        s.compMode = bc2::compCustom;
        s.compThresholdDb = -20.0f;
        s.compRatio = 4.0f;
        s.compAutoMakeup = false;
        auto x = pbtest::sine (80.0, 1.0, sr, 0.5f);   // -6 dBFS Spitze: 14 dB drüber -> -10,5 dB
        run (dsp, x, s);
        const float g = pbtest::toDb (pbtest::peak (x, (int) (0.6 * sr)) / 0.5f);
        r.check (pbtest::near (g, -10.5f, 1.0f), "Kompression 4:1 bei -20 dB: " + pbtest::fmt (g) + " dB (Soll -10,5)");
    }

    //--- Kein Knacken bei Punch / Sustain (Logik und Knack-Fix aus PB Bass Control) ------------------
    // Gemessen wird die Spitze über 400 Hz (Hochpass 8. Ordnung) dessen, was die Kompression am Signal ändert, relativ
    // zur Spitze des Ausgangs. Punch unter -58 dB, Sustain unter -50 dB (wie in PB Bass Control).
    {
        const auto hfPeak = [&] (const pbtest::Buffer& b)
        {
            juce::IIRFilter f[4];
            for (auto& x : f)
                x.setCoefficients (juce::IIRCoefficients::makeHighPass (sr, 400.0, 0.7071));
            float pk = 0.0f;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                float v = b.getSample (0, i);
                for (auto& x : f)
                    v = x.processSingleSampleRaw (v);
                if (i > (int) (sr * 0.05))
                    pk = juce::jmax (pk, std::abs (v));
            }
            return pk;
        };

        // Kick/808 mit 3 ms Einblendung: ein harter Einsatz hätte selbst Höhen, die jede Pegeländerung mitskaliert -
        // gemessen werden sollen nur Klicks, die die Modulation erzeugt
        const auto fadeIn = [] (double t) { return t < 0.003 ? (float) (0.5 - 0.5 * std::cos (juce::MathConstants<double>::pi * t / 0.003)) : 1.0f; };
        std::vector<std::pair<juce::String, pbtest::Buffer>> signals;
        {
            auto b = pbtest::silence (3.0, sr);   // Kick: Tonhöhenfall 120 -> 50 Hz, kurzes Abklingen
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const double t = std::fmod (i / sr, 0.5);
                const double phase = twoPi * (50.0 * t + 70.0 * 0.02 * (1.0 - std::exp (-t / 0.02)));
                const float x = 0.7f * fadeIn (t) * (float) (std::exp (-t / 0.12) * std::sin (phase));
                b.setSample (0, i, x);
                b.setSample (1, i, x);
            }
            signals.push_back ({ "Kick", b });
        }
        {
            auto b = pbtest::silence (3.0, sr);   // 808 mit Tonhöhenfall
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const double t = std::fmod (i / sr, 1.0);
                const double phase = twoPi * (45.0 * t + 40.0 * 0.03 * (1.0 - std::exp (-t / 0.03)));
                const float x = 0.7f * fadeIn (t) * (float) (std::exp (-t / 0.6) * std::sin (phase));
                b.setSample (0, i, x);
                b.setSample (1, i, x);
            }
            signals.push_back ({ "808", b });
        }
        {
            auto b = pbtest::silence (3.0, sr);   // Sinus-Bursts mit beliebiger Startphase, 10 ms Rampe
            juce::Random rng (11);
            for (int start = 0; start < b.getNumSamples(); start += (int) (sr * 0.4))
            {
                const double ph = rng.nextDouble() * twoPi;
                const int len = (int) (sr * 0.15), ramp = (int) (sr * 0.01);
                for (int i = 0; i < len && start + i < b.getNumSamples(); ++i)
                {
                    const float e = (float) juce::jmin (1.0, juce::jmin (i, len - i) / (double) ramp);
                    const float x = 0.6f * e * (float) std::sin (ph + twoPi * 55.0 * i / sr);
                    b.setSample (0, start + i, x);
                    b.setSample (1, start + i, x);
                }
            }
            signals.push_back ({ "Sinus-Bursts", b });
        }
        {
            auto b = pbtest::silence (3.0, sr);   // Bassnoten mit wechselnder Stärke
            double phase = 0.0;
            float amp = 0.0f;
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const int k = (int) (i / (sr * 0.25));
                const double hz = k % 3 == 0 ? 41.2 : k % 3 == 1 ? 55.0 : 73.4;
                amp += ((k % 2 == 0 ? 0.6f : 0.2f) - amp) * 0.002f;
                phase += twoPi * hz / sr;
                const float x = amp * (float) std::sin (phase);
                b.setSample (0, i, x);
                b.setSample (1, i, x);
            }
            signals.push_back ({ "Bassnoten", b });
        }

        {
            auto b = pbtest::silence (3.0, sr);   // Kick wie im Messtest von PB Bass Control (55 Hz, 150 ms)
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const double beat = std::fmod (i / sr, 0.5);
                const float x = 0.6f * (float) (std::exp (-beat / 0.15) * std::sin (twoPi * 55.0 * beat));
                b.setSample (0, i, x);
                b.setSample (1, i, x);
            }
            signals.push_back ({ "Kick (BC1)", b });
        }

        // Wie in PB Bass Control: dort arbeitet die Logik hinter der Weiche (LR4 bei 120 Hz). BC2 komprimiert das ganze
        // Signal - damit nur Klicks der Modulation zählen (nicht die Höhen, die schon im Signal sind), wird der Bass
        // vorher genauso bandbegrenzt
        for (auto& [name, sig] : signals)
            for (int ch = 0; ch < sig.getNumChannels(); ++ch)
            {
                juce::IIRFilter lp[2];
                for (auto& f : lp)
                    f.setCoefficients (juce::IIRCoefficients::makeLowPass (sr, 120.0, 0.7071));
                for (auto& f : lp)
                    f.processSamples (sig.getWritePointer (ch), sig.getNumSamples());
            }

        for (int mode : { bc2::compPunch, bc2::compSustain })
            for (auto& [name, sig] : signals)
            {
                auto base = neutral();
                base.compThresholdDb = 0.0f;   // nur die Hüllkurven-Logik, keine Abwärtskompression
                base.compRatio = 8.0f;         // Punch/Sustain 100 %
                base.compAutoMakeup = false;
                auto on = base;
                on.compOn = true;
                on.compMode = mode;
                BassControl2Dsp a, b;
                a.prepare (sr, 512, 2);
                b.prepare (sr, 512, 2);
                auto ref = sig, y = sig;
                run (a, ref, base);
                run (b, y, on);
                pbtest::Buffer change (y);
                change.addFrom (0, 0, ref, 0, 0, ref.getNumSamples(), -1.0f);
                const float relDb = pbtest::toDb (hfPeak (change)) - pbtest::peakDb (y);
                const float limit = mode == bc2::compSustain ? -50.0f : -58.0f;
                r.check (relDb < limit, juce::String ("kein Knacken, ") + (mode == bc2::compPunch ? "Punch" : "Sustain") + ", " + name
                                            + ": Klick-Anteil über 400 Hz " + pbtest::fmt (relDb, 1) + " dB (< " + juce::String ((int) limit) + ")");
            }
    }

    //--- Robustheit -------------------------------------------------------------------------------
    for (double rate : { 44100.0, 48000.0, 96000.0 })
        for (int mode : { bc2::pitchAuto, bc2::pitchMidi, bc2::pitchZero })
        {
            BassControl2Dsp dsp;
            dsp.prepare (rate, 512, 2);
            Settings s;
            s.pitchMode = mode;
            s.boostOn = s.resoOn = s.satOn = s.compOn = s.hpOn = s.monoOn = s.limiterOn = true;
            s.boostDb = 18.0f; s.boostQ = 12.0f;
            s.resoIntensity = 1.0f; s.resoDriveDb = 36.0f; s.resoMix = 1.0f; s.resoSlope = 1;
            s.satDriveDb = 36.0f; s.satQuality = bc2::quality4x; s.satNarrow = 0.5f; s.satBias = 1.0f; s.satEven = 1.0f;
            s.compMode = bc2::compSustain; s.compRatio = 20.0f; s.compThresholdDb = -60.0f;
            s.subLevelDb = 12.0f; s.subOffset = 24.0f; s.subSlope = bc2::slope96;
            s.autoGain = bc2::autoGainRms;
            juce::MidiBuffer m;
            m.addEvent (juce::MidiMessage::noteOn (1, 30, (juce::uint8) 100), 0);
            auto n = pbtest::noise (1.0, rate, 1.0f);
            run (dsp, n, s, &m);
            bool ok = pbtest::allFinite (n);
            for (int satMode = 0; satMode < 5; ++satMode)
            {
                s.satMode = satMode;
                s.compMode = satMode % 4;
                auto t = sweep ([] (double t) { return 30.0 + 400.0 * t; }, 0.5, rate, 1.0f);
                run (dsp, t, s);
                ok = ok && pbtest::allFinite (t);
            }
            auto sil = pbtest::silence (3.5, rate);   // Resonanz Q 30 bei 46 Hz klingt mit +17 dB Makeup lange nach
            s.autoGain = bc2::autoGainOff;
            run (dsp, sil, s);
            // Ratio 20 bei -60 dB mit +17 dB Makeup hält den abklingenden Resonanz-Rest absichtlich laut: geprüft wird,
            // dass er abklingt (keine Selbstoszillation) und endlich bleibt
            const float early = pbtest::peak (sil, (int) (1.0 * rate), (int) (0.4 * rate));
            const float late = pbtest::peak (sil, (int) (3.0 * rate));
            ok = ok && pbtest::allFinite (sil) && late < 0.05f && late < early;
            r.check (ok, "alles am Anschlag, " + juce::String ((int) rate) + " Hz, Modus " + juce::String (mode)
                             + ": keine NaN/Inf, Rest klingt ab");
        }

    {
        // alle Module an, übliche Einstellungen: nach dem Signal wird es wirklich still
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        Settings s;
        s.boostOn = s.resoOn = s.satOn = s.compOn = s.hpOn = s.monoOn = s.limiterOn = true;
        s.boostDb = 6.0f;
        s.satQuality = bc2::quality2x;
        auto x = sweep ([] (double t) { return t < 0.5 ? 50.0 : 70.0; }, 1.0, sr, 0.7f);
        run (dsp, x, s);
        auto sil = pbtest::silence (2.0, sr);
        run (dsp, sil, s);
        r.check (pbtest::peak (sil, (int) (1.0 * sr)) < 1.0e-4f, "alle Module an: Stille nach dem Signal (Rest "
                                                              + pbtest::fmt (pbtest::toDb (pbtest::peak (sil, (int) (1.0 * sr)))) + " dBFS)");
    }

    {
        // Mono-Betrieb
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 1);
        auto s = subOnly (-12.0f);
        auto x = pbtest::sine (55.0, 1.0, sr, 0.5f, 1);
        run (dsp, x, s);
        const double f = zeroCrossHz (x, (int) (0.5 * sr), (int) (0.45 * sr), sr);
        r.check (std::abs (semitones (f, 27.5)) < 0.05 && pbtest::allFinite (x), "Mono: Sub 27,5 Hz (" + pbtest::fmt ((float) f, 2) + ")");
    }

    {
        // Parameter springen (Boost, Sub-Pegel, Drive): ohne Knacken
        BassControl2Dsp dsp;
        dsp.prepare (sr, 512, 2);
        Settings s;
        s.subLevelDb = -12.0f;
        s.boostOn = true;
        s.satOn = true;
        auto x = pbtest::sine (55.0, 1.0, sr, 0.3f);
        juce::AudioBuffer<float> a (x.getArrayOfWritePointers(), 2, 0, (int) (0.5 * sr));
        juce::AudioBuffer<float> b (x.getArrayOfWritePointers(), 2, (int) (0.5 * sr), x.getNumSamples() - (int) (0.5 * sr));
        run (dsp, a, s);
        s.subLevelDb = 6.0f; s.boostDb = 12.0f; s.satDriveDb = 24.0f;
        run (dsp, b, s);
        // Übergang darf nicht "spitzer" sein als der eingeschwungene Klang davor oder danach
        const float before = maxCurvature (x, (int) (0.3 * sr), (int) (0.18 * sr));
        const float after = maxCurvature (x, (int) (0.7 * sr), (int) (0.25 * sr));
        const float jump = maxCurvature (x, (int) (0.49 * sr), (int) (0.1 * sr));
        r.check (jump <= 1.2f * juce::jmax (before, after) + 1.0e-4f, "Parametersprung ohne Knacken (Übergang " + pbtest::fmt (jump, 4)
                                                                    + ", eingeschwungen " + pbtest::fmt (juce::jmax (before, after), 4) + ")");
    }

    displayChecks (r, sr);

    return r.finish();
}
