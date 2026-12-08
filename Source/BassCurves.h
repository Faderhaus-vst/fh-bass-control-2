#pragma once

// Kurven und Spektrum für die Anzeige von PB Bass Control 2 - ohne GUI, damit der Messtest sie prüfen kann.
// Die Formeln bilden die Filter im DSP nach (BassControl2Dsp.cpp): gleiche Frequenzen, Güten und Flanken.

#include <juce_dsp/juce_dsp.h>
#include "BassControl2Dsp.h"
#include <complex>
#include <vector>

namespace bc2curves
{
    using Cplx = std::complex<double>;

    inline double toDb (double gain)     { return 20.0 * std::log10 (juce::jmax (1.0e-9, gain)); }
    inline double fromDb (double db)     { return std::pow (10.0, db / 20.0); }

    /** Sub-Schicht: Bandpass um die Sub-Frequenz (Butterworth-Flanken, 24-96 dB/Okt.) mal Sub-Pegel; dB. */
    inline double subDb (double f, double subHz, double widthOct, int slope, double levelDb)
    {
        const double halfWidth = std::pow (2.0, juce::jlimit (0.5, 8.0, widthOct) * 0.5);
        const double lo = subHz / halfWidth, hi = subHz * halfWidth;
        const double order = 4.0 * (juce::jlimit (0, 3, slope) + 1);   // 24 dB/Okt. = 4. Ordnung je Flanke
        const double hp = 1.0 / (1.0 + std::pow (lo / f, 2.0 * order));
        const double lp = 1.0 / (1.0 + std::pow (f / hi, 2.0 * order));
        return levelDb + 10.0 * std::log10 (juce::jmax (1.0e-18, hp * lp));
    }

    /** Grundton-Boost: Glocke nach Simper auf f0 (Güte wächst mit der Verstärkung wie im DSP); dB. */
    inline double boostDb (double f, double f0, double gainDb, double q)
    {
        const double A = std::pow (10.0, gainDb / 40.0);
        const double k = 1.0 / juce::jmax (0.05, q * A);
        const Cplx s (0.0, f / f0);
        const Cplx h = 1.0 + k * (A * A - 1.0) * s / (s * s + k * s + 1.0);
        return toDb (std::abs (h));
    }

    /** Güte der Resonanz aus der Intensität (wie im DSP). */
    inline double resoQ (double intensity) { return 0.7 + 30.0 * intensity * intensity; }

    /** Resonanz: paralleles Bandpassfilter auf f0 (12/24 dB), kleine Pegel (Drive wirkt wie Verstärkung); dB. */
    inline double resoDb (double f, double f0, double intensity, int slope, double driveDb, double mix)
    {
        const double k = 1.0 / resoQ (intensity);
        const Cplx s (0.0, f / f0);
        Cplx bp = k * s / (s * s + k * s + 1.0);
        if (slope > 0)
            bp *= bp;
        const double effMix = juce::jlimit (0.0, 1.0, mix) * (1.0 + 1.5 * intensity);   // wie sResoMix im DSP
        const Cplx h = 1.0 + effMix * std::sqrt (fromDb (driveDb)) * bp;
        return toDb (std::abs (h));
    }

    /** Knie der Kompression je Modus (dB), wie im DSP. */
    inline double compKnee (int mode)
    {
        return mode == bc2::compGlue ? 10.0 : mode == bc2::compPunch ? 4.0 : mode == bc2::compSustain ? 6.0 : 0.0;
    }

    /** Auto-Makeup (dB), wie im DSP. */
    inline double compMakeup (double thresholdDb, double ratio) { return 0.3 * std::abs (thresholdDb) * (1.0 - 1.0 / ratio); }

    /** Statische Kennlinie: Ausgangspegel zum Eingangspegel (dB), mit weichem Knie und Makeup. */
    inline double compOutDb (double inDb, double thresholdDb, double ratio, double knee, double makeupDb)
    {
        const double slope = 1.0 / juce::jmax (1.0, ratio) - 1.0;
        const double over = inDb - thresholdDb;
        double gr = 0.0;
        if (knee > 0.0 && 2.0 * std::abs (over) <= knee)
            gr = slope * (over + 0.5 * knee) * (over + 0.5 * knee) / (2.0 * knee);
        else if (over > 0.0)
            gr = slope * over;
        return inDb + gr + makeupDb;
    }

    /** Betrag eines Biquads bei f (dB). */
    inline double biquadDb (const Biquad& b, double f, double sampleRate)
    {
        const double w = juce::MathConstants<double>::twoPi * f / sampleRate;
        const Cplx z1 = std::polar (1.0, -w), z2 = z1 * z1;
        const Cplx h = ((double) b.b0 + (double) b.b1 * z1 + (double) b.b2 * z2) / (1.0 + (double) b.a1 * z1 + (double) b.a2 * z2);
        return toDb (std::abs (h));
    }

    /** Ausgangs-EQ (Sub-Shelf 60 Hz, Glocke 180 Hz, High-Shelf 3,5 kHz) und Hochpass (Butterworth 24 dB); dB. */
    struct OutputEq
    {
        void set (double eqSubDb, double eqLowDb, double eqHighDb, bool hpOn, double hpHz, double sampleRate)
        {
            sr = sampleRate;
            sub.lowShelf (60.0, 0.7071, eqSubDb, sr);
            low.peak (180.0, 0.9, eqLowDb, sr);
            high.highShelf (3500.0, 0.7071, eqHighDb, sr);
            hp = hpOn;
            hpFreq = hpHz;
        }

        double db (double f) const
        {
            double v = biquadDb (sub, f, sr) + biquadDb (low, f, sr) + biquadDb (high, f, sr);
            if (hp)
                v += 10.0 * std::log10 (1.0 / (1.0 + std::pow (hpFreq / f, 8.0)));
            return v;
        }

        Biquad sub, low, high;
        bool hp = false;
        double hpFreq = 25.0, sr = 48000.0;
    };

    //==============================================================================
    /** Spektrum (Hann-Fenster, 8192 Punkte) aus einem Ringpuffer - Pegel je Bin in dBFS (Sinus 0 dBFS = 0 dB). */
    class Spectrum
    {
    public:
        static constexpr int order = 13, size = 1 << order, bins = size / 2;

        Spectrum() : fft (order), window ((size_t) size), work ((size_t) (2 * size))
        {
            double sum = 0.0;
            for (int i = 0; i < size; ++i)
            {
                window[(size_t) i] = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::twoPi * (float) i / (float) size);
                sum += window[(size_t) i];
            }
            norm = (float) (2.0 / sum);
        }

        /** ring: Ringpuffer der Länge ringSize (Zweierpotenz >= size), end = Schreibposition (exklusiv).
            out bekommt bins Werte in dBFS. */
        void analyse (const float* ring, int ringSize, int end, std::vector<float>& out)
        {
            const int mask = ringSize - 1;
            for (int i = 0; i < size; ++i)
                work[(size_t) i] = ring[(end - size + i) & mask] * window[(size_t) i];
            std::fill (work.begin() + size, work.end(), 0.0f);
            fft.performFrequencyOnlyForwardTransform (work.data(), true);
            out.resize ((size_t) bins);
            for (int k = 0; k < bins; ++k)
                out[(size_t) k] = (float) toDb (work[(size_t) k] * norm);
        }

        static double binHz (double sampleRate) { return sampleRate / size; }

    private:
        juce::dsp::FFT fft;
        std::vector<float> window, work;
        float norm = 1.0f;
    };

    /** Pegel bei Frequenz f aus einem Spektrum (Bins in dB): zwischen Bins interpoliert, über mehrere Bins der Höchstwert. */
    inline float levelAt (const std::vector<float>& db, double fLo, double fHi, double binHz)
    {
        if (db.empty())
            return -120.0f;
        const double a = fLo / binHz, b = fHi / binHz;
        const int last = (int) db.size() - 1;
        if (b - a < 1.0)
        {
            const double c = juce::jlimit (0.0, (double) last, 0.5 * (a + b));
            const int i = juce::jmin (last - 1, (int) c);
            const float t = (float) (c - i);
            return db[(size_t) i] + t * (db[(size_t) i + 1] - db[(size_t) i]);
        }
        float m = -200.0f;
        for (int i = juce::jlimit (0, last, (int) std::ceil (a)); i <= juce::jlimit (0, last, (int) b); ++i)
            m = juce::jmax (m, db[(size_t) i]);
        return m;
    }
    //==============================================================================
    /** Ruhige Tonhöhe nur für die Anzeige (der Klang nutzt weiter die schnelle Tonhöhe des DSP):
          - kleine Abweichungen (Vibrato, Glide) werden zeitlich geglättet,
          - ein Sprung um mehr als 1,5 Halbtöne gilt erst, wenn die neue Note 50 ms stabil anliegt
            (einzelne Fehlerkennungen und Oktavsprünge flackern nicht durch),
          - die angezeigte Tonhöhe gleitet weich zum Ziel,
          - der Notenname wechselt mit Hysterese (erst ab 0,6 Halbtönen Abstand zur gezeigten Note),
          - ohne Tonhöhe bleibt die letzte 250 ms stehen. */
    class PitchSmoother
    {
    public:
        static constexpr double jumpSt = 1.5, stableSec = 0.05, holdSec = 0.25, glideSec = 0.035;

        void reset() { have = false; candTime = noneTime = 0.0; labelNote = -1; }

        /** Ein Messpunkt (dt Sekunden), f0 in Hz (0 = keine). Liefert die angezeigte Tonhöhe in Hz (0 = keine). */
        float push (float f0, double dt)
        {
            if (f0 <= 0.0f)
            {
                noneTime += dt;
                if (noneTime > holdSec)
                {
                    have = false;
                    labelNote = -1;
                }
                return have ? (float) bc2::noteToHz (shown) : 0.0f;
            }
            noneTime = 0.0;
            const double n = bc2::hzToNote (f0);
            if (! have)
            {
                shown = target = candidate = n;
                candTime = 0.0;
                have = true;
            }
            else if (std::abs (n - target) < jumpSt)
            {
                // in der Note: fein geglättet folgen (ganz kleine Schwankungen sehr ruhig)
                const double tau = std::abs (n - target) < 0.25 ? 0.25 : 0.08;
                target += (n - target) * (1.0 - std::exp (-dt / tau));
                candTime = 0.0;
            }
            else
            {
                // neue Note erst übernehmen, wenn sie stabil anliegt
                if (std::abs (n - candidate) < 0.5)
                {
                    candTime += dt;
                    candidate += 0.3 * (n - candidate);
                }
                else
                {
                    candidate = n;
                    candTime = 0.0;
                }
                if (candTime >= stableSec)
                {
                    target = candidate;
                    candTime = 0.0;
                }
            }
            shown += (target - shown) * (1.0 - std::exp (-dt / glideSec));

            if (labelNote < 0 || std::abs (shown - labelNote) > 0.6)
                labelNote = (int) std::round (shown);
            return (float) bc2::noteToHz (shown);
        }

        /** Notenname der angezeigten Tonhöhe (mit Hysterese), leer ohne Tonhöhe. */
        juce::String noteLabel() const { return have && labelNote >= 0 ? bc2::noteName (labelNote) : juce::String(); }

    private:
        double shown = 0.0, target = 0.0, candidate = 0.0, candTime = 0.0, noneTime = 0.0;
        int labelNote = -1;
        bool have = false;
    };
}
