#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_dsp/juce_dsp.h>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

/** Auswahl-Indizes (gespeichert wird der Index - Reihenfolge nie ändern) und Hilfen. */
namespace bc2
{
    enum PitchMode  { pitchAuto = 0, pitchMidi, pitchZero };
    enum Fallback   { fallbackHold = 0, fallbackManual, fallbackHybrid };
    enum GateMode   { gateNormal = 0, gatePercussive };
    enum SatMode    { satTube = 0, satTape, satDiode, satVintage, satCrystal };
    enum SatTarget  { targetDry = 0, targetSub, targetBoth };
    enum CompMode   { compGlue = 0, compPunch, compSustain, compCustom };
    enum AutoGain   { autoGainOff = 0, autoGainRms, autoGainLufs };
    enum Quality    { quality1x = 0, quality2x, quality4x };
    enum Slope      { slope24 = 0, slope48, slope72, slope96 };

    // Schlüssel für das Wörterbuch (Source/Strings.cpp)
    juce::StringArray pitchModeNames();
    juce::StringArray fallbackNames();
    juce::StringArray gateModeNames();
    juce::StringArray satModeNames();
    juce::StringArray satTargetNames();
    juce::StringArray compModeNames();
    juce::StringArray autoGainNames();
    juce::StringArray qualityNames();
    juce::StringArray slopeNames();
    juce::StringArray resoSlopeNames();
    juce::StringArray keyNames();
    juce::StringArray scaleNames();

    /** Tonklassen einer Skala in einer Tonart (Bit 0 = C); scale 0 = aus. */
    int scaleMask (int key, int scale);
    /** Nächste Note der Skala (Kommazahl rein, ganze Note raus); Skala 0 = unverändert. */
    double quantise (double note, int key, int scale);
    juce::String noteName (double midiNote);

    inline double noteToHz (double note) { return 440.0 * std::pow (2.0, (note - 69.0) / 12.0); }
    inline double hzToNote (double hz)   { return 69.0 + 12.0 * std::log2 (juce::jmax (1.0e-6, hz) / 440.0); }

    /** Sub-Versatz im Zero-Latency-Modus: nur -12 oder -24 Halbtöne. */
    inline float zeroLatencyOffset (float offset) { return offset <= -18.0f ? -24.0f : -12.0f; }
}

//==============================================================================
/** Tonhöhenerkennung nach dem YIN-Verfahren, Differenzfunktion über FFT (aus PB Tune übernommen und um
    Suchbereich und Schwelle je Aufruf erweitert). Monophon. */
class PitchDetector
{
public:
    void prepare (double sampleRate, double minHz, double maxHz);

    int getMaxLag() const noexcept { return maxLag; }
    int getMinLag() const noexcept { return minLag; }

    /** Analysiert data[0 .. window + lagMax) (älteste zuerst), Perioden in [lagMin, lagMax].
        Liefert die Periode in Samples oder 0 (stimmlos); quality: 1 = sauber periodisch, 0 = Rauschen. */
    double analyse (const float* data, int window, int lagMin, int lagMax, double threshold, float& quality);

private:
    double sampleRate = 12000.0;
    int minLag = 6, maxLag = 600, fftSize = 2048;
    std::unique_ptr<juce::dsp::FFT> fft;
    std::vector<float> fa, fb;
    std::vector<double> prefix, diff;
};

//==============================================================================
/** Zustandsvariablen-Filter (TPT): stabil, auch wenn die Frequenz in Audiorate wandert. */
struct Svf
{
    float g = 0.1f, k = 1.4142f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
    float ic1 = 0.0f, ic2 = 0.0f;

    void set (double hz, double q, double sr) noexcept
    {
        g = (float) std::tan (juce::MathConstants<double>::pi * juce::jlimit (2.0, sr * 0.45, hz) / sr);
        k = (float) (1.0 / juce::jmax (0.05, q));
        a1 = 1.0f / (1.0f + g * (g + k));
        a2 = g * a1;
        a3 = g * a2;
    }

    inline void process (float x, float& lp, float& bp, float& hp) noexcept
    {
        const float v3 = x - ic2;
        const float v1 = a1 * ic1 + a2 * v3;
        const float v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        lp = v2;
        bp = v1;
        hp = x - k * v1 - v2;
    }

    inline float lowpass (float x) noexcept  { float l, b, h; process (x, l, b, h); return l; }
    inline float highpass (float x) noexcept { float l, b, h; process (x, l, b, h); return h; }
    /** Bandpass mit 0 dB in der Spitze. */
    inline float bandpass (float x) noexcept { float l, b, h; process (x, l, b, h); return b * k; }

    void reset() noexcept { ic1 = ic2 = 0.0f; }
    void snap() noexcept
    {
        if (! (std::abs (ic1) > 1.0e-20f)) ic1 = 0.0f;
        if (! (std::abs (ic2) > 1.0e-20f)) ic2 = 0.0f;
    }
};

/** Biquad (RBJ-Kochbuch), transponierte Direktform II, zwei Kanäle - für feste EQs. */
struct Biquad
{
    float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;
    float z1[2] {}, z2[2] {};

    void lowShelf (double hz, double q, double db, double sr);
    void highShelf (double hz, double q, double db, double sr);
    void peak (double hz, double q, double db, double sr);
    void highpass (double hz, double q, double sr);

    inline float process (int ch, float x) noexcept
    {
        const float y = b0 * x + z1[ch];
        z1[ch] = b1 * x - a1 * y + z2[ch];
        z2[ch] = b2 * x - a2 * y;
        return y;
    }

    void reset() noexcept { z1[0] = z1[1] = z2[0] = z2[1] = 0.0f; }
    void snap() noexcept
    {
        for (int c = 0; c < 2; ++c)
        {
            if (! (std::abs (z1[c]) > 1.0e-20f)) z1[c] = 0.0f;
            if (! (std::abs (z2[c]) > 1.0e-20f)) z2[c] = 0.0f;
        }
    }
};

//==============================================================================
/** DSP von PB Bass Control 2 - ohne JUCE-Processor, damit der Test ihn direkt messen kann.

    Bass-Enhancer, der der Tonhöhe folgt. Alle Module richten sich nach der erkannten Tonhöhe f0 (pro Note):
      1. Sub-Schicht: Sinus bei f0 * 2^(Versatz/12). Pegel aus der Hüllkurve des Grundtons im Eingang; die Phase wird
         bei jeder neuen Note an der Phase des Grundtons im Eingang ausgerichtet (Überblendung 6 ms), im
         Zero-Latency-Modus ist sie fest an die Nulldurchgänge gekoppelt (Frequenzteiler). Danach Bandpass um die
         Sub-Frequenz (Bandbreite in Oktaven, 24-96 dB/Okt.) und Gate (Threshold, Attack, Release; perkussiv =
         Hüllkurve je Anschlag statt Halten).
      2. Grundton-Boost: Glocke auf f0, ±18 dB, variable Güte.
      3. Resonanz: paralleles Bandpassfilter auf f0 (12/24 dB), Intensität = Güte, mit Drive und Mix.
      4. Sättigung: 5 Kennlinien, Drive, Bias, Qualität (1x/2x/4x Oversampling), gerade/ungerade, Form, Schmalband
         (nur das Band um f0 sättigen), Ziel trocken/Sub/beides.
      5. Kompression: Glue/Punch/Sustain/Eigen; Threshold, Ratio, Attack, Release, Auto-Makeup, Parallel-Mix.
         Punch und Sustain enthalten die Hüllkurven-Logik von PB Bass Control (Punch, Sustain Power, Peak Control).
      6. Ausgang: Dry/Wet, 3-Band-EQ, Hochpass, Mono-Bass, Ausgangspegel, Auto-Gain (RMS/LUFS), Brickwall-Limiter.

    Tonhöhe:
      - Automatisch: YIN auf dem auf ~12 kHz heruntergetakteten Eingang, 20 ms Vorausschau (Latenz). Kalibrierung:
        Bereich, Konfidenz, Noise Gate, Transienten, Skala, Fallback (Halten/Manuell/Hybrid), Glättung, Oktav-Sperre.
      - MIDI: tiefste gehaltene Note (+ Pitchbend ±2), Latenz 0 - für mehrstimmiges Material und Busse.
      - Zero Latency: Nulldurchgänge des tiefpassgefilterten Grundtons, Sub nur -12 oder -24 Halbtöne.
    Latenz = Vorausschau (nur Automatisch) + Oversampling der Sättigung (Qualität 2x/4x). */
class BassControl2Dsp
{
public:
    struct Settings
    {
        // Tonhöhe
        int pitchMode = bc2::pitchAuto;
        float rangeLoHz = 30.0f, rangeHiHz = 500.0f;
        float confidence = 0.5f;      // 0..1
        float noiseGateDb = -60.0f;
        float transientMs = 0.0f;     // Erkennung nach einem Anschlag so lange ignorieren
        int key = 0, scale = 0;       // Skala 0 = aus
        int fallback = bc2::fallbackHold;
        float manualNote = 33.0f;     // MIDI-Note (A1)
        float glideMs = 5.0f;
        bool octaveLock = false;

        // Sub
        bool subOn = true;
        float subOffset = -12.0f;     // Halbtöne
        float subLevelDb = -3.0f;
        float subWidthOct = 2.0f;     // Bandbreite des Filters um die Sub-Frequenz
        int subSlope = bc2::slope48;
        float gateDb = -60.0f, gateAttackMs = 3.0f, gateReleaseMs = 120.0f;
        int gateMode = bc2::gateNormal;

        // Grundton-Boost
        bool boostOn = false;
        float boostDb = 0.0f, boostQ = 2.0f;

        // Resonanz
        bool resoOn = false;
        float resoIntensity = 0.5f, resoDriveDb = 0.0f, resoMix = 0.3f;
        int resoSlope = 0;            // 0 = 12 dB, 1 = 24 dB

        // Sättigung
        bool satOn = false;
        int satMode = bc2::satTube, satQuality = bc2::quality1x, satTarget = bc2::targetBoth;
        float satDriveDb = 6.0f, satBias = 0.0f, satEven = 0.3f, satShape = 0.3f, satNarrow = 0.0f;

        // Kompression
        bool compOn = false;
        int compMode = bc2::compGlue;
        float compThresholdDb = -18.0f, compRatio = 3.0f, compAttackMs = 10.0f, compReleaseMs = 120.0f, compMix = 1.0f;
        bool compAutoMakeup = true;

        // Ausgang
        float inputDb = 0.0f, outputDb = 0.0f, dryWet = 1.0f;
        float eqSubDb = 0.0f, eqLowDb = 0.0f, eqHighDb = 0.0f;
        bool hpOn = false;      float hpHz = 25.0f;
        bool monoOn = false;    float monoHz = 120.0f;
        bool limiterOn = false; float ceilingDb = -0.3f;
        int autoGain = bc2::autoGainOff;
        bool delta = false;     // nur hören, was hinzukommt
    };

    void prepare (double sampleRate, int maxBlockSize, int numChannels);
    void reset();

    /** Verarbeitet den Block an Ort und Stelle. midi (optional): Noten für den MIDI-Modus. */
    void process (juce::AudioBuffer<float>&, const Settings&, const juce::MidiBuffer* midi = nullptr);

    /** Aktuelle Gesamtlatenz (Samples); nach einem Wechsel von Modus/Qualität ab dem nächsten Block. */
    int getLatencySamples() const noexcept { return latency; }
    /** Latenz, die ein Modus hätte (für den Host schon vor dem ersten Block). */
    int latencyFor (int pitchMode, int satQuality) const;
    static int lookaheadFor (double sampleRate) { return juce::roundToInt (sampleRate * 0.020); }

    double getSampleRate() const noexcept { return sampleRate; }

    //--- Anzeige (Audio-Thread schreibt, Editor liest) ------------------------------------
    struct Frame
    {
        float f0 = 0.0f;       // Tonhöhe, nach der die Module arbeiten (Hz), 0 = keine
        float subHz = 0.0f;    // Frequenz der Sub-Schicht (Hz), 0 = aus
        float grDb = 0.0f;     // Absenkung durch die Kompression (>= 0)
        float level = 0.0f;    // Spitzenpegel des Originals (linear)
        float added = 0.0f;    // Spitzenpegel dessen, was hinzukommt (linear)
        bool voiced = false;   // f0 stammt aus einer Erkennung bzw. MIDI (nicht aus dem Fallback)
    };
    /** Holt bis zu maxFrames neue Messpunkte (je 5 ms). Nur ein Leser. */
    int popFrames (Frame* dest, int maxFrames);
    static constexpr double frameSeconds = 0.005;

    static constexpr int ringSize = 1 << 14;
    std::array<float, ringSize> ringDry {}, ringAdd {};   // Original und das, was hinzukommt (Mono)
    std::atomic<int> ringWrite { 0 };
    std::atomic<float> lastF0 { 0.0f };

    /** Kennlinie der Sättigung (auch für die Kurve in der Anzeige). drive linear, bias -1..1, even/shape 0..1. */
    static float shapeCurve (float u, int mode, float shape) noexcept;
    static float saturate (float x, int mode, float drive, float bias, float even, float shape) noexcept;

    //--- für den Test ---------------------------------------------------------------------
    float getCurrentNote() const noexcept     { return (float) note; }
    float getCurrentSubHz() const noexcept    { return (float) subHzNow; }
    bool hasPitch() const noexcept            { return havePitch; }

private:
    static constexpr int chunk = 256;

    void configure (int pitchMode, int satQuality);
    void processChunk (float* const* data, int numCh, int n, const Settings&, const juce::MidiBuffer*, int midiOffset);
    void handleMidi (const juce::MidiMessage&, const Settings&);
    void detectorSample (float x, const Settings&);
    void runDetector (const Settings&);
    void zeroLatencySample (float x, const Settings&);
    void acceptPitch (double note, bool voicedNow, bool newNote, const Settings&);
    double fundamentalPhase (double hz, int64_t at, float inGain) const;
    void realign (double f0Hz, double ratio, int64_t at, float inGain);

    double sampleRate = 48000.0;
    int channels = 2, maxBlock = 512;
    int activeMode = bc2::pitchAuto, activeQuality = bc2::quality1x, lookahead = 0, osLatency = 0, latency = 0;
    float switchGain = 1.0f, switchStep = 0.004f;

    // Eingangsring (Vorausschau und trockener Weg), unverstärkt
    static constexpr int inRingSize = 1 << 14, inMask = inRingSize - 1;
    std::array<std::vector<float>, 2> inRing;
    int64_t written = 0;

    // Tonhöhe: Automatisch (bei Eingangszeit, dezimiert)
    PitchDetector detector;
    int decim = 4, decimCount = 0, hop = 24, hopCount = 0;
    double decimRate = 12000.0;
    Svf aaLp1, aaLp2;
    static constexpr int decRingSize = 1 << 12, decMask = decRingSize - 1;
    std::vector<float> decRing, analysis;
    int64_t decWritten = 0;
    struct PitchEvent { int64_t stamp = 0; float note = 0.0f; bool voiced = false; };
    static constexpr int maxEvents = 256;
    std::array<PitchEvent, maxEvents> events;
    int evHead = 0, evCount = 0;
    double detPeriod = 0.0;
    bool detVoiced = false;
    int octaveCount = 0;
    float onsetFast = 0.0f, onsetSlow = 0.0f, cOnFastAtt = 0, cOnFastRel = 0, cOnSlowAtt = 0, cOnSlowRel = 0;
    int64_t transientUntil = 0;

    // Tonhöhe: gemeinsam (bei Ausgabezeit)
    double note = 33.0, rawNote = 33.0, lastVoicedNote = 0.0;
    bool havePitch = false, voicedOut = false, everVoiced = false, onManual = false;
    int64_t unvoicedSince = 0, outTime = 0;
    float pitchFade = 0.0f;
    bool pendingRealign = false;

    // MIDI
    std::array<bool, 128> held {};
    float bend = 0.0f;
    int midiNote = -1;

    // Zero Latency
    Svf zlLp1, zlLp2;
    float zlPrev = 0.0f, zlEnv = 0.0f, cZlRel = 0.0f;
    bool zlArmed = false;
    double zlLastCross = -1.0e9, zlTheta = 0.0;
    std::array<double, 3> zlPeriods {};
    int zlCount = 0;
    double zlLag = 0.0;
    float fundComp = 1.0f;
    juce::MidiBuffer emptyMidi;

    // Sub
    double oscPhase = 0.0, oscPhaseB = 0.0;
    float oscFade = 1.0f, oscFadeStep = 0.01f;
    bool oscFading = false;
    double subHzNow = 0.0;
    Svf fundLp1, fundLp2;
    static constexpr int maxSections = 8;
    std::array<Svf, maxSections> subHp, subLp;
    float env = 0.0f, envSmoothed = 0.0f, cEnvRel = 0.0f, cEnvSmooth = 0.0f;
    int envHoldCount = 0;
    float gateGain = 0.0f, percEnv = 0.0f;
    bool gateOpen = false, percRising = false;

    // Boost / Resonanz / Schmalband
    Svf boost[2], reso1[2], reso2[2];
    std::array<Svf, 2> narrowOs;

    // Sättigung (Oversampling über 3 Kanäle: trocken L/R und Sub)
    std::unique_ptr<juce::dsp::Oversampling<float>> os2, os4;
    juce::AudioBuffer<float> work;           // 0,1 trocken, 2 Sub, 3 f0 (Hz), 4 Sub-Frequenz
    float dcX[3] {}, dcY[3] {};

    // Kompression (Hüllkurven-Logik aus PB Bass Control, mit dessen Knack-Fix)
    float cmpEnv = 0.0f, cmpMs = 0.0f, cmpGrDb = 0.0f;
    int cmpHold = 0, cmpHoldSamples = 0;
    float fastEnv = 0.0f, slowEnv = 0.0f, onsetEnv = 0.0f, punchDb = 0.0f, susDb = 0.0f;
    int fastHold = 0, onsetHold = 0, fastHoldSamples = 0;
    float meanSquare = 0.0f, peakEnv = 0.0f, reduction = 1.0f;
    float cFastAtt = 0, cFastRel = 0, cSlowAtt = 0, cSlowRel = 0, cOnsetAtt = 0, cSusUp = 0, cSusDown = 0, cGainUp = 0, cGainDown = 0;
    float cMs = 0, cPeakAtt = 0, cPeakRel = 0, cRedAtt = 0, cRedRel = 0, cRms = 0;

    // Ausgang
    Biquad eqSub, eqLow, eqHigh;
    float eqShown[3] { 1.0e9f, 1.0e9f, 1.0e9f };
    Svf hp1[2], hp2[2], monoLo1[2], monoLo2[2], monoHi1[2], monoHi2[2];
    float lim = 1.0f, cLimRel = 0.0f;
    Biquad kIn1, kIn2, kOut1, kOut2;
    float msIn = 0.0f, msOut = 0.0f, agDb = 0.0f, cAgMs = 0.0f, cAgGain = 0.0f;

    using Smooth = juce::SmoothedValue<float>;
    Smooth sInput, sOutput, sDryWet, sSubLevel, sBoostDb, sBoostQ, sResoMix, sResoQ, sResoDrive,
           sSatDrive, sSatBias, sSatEven, sSatShape, sSatNarrow, sCompMix, sCeiling,
           sSubOn, sBoostOn, sResoOn, sSatOn, sCompOn, sHpOn, sMonoOn, sLimOn, sDelta, sAgOn,
           sEqSub, sEqLow, sEqHigh, sMakeup;
    juce::SmoothedValue<float, juce::ValueSmoothingTypes::Multiplicative> sHpHz { 25.0f }, sMonoHz { 120.0f }, sSubRatio { 0.5f };

    // Anzeige
    juce::AbstractFifo fifo { 1024 };
    std::array<Frame, 1024> frames;
    int frameCounter = 0, frameLen = 240;
    Frame frameAcc;
};
