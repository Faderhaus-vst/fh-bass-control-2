#include "BassControl2Dsp.h"

#include <algorithm>
#include <cmath>

namespace
{
    constexpr double twoPi = juce::MathConstants<double>::twoPi;

    float coeffFor (double sr, double ms) { return (float) std::exp (-1.0 / (sr * 0.001 * juce::jmax (0.01, ms))); }
    float toDb (float x) { return 20.0f * std::log10 (x + 1.0e-12f); }
    float dbToGain (float db) { return std::pow (10.0f, db * 0.05f); }

    void follow (float& env, float x, float att, float rel)
    {
        const float c = x > env ? att : rel;
        env = x + c * (env - x);
    }

    double wrapPhase (double p)
    {
        p = std::fmod (p, twoPi);
        return p < 0.0 ? p + twoPi : p;
    }

    /** Abstand auf dem Kreis, -pi..pi. */
    double circularDiff (double a, double b) { return std::remainder (a - b, twoPi); }

    /** Güte der Teilfilter eines Butterworth-Filters der Ordnung 2*sections. */
    double butterworthQ (int section, int sections)
    {
        const double theta = (2.0 * section + 1.0) * juce::MathConstants<double>::pi / (4.0 * sections);
        return 1.0 / (2.0 * std::cos (theta));
    }
}

//==============================================================================
// Auswahl-Listen (Schlüssel fürs Wörterbuch; Reihenfolge nie ändern)

namespace bc2
{
    juce::StringArray pitchModeNames() { return { "choice.pitch.auto", "choice.pitch.midi", "choice.pitch.zero" }; }
    juce::StringArray fallbackNames()  { return { "choice.fallback.hold", "choice.fallback.manual", "choice.fallback.hybrid" }; }
    juce::StringArray gateModeNames()  { return { "choice.gate.normal", "choice.gate.perc" }; }
    juce::StringArray satModeNames()   { return { "choice.sat.tube", "choice.sat.tape", "choice.sat.diode", "choice.sat.vintage", "choice.sat.crystal" }; }
    juce::StringArray satTargetNames() { return { "choice.target.dry", "choice.target.sub", "choice.target.both" }; }
    juce::StringArray compModeNames()  { return { "choice.comp.glue", "choice.comp.punch", "choice.comp.sustain", "choice.comp.custom" }; }
    juce::StringArray autoGainNames()  { return { "choice.autoGain.off", "RMS", "LUFS" }; }
    juce::StringArray qualityNames()   { return { "1x", "2x", "4x" }; }
    juce::StringArray slopeNames()     { return { "24 dB", "48 dB", "72 dB", "96 dB" }; }
    juce::StringArray resoSlopeNames() { return { "12 dB", "24 dB" }; }
    juce::StringArray keyNames()       { return { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" }; }

    juce::StringArray scaleNames()
    {
        return { "choice.scale.off", "choice.scale.chromatic", "choice.scale.major", "choice.scale.minor",
                 "choice.scale.harmonicMinor", "choice.scale.majorPenta", "choice.scale.minorPenta", "choice.scale.blues" };
    }

    int scaleMask (int key, int scale)
    {
        static constexpr int intervals[] = {
            0xFFF,                                                                          // aus
            0xFFF,                                                                          // Chromatisch
            (1 << 0) | (1 << 2) | (1 << 4) | (1 << 5) | (1 << 7) | (1 << 9) | (1 << 11),   // Dur
            (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 10),   // Moll
            (1 << 0) | (1 << 2) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 8) | (1 << 11),   // Harmonisch Moll
            (1 << 0) | (1 << 2) | (1 << 4) | (1 << 7) | (1 << 9),                          // Dur-Pentatonik
            (1 << 0) | (1 << 3) | (1 << 5) | (1 << 7) | (1 << 10),                         // Moll-Pentatonik
            (1 << 0) | (1 << 3) | (1 << 5) | (1 << 6) | (1 << 7) | (1 << 10),              // Blues
        };
        const int rel = intervals[juce::jlimit (0, (int) std::size (intervals) - 1, scale)];
        key = ((key % 12) + 12) % 12;
        return ((rel << key) | (rel >> (12 - key))) & 0xFFF;
    }

    double quantise (double note, int key, int scale)
    {
        if (scale <= 0)
            return note;
        const int mask = scaleMask (key, scale);
        const int centre = (int) std::round (note);
        for (int d = 0; d <= 6; ++d)
        {
            // die nähere Seite zuerst
            const int first = note >= centre ? centre + d : centre - d, second = note >= centre ? centre - d : centre + d;
            for (int cand : { first, second })
                if (cand >= 0 && ((mask >> (cand % 12)) & 1) != 0)
                    return (double) cand;
        }
        return (double) centre;
    }

    juce::String noteName (double midiNote)
    {
        const int n = (int) std::round (midiNote);
        if (n < 0)
            return "-";
        return keyNames()[n % 12] + juce::String (n / 12 - 1);
    }
}

//==============================================================================
// Tonhöhenerkennung (YIN, aus PB Tune)

void PitchDetector::prepare (double newSampleRate, double minHz, double maxHz)
{
    sampleRate = newSampleRate;
    minLag = juce::jmax (2, (int) std::floor (sampleRate / maxHz));
    maxLag = (int) std::ceil (sampleRate / minHz);
    fftSize = (int) juce::nextPowerOfTwo (2 * maxLag + 4);
    fft = std::make_unique<juce::dsp::FFT> ((int) std::round (std::log2 ((double) fftSize)));
    fa.assign ((size_t) (2 * fftSize), 0.0f);
    fb.assign ((size_t) (2 * fftSize), 0.0f);
    prefix.assign ((size_t) (2 * maxLag + 4), 0.0);
    diff.assign ((size_t) (maxLag + 4), 0.0);
}

double PitchDetector::analyse (const float* data, int window, int lagMin, int lagMax, double threshold, float& quality)
{
    quality = 0.0f;
    lagMin = juce::jlimit (minLag, maxLag - 4, lagMin);
    lagMax = juce::jlimit (lagMin + 3, maxLag, lagMax);
    window = juce::jlimit (minLag, maxLag, window);
    const int total = window + lagMax;

    prefix[0] = 0.0;
    for (int i = 0; i < total; ++i)
        prefix[(size_t) i + 1] = prefix[(size_t) i] + (double) data[i] * data[i];

    const double e0 = prefix[(size_t) window];
    if (e0 / window < 1.0e-9)
        return 0.0;

    // Kreuzkorrelation r(t) = sum_{j<W} x[j] x[j+t] über FFT
    std::fill (fa.begin(), fa.end(), 0.0f);
    std::fill (fb.begin(), fb.end(), 0.0f);
    std::copy (data, data + total, fa.begin());
    std::copy (data, data + window, fb.begin());
    fft->performRealOnlyForwardTransform (fa.data());
    fft->performRealOnlyForwardTransform (fb.data());
    for (int k = 0; k < fftSize; ++k)
    {
        const float ar = fa[(size_t) (2 * k)], ai = fa[(size_t) (2 * k + 1)];
        const float br = fb[(size_t) (2 * k)], bi = fb[(size_t) (2 * k + 1)];
        fa[(size_t) (2 * k)]     = br * ar + bi * ai;
        fa[(size_t) (2 * k + 1)] = br * ai - bi * ar;
    }
    fft->performRealOnlyInverseTransform (fa.data());
    if (fa[0] <= 0.0f)
        return 0.0;
    const double scale = e0 / fa[0];

    // Differenzfunktion, kumulativ normiert (YIN)
    double running = 0.0;
    diff[0] = 1.0;
    for (int t = 1; t <= lagMax; ++t)
    {
        const double et = prefix[(size_t) (t + window)] - prefix[(size_t) t];
        const double d = juce::jmax (0.0, e0 + et - 2.0 * scale * fa[(size_t) t]);
        running += d;
        diff[(size_t) t] = running > 0.0 ? d * t / running : 1.0;
    }

    int best = -1;
    for (int t = lagMin; t < lagMax; ++t)
    {
        if (diff[(size_t) t] < threshold)
        {
            while (t + 1 < lagMax && diff[(size_t) t + 1] < diff[(size_t) t])
                ++t;
            best = t;
            break;
        }
    }

    if (best < 0)
    {
        best = lagMin;
        for (int t = lagMin; t < lagMax; ++t)
            if (diff[(size_t) t] < diff[(size_t) best])
                best = t;
        if (diff[(size_t) best] > 0.5)
        {
            quality = (float) (1.0 - diff[(size_t) best]);
            return 0.0;
        }
    }

    // Oktavfehler nach oben (halbe Periode erkannt): ist die doppelte/dreifache Periode deutlich periodischer, gilt sie
    for (int mult : { 2, 3 })
    {
        const int centre = best * mult, span = juce::jmax (2, centre / 25);
        if (centre + span >= lagMax)
            break;
        int cand = centre - span;
        for (int t = centre - span; t <= centre + span; ++t)
            if (diff[(size_t) t] < diff[(size_t) cand])
                cand = t;
        if (diff[(size_t) best] > 0.04 && diff[(size_t) cand] < 0.5 * diff[(size_t) best] && diff[(size_t) cand] < threshold)
        {
            best = cand;
            break;
        }
    }

    if (best <= lagMin - 1 || best >= lagMax - 1 || best < 1)
        return 0.0;

    const double a = diff[(size_t) best - 1], b = diff[(size_t) best], c = diff[(size_t) best + 1];
    const double denom = a - 2.0 * b + c;
    const double delta = denom > 1.0e-12 ? juce::jlimit (-1.0, 1.0, 0.5 * (a - c) / denom) : 0.0;
    quality = (float) juce::jlimit (0.0, 1.0, 1.0 - b);
    return best + delta;
}

//==============================================================================
// Biquad (RBJ)

namespace
{
    void setBiquad (Biquad& f, double b0, double b1, double b2, double a0, double a1, double a2)
    {
        f.b0 = (float) (b0 / a0); f.b1 = (float) (b1 / a0); f.b2 = (float) (b2 / a0);
        f.a1 = (float) (a1 / a0); f.a2 = (float) (a2 / a0);
    }
}

void Biquad::lowShelf (double hz, double q, double db, double sr)
{
    const double A = std::pow (10.0, db / 40.0), w = twoPi * hz / sr, cw = std::cos (w), al = std::sin (w) / (2.0 * q);
    const double sa = 2.0 * std::sqrt (A) * al;
    setBiquad (*this, A * ((A + 1) - (A - 1) * cw + sa), 2 * A * ((A - 1) - (A + 1) * cw), A * ((A + 1) - (A - 1) * cw - sa),
               (A + 1) + (A - 1) * cw + sa, -2 * ((A - 1) + (A + 1) * cw), (A + 1) + (A - 1) * cw - sa);
}

void Biquad::highShelf (double hz, double q, double db, double sr)
{
    const double A = std::pow (10.0, db / 40.0), w = twoPi * hz / sr, cw = std::cos (w), al = std::sin (w) / (2.0 * q);
    const double sa = 2.0 * std::sqrt (A) * al;
    setBiquad (*this, A * ((A + 1) + (A - 1) * cw + sa), -2 * A * ((A - 1) + (A + 1) * cw), A * ((A + 1) + (A - 1) * cw - sa),
               (A + 1) - (A - 1) * cw + sa, 2 * ((A - 1) - (A + 1) * cw), (A + 1) - (A - 1) * cw - sa);
}

void Biquad::peak (double hz, double q, double db, double sr)
{
    const double A = std::pow (10.0, db / 40.0), w = twoPi * hz / sr, cw = std::cos (w), al = std::sin (w) / (2.0 * q);
    setBiquad (*this, 1 + al * A, -2 * cw, 1 - al * A, 1 + al / A, -2 * cw, 1 - al / A);
}

void Biquad::highpass (double hz, double q, double sr)
{
    const double w = twoPi * hz / sr, cw = std::cos (w), al = std::sin (w) / (2.0 * q);
    setBiquad (*this, (1 + cw) / 2, -(1 + cw), (1 + cw) / 2, 1 + al, -2 * cw, 1 - al);
}

//==============================================================================

void BassControl2Dsp::prepare (double newSampleRate, int maxBlockSize, int numChannels)
{
    sampleRate = newSampleRate;
    maxBlock = juce::jmax (1, maxBlockSize);
    channels = juce::jlimit (1, 2, numChannels);

    for (auto& r : inRing)
        r.assign ((size_t) inRingSize, 0.0f);

    // Erkennung auf ~12 kHz (Tonhöhen bis 1,2 kHz)
    decim = juce::jmax (1, juce::roundToInt (sampleRate / 12000.0));
    decimRate = sampleRate / decim;
    hop = juce::jmax (8, juce::roundToInt (decimRate * 0.002));
    detector.prepare (decimRate, 20.0, 1200.0);
    decRing.assign ((size_t) decRingSize, 0.0f);
    analysis.assign ((size_t) (2 * detector.getMaxLag() + 16), 0.0f);
    aaLp1.set (1500.0, 0.5412, sampleRate);
    aaLp2.set (1500.0, 1.3066, sampleRate);
    cOnFastAtt = coeffFor (decimRate, 0.5);  cOnFastRel = coeffFor (decimRate, 40.0);
    cOnSlowAtt = coeffFor (decimRate, 30.0); cOnSlowRel = coeffFor (decimRate, 200.0);

    // Oversampling der Sättigung (3 Kanäle: trocken L/R, Sub), IIR-Halbband, ganzzahlige Latenz
    using OS = juce::dsp::Oversampling<float>;
    os2 = std::make_unique<OS> (3, 1, OS::filterHalfBandPolyphaseIIR, true, true);
    os4 = std::make_unique<OS> (3, 2, OS::filterHalfBandPolyphaseIIR, true, true);
    os2->initProcessing ((size_t) chunk);
    os4->initProcessing ((size_t) chunk);
    work.setSize (6, chunk);

    cEnvRel = coeffFor (sampleRate, 60.0);
    cEnvSmooth = coeffFor (sampleRate, 2.0);
    cZlRel = coeffFor (sampleRate, 40.0);

    // Laufzeit/Pegel der zwei Tiefpässe (Q 0,707) bei 1,5 x f0: Phase des Grundtons am Nulldurchgang, Hüllkurven-Ausgleich
    {
        const double rho = 1.0 / 1.5, re = 1.0 - rho * rho, im = rho / 0.7071;
        zlLag = 2.0 * std::atan2 (im, re);
        fundComp = (float) (re * re + im * im);   // 1 / |H|^2 je Teilfilter, zwei Teilfilter -> |H|^-2 gesamt
        fundComp = std::sqrt (fundComp) * std::sqrt (fundComp);
    }
    oscFadeStep = (float) (1.0 / (0.006 * sampleRate));
    switchStep = (float) (1.0 / (0.005 * sampleRate));
    frameLen = juce::jmax (1, juce::roundToInt (sampleRate * frameSeconds));

    // Hüllkurven aus PB Bass Control, mit dessen Knack-Fix (f577938): schneller Folger 3 ms mit 15 ms Haltezeit,
    // Gain steigt in 4 ms und fällt in 1,5 ms; Sustain Power mit eigenem Anschlag-Folger (0,5 ms) und eigener
    // Glättung (20 ms hoch, 5 ms zurück), Pausen werden nicht angehoben
    cFastAtt = coeffFor (sampleRate, 3.0);   cFastRel = coeffFor (sampleRate, 40.0);
    fastHoldSamples = juce::roundToInt (sampleRate * 0.015);
    cSlowAtt = coeffFor (sampleRate, 20.0);  cSlowRel = coeffFor (sampleRate, 220.0);
    cOnsetAtt = coeffFor (sampleRate, 0.5);
    cSusUp = coeffFor (sampleRate, 20.0);    cSusDown = coeffFor (sampleRate, 5.0);   // 5 statt 4 ms (ganzes Signal, s.u.)
    cGainUp = coeffFor (sampleRate, 5.0);    cGainDown = coeffFor (sampleRate, 1.5);   // 5 statt 4 ms: hier wird das ganze Signal moduliert
    cMs = coeffFor (sampleRate, 60.0);
    cPeakAtt = coeffFor (sampleRate, 0.3);   cPeakRel = coeffFor (sampleRate, 80.0);
    cRedAtt = coeffFor (sampleRate, 6.0);    cRedRel = coeffFor (sampleRate, 80.0);   // 6 ms statt 0,3 ms: kein Klick
    cRms = coeffFor (sampleRate, 10.0);
    cmpHoldSamples = juce::roundToInt (sampleRate * 0.03);

    cLimRel = coeffFor (sampleRate, 60.0);
    cAgMs = coeffFor (sampleRate, 400.0);
    cAgGain = coeffFor (sampleRate, 500.0);
    kIn1.highShelf (1681.0, 0.7071, 4.0, sampleRate);  kOut1 = kIn1;
    kIn2.highpass (38.0, 0.5, sampleRate);             kOut2 = kIn2;

    for (auto* v : { &sInput, &sOutput, &sDryWet, &sSubLevel, &sBoostDb, &sBoostQ, &sResoMix, &sResoQ, &sResoDrive,
                     &sSatDrive, &sSatBias, &sSatEven, &sSatShape, &sSatNarrow, &sCompMix, &sCeiling, &sEqSub, &sEqLow,
                     &sEqHigh, &sMakeup })
        v->reset (sampleRate, 0.03);
    for (auto* v : { &sSubOn, &sBoostOn, &sResoOn, &sSatOn, &sCompOn, &sHpOn, &sMonoOn, &sLimOn, &sDelta, &sAgOn })
        v->reset (sampleRate, 0.02);
    sHpHz.reset (sampleRate, 0.05);
    sMonoHz.reset (sampleRate, 0.05);
    sSubRatio.reset (sampleRate, 0.03);

    // Startwerte = Standard-Einstellungen (kein Einblenden beim ersten Block)
    const Settings d;
    sInput.setCurrentAndTargetValue (1.0f);
    sOutput.setCurrentAndTargetValue (1.0f);
    sDryWet.setCurrentAndTargetValue (d.dryWet);
    sSubLevel.setCurrentAndTargetValue (dbToGain (d.subLevelDb));
    sSubOn.setCurrentAndTargetValue (d.subOn ? 1.0f : 0.0f);
    sSubRatio.setCurrentAndTargetValue (std::pow (2.0f, d.subOffset / 12.0f));
    sBoostQ.setCurrentAndTargetValue (d.boostQ);
    sResoQ.setCurrentAndTargetValue (0.7f + 30.0f * d.resoIntensity * d.resoIntensity);
    sResoDrive.setCurrentAndTargetValue (1.0f);
    sSatDrive.setCurrentAndTargetValue (dbToGain (d.satDriveDb));
    sCompMix.setCurrentAndTargetValue (d.compMix);
    sCeiling.setCurrentAndTargetValue (dbToGain (d.ceilingDb));
    sHpHz.setCurrentAndTargetValue (d.hpHz);
    sMonoHz.setCurrentAndTargetValue (d.monoHz);

    configure (bc2::pitchAuto, bc2::quality1x);
    reset();
}

int BassControl2Dsp::latencyFor (int pitchMode, int satQuality) const
{
    int os = 0;
    if (satQuality == bc2::quality2x && os2 != nullptr) os = juce::roundToInt (os2->getLatencyInSamples());
    if (satQuality == bc2::quality4x && os4 != nullptr) os = juce::roundToInt (os4->getLatencyInSamples());
    return (pitchMode == bc2::pitchAuto ? lookaheadFor (sampleRate) : 0) + os;
}

void BassControl2Dsp::configure (int pitchMode, int satQuality)
{
    activeMode = juce::jlimit (0, 2, pitchMode);
    activeQuality = juce::jlimit (0, 2, satQuality);
    lookahead = activeMode == bc2::pitchAuto ? lookaheadFor (sampleRate) : 0;
    osLatency = latencyFor (activeMode, activeQuality) - lookahead;
    latency = lookahead + osLatency;

    if (os2 != nullptr) os2->reset();
    if (os4 != nullptr) os4->reset();
    for (int c = 0; c < 3; ++c)
        dcX[c] = dcY[c] = 0.0f;
    for (auto& f : narrowOs)
        f.reset();

    // Tonhöhe neu beginnen (die Zeitachsen der Modi passen nicht zueinander)
    evHead = evCount = 0;
    detVoiced = false;
    detPeriod = 0.0;
    octaveCount = 0;
    held.fill (false);
    midiNote = -1;
    voicedOut = false;
    unvoicedSince = written;
    zlArmed = false;
    zlLastCross = -1.0e9;
    zlCount = 0;
}

void BassControl2Dsp::reset()
{
    for (auto& r : inRing)
        std::fill (r.begin(), r.end(), 0.0f);
    std::fill (decRing.begin(), decRing.end(), 0.0f);
    written = decWritten = 0;
    decimCount = hopCount = 0;
    aaLp1.reset(); aaLp2.reset();
    onsetFast = onsetSlow = 0.0f;
    transientUntil = 0;

    note = rawNote = 33.0;
    lastVoicedNote = 0.0;
    havePitch = voicedOut = everVoiced = onManual = pendingRealign = false;
    unvoicedSince = outTime = 0;
    pitchFade = 0.0f;
    bend = 0.0f;

    zlLp1.reset(); zlLp2.reset();
    zlPrev = zlEnv = 0.0f;
    zlTheta = 0.0;
    zlPeriods.fill (0.0);

    oscPhase = oscPhaseB = 0.0;
    oscFade = 1.0f;
    oscFading = false;
    subHzNow = 0.0;
    fundLp1.reset(); fundLp2.reset();
    for (auto& f : subHp) f.reset();
    for (auto& f : subLp) f.reset();
    env = envSmoothed = 0.0f;
    envHoldCount = 0;
    gateGain = percEnv = 0.0f;
    gateOpen = percRising = false;

    for (int c = 0; c < 2; ++c)
    {
        boost[c].reset(); reso1[c].reset(); reso2[c].reset();
        hp1[c].reset(); hp2[c].reset();
        monoLo1[c].reset(); monoLo2[c].reset(); monoHi1[c].reset(); monoHi2[c].reset();
    }

    cmpEnv = cmpMs = cmpGrDb = 0.0f;
    fastEnv = slowEnv = onsetEnv = punchDb = susDb = 0.0f;
    fastHold = onsetHold = 0;
    meanSquare = peakEnv = 0.0f;
    reduction = 1.0f;

    for (auto* b : { &eqSub, &eqLow, &eqHigh, &kIn1, &kIn2, &kOut1, &kOut2 })
        b->reset();
    lim = 1.0f;
    msIn = msOut = agDb = 0.0f;
    switchGain = 1.0f;
    frameCounter = 0;
    frameAcc = {};
    eqShown[0] = eqShown[1] = eqShown[2] = 1.0e9f;

    configure (activeMode, activeQuality);
}

int BassControl2Dsp::popFrames (Frame* dest, int maxFrames)
{
    const auto scope = fifo.read (maxFrames);
    int n = 0;
    for (int i = 0; i < scope.blockSize1; ++i) dest[n++] = frames[(size_t) (scope.startIndex1 + i)];
    for (int i = 0; i < scope.blockSize2; ++i) dest[n++] = frames[(size_t) (scope.startIndex2 + i)];
    return n;
}

//==============================================================================
// Tonhöhe

void BassControl2Dsp::acceptPitch (double newNote, bool voicedNow, bool forceNew, const Settings& s)
{
    if (! voicedNow)
    {
        if (voicedOut)
        {
            voicedOut = false;
            unvoicedSince = outTime;
        }
        return;
    }

    double nn = newNote;

    // Oktav-Sperre: Sprünge um ziemlich genau eine oder zwei Oktaven gelten als Erkennungsfehler
    if (s.octaveLock && everVoiced)
    {
        const double d = nn - lastVoicedNote;
        for (double k : { 12.0, 24.0, 36.0 })
            if (std::abs (std::abs (d) - k) < 0.8)
            {
                nn -= (d > 0.0 ? k : -k);
                break;
            }
    }

    nn = bc2::quantise (nn, s.key, s.scale);

    const bool jump = ! voicedOut || forceNew || onManual || std::abs (nn - rawNote) > 1.0;
    if (pitchFade <= 0.0f || ! havePitch)
        note = nn;   // erste Tonhöhe: ohne Gleiten
    rawNote = nn;
    lastVoicedNote = nn;
    voicedOut = everVoiced = havePitch = true;
    onManual = false;
    if (jump)
        pendingRealign = true;
}

void BassControl2Dsp::detectorSample (float x, const Settings& s)
{
    const float aa = aaLp2.lowpass (aaLp1.lowpass (x));
    if (++decimCount < decim)
        return;
    decimCount = 0;

    decRing[(size_t) (decWritten & decMask)] = aa;
    ++decWritten;

    const float a = std::abs (aa);
    follow (onsetFast, a, cOnFastAtt, cOnFastRel);
    follow (onsetSlow, a, cOnSlowAtt, cOnSlowRel);
    if (s.transientMs > 0.5f && onsetFast > 2.8f * onsetSlow && onsetFast > 1.0e-3f)
        transientUntil = written + (int64_t) (s.transientMs * 0.001 * sampleRate);

    if (++hopCount >= hop)
    {
        hopCount = 0;
        runDetector (s);
    }
}

void BassControl2Dsp::runDetector (const Settings& s)
{
    const int maxLag = detector.getMaxLag(), minLag = detector.getMinLag();
    const float hiHz = juce::jlimit (40.0f, 1200.0f, juce::jmax (s.rangeHiHz, s.rangeLoHz * 1.5f));
    const float loHz = juce::jlimit (20.0f, hiHz / 1.5f, s.rangeLoHz);
    const int lagMin = juce::jlimit (minLag, maxLag - 8, (int) std::floor (decimRate / hiHz));
    const int lagFull = juce::jlimit (lagMin + 4, maxLag, (int) std::ceil (decimRate / loHz));
    const double conf = juce::jlimit (0.0f, 1.0f, s.confidence);
    const double threshold = 0.08 + 0.30 * (1.0 - conf);
    const float needQuality = (float) (0.45 + 0.5 * conf);

    double p = 0.0;
    float quality = 0.0f;
    int total = 0;

    const auto run = [&] (int window, int lagMax)
    {
        total = window + lagMax;
        const int64_t start = decWritten - total;
        for (int i = 0; i < total; ++i)
            analysis[(size_t) i] = decRing[(size_t) ((start + i) & decMask)];
        return detector.analyse (analysis.data(), window, lagMin, lagMax, threshold, quality);
    };

    const bool loudEnough = toDb (onsetFast) >= s.noiseGateDb && decWritten > 2 * lagFull + 8;
    if (loudEnough)
    {
        // bekannte Periode: kurzes Fenster (aktueller, weniger Verzögerung); misslingt es, das volle Fenster
        if (detVoiced && detPeriod > 0.0)
        {
            const int lagMax = juce::jlimit (lagMin + 4, lagFull, (int) std::ceil (1.35 * detPeriod));
            const int window = juce::jlimit (minLag, lagFull, (int) std::ceil (1.1 * detPeriod));
            p = run (window, lagMax);
            if (quality < needQuality)
                p = 0.0;
        }
        if (p <= 0.0)
        {
            p = run (lagFull, lagFull);
            if (quality < needQuality)
                p = 0.0;
        }
    }

    // Oktavsprung erst glauben, wenn er 30 ms anhält (einzelne Fehlgriffe der Erkennung)
    if (p > 0.0 && detVoiced && detPeriod > 0.0)
    {
        const double r = p / detPeriod;
        const bool octave = std::abs (r - 0.5) < 0.06 || std::abs (r - 2.0) < 0.24;
        if (octave && ++octaveCount * hop < (int) (0.030 * decimRate))
            p = detPeriod;
        else
            octaveCount = 0;
    }

    detVoiced = p > 0.0;
    if (detVoiced)
        detPeriod = p;

    // nach einem Anschlag die Erkennung kurz ignorieren (Klick einer Kick, Zupfgeräusch)
    if (written < transientUntil)
        return;

    PitchEvent e;
    e.stamp = written - (int64_t) ((total / 2) * decim);
    e.voiced = detVoiced;
    e.note = detVoiced ? (float) bc2::hzToNote (decimRate / p) : 0.0f;
    if (evCount == maxEvents)
    {
        evHead = (evHead + 1) % maxEvents;
        --evCount;
    }
    events[(size_t) ((evHead + evCount) % maxEvents)] = e;
    ++evCount;
}

void BassControl2Dsp::zeroLatencySample (float x, const Settings& s)
{
    const double f0 = bc2::noteToHz (note);
    const double hiHz = juce::jlimit (40.0, 1200.0, (double) s.rangeHiHz), loHz = juce::jlimit (20.0, hiHz / 1.5, (double) s.rangeLoHz);
    if ((outTime & 7) == 0)
    {
        const double fc = havePitch ? juce::jlimit (loHz, hiHz * 1.5, 1.5 * f0) : hiHz;
        zlLp1.set (fc, 0.7071, sampleRate);
        zlLp2.set (fc, 0.7071, sampleRate);
    }
    const float xl = zlLp2.lowpass (zlLp1.lowpass (x));
    const float a = std::abs (xl);
    zlEnv = a > zlEnv ? a : a + cZlRel * (zlEnv - a);

    // Phase des Grundtons: läuft mit f0 und wird an den Nulldurchgängen nachgezogen (über eine Periode verteilt)
    if (havePitch)
        zlTheta += twoPi * f0 / sampleRate;

    if (xl < -0.1f * zlEnv)
        zlArmed = true;

    const bool loud = toDb (zlEnv) >= s.noiseGateDb;
    if (zlArmed && zlPrev < 0.0f && xl >= 0.0f && loud)
    {
        const double frac = (double) zlPrev / ((double) zlPrev - (double) xl);   // Durchgang zwischen den Samples
        const double tc = (double) outTime - 1.0 + frac;
        const double period = tc - zlLastCross;
        zlLastCross = tc;
        zlArmed = false;

        if (period >= sampleRate / hiHz && period <= sampleRate / loHz)
        {
            zlPeriods[(size_t) (zlCount % 3)] = period;
            ++zlCount;
            double est = period;
            if (zlCount >= 3)
            {
                auto p = zlPeriods;
                std::sort (p.begin(), p.end());
                est = p[1];
                // Sprung: der jüngste Wert weicht stark ab -> sofort übernehmen
                if (std::abs (std::log2 (period / est)) > 0.08)
                    est = period;
            }

            const bool wasVoiced = voicedOut;
            acceptPitch (bc2::hzToNote (sampleRate / est), true, false, s);
            pendingRealign = false;   // die Phase führt hier die Kopplung

            // Am Durchgang des gefilterten Grundtons hat der Eingang die Phase 'zlLag' (Laufzeit des Tiefpasses)
            const double w = twoPi * bc2::noteToHz (note) / sampleRate;
            const double target = zlLag + w * (1.0 - frac);
            const double err = circularDiff (target, zlTheta);
            if (! wasVoiced)
                zlTheta += err;   // Einsatz: sofort einrasten (Sub ist da noch leise)
            else
                zlTheta += 0.25 * err;
        }
    }
    zlPrev = xl;

    // stimmlos: kein Durchgang mehr seit 2,5 Perioden der tiefsten Note oder zu leise
    if (voicedOut && (! loud || (double) outTime - zlLastCross > 2.5 * sampleRate / loHz))
        acceptPitch (0.0, false, false, s);

    if (zlTheta > 4.0 * twoPi)
        zlTheta -= 4.0 * twoPi;
}

void BassControl2Dsp::handleMidi (const juce::MidiMessage& m, const Settings& s)
{
    bool noteOn = false;
    if (m.isNoteOn())
    {
        held[(size_t) m.getNoteNumber()] = true;
        noteOn = true;
    }
    else if (m.isNoteOff())
        held[(size_t) m.getNoteNumber()] = false;
    else if (m.isAllNotesOff() || m.isAllSoundOff())
        held.fill (false);
    else if (m.isPitchWheel())
        bend = (float) (m.getPitchWheelValue() - 8192) / 8192.0f * 2.0f;
    else
        return;

    // mehrstimmig: die tiefste gehaltene Note bestimmt den Bass
    int lowest = -1;
    for (int n = 0; n < 128; ++n)
        if (held[(size_t) n]) { lowest = n; break; }

    if (lowest < 0)
    {
        midiNote = -1;
        acceptPitch (0.0, false, false, s);
        return;
    }

    const bool changed = lowest != midiNote;
    midiNote = lowest;
    acceptPitch ((double) lowest + bend, true, noteOn && (changed || ! voicedOut || m.getNoteNumber() == lowest), s);
}

double BassControl2Dsp::fundamentalPhase (double hz, int64_t at, float inGain) const
{
    // Einzelne DFT-Zelle über genau eine Periode: Obertöne fallen heraus, übrig bleibt die Phase des Grundtons
    const int n = juce::jlimit (8, inRingSize / 2, juce::roundToInt (sampleRate / juce::jmax (10.0, hz)));
    const double w = twoPi * hz / sampleRate;
    double c = 0.0, sn = 0.0;
    for (int k = 0; k < n; ++k)
    {
        const auto idx = (size_t) ((at - k) & inMask);
        const double x = 0.5 * (inRing[0][idx] + inRing[1][idx]) * inGain;
        c += x * std::cos (w * k);
        sn += x * std::sin (w * k);
    }
    return std::atan2 (c, -sn);   // x[at - k] = A sin (phi - w k)
}

void BassControl2Dsp::realign (double f0Hz, double ratio, int64_t at, float inGain)
{
    const double phiIn = fundamentalPhase (f0Hz, at, inGain);

    // Ziel: Nulldurchgänge von Sub und Grundton fallen zusammen. Unter dem Grundton gibt es mehrere passende
    // Phasen (Teiler) - die nächste zur laufenden nehmen, damit die Überblendung nichts auslöscht.
    double target = wrapPhase (ratio * phiIn);
    if (ratio < 1.0)
    {
        double best = 1.0e9;
        const int options = juce::jlimit (1, 4, (int) std::ceil (1.0 / ratio - 1.0e-6));
        for (int k = 0; k < options; ++k)
        {
            const double cand = wrapPhase (ratio * (phiIn + twoPi * k));
            const double d = std::abs (circularDiff (cand, oscPhase));
            if (d < best) { best = d; target = cand; }
        }
    }

    if (envSmoothed * gateGain < 1.0e-4f)
    {
        oscPhase = target;   // still: direkt setzen
        oscFading = false;
        oscFade = 1.0f;
    }
    else
    {
        oscPhaseB = target;
        oscFade = 0.0f;
        oscFading = true;
    }
}

//==============================================================================
// Sättigung

float BassControl2Dsp::shapeCurve (float u, int mode, float shape) noexcept
{
    switch (mode)
    {
        case bc2::satTube:
        {
            // Röhre: weich, unsymmetrisch (negative Halbwelle früher begrenzt) - gerade Obertöne von selbst
            const float soft = u >= 0.0f ? std::tanh (u) : std::tanh (1.3f * u) / 1.3f;
            const float hard = juce::jlimit (-1.0f / 1.3f, 1.0f, u);
            return soft + shape * (hard - soft);
        }
        case bc2::satTape:
        {
            // Band: symmetrisch, Knie von rund (p 1,5) bis hart (p 7,5)
            const float p = 1.5f + 6.0f * shape;
            return u / std::pow (1.0f + std::pow (std::abs (u), p), 1.0f / p);
        }
        case bc2::satDiode:
        {
            const float soft = u >= 0.0f ? 1.0f - std::exp (-u) : -0.5f * (1.0f - std::exp (2.0f * u));
            const float hard = juce::jlimit (-0.5f, 1.0f, u);
            return soft + shape * (hard - soft);
        }
        case bc2::satVintage:
        {
            // kubisch (Übertrager), Form schärft das Knie
            const float soft = std::abs (u) < 1.5f ? u - (4.0f / 27.0f) * u * u * u : (u > 0.0f ? 1.0f : -1.0f);
            const float hard = juce::jlimit (-1.0f, 1.0f, u);
            return soft + shape * (hard - soft);
        }
        case bc2::satCrystal:
        default:
        {
            // Kristall: Wavefolder - klare, hohe Obertöne; Form = mehr Faltungen
            const float k = juce::MathConstants<float>::halfPi * (1.0f + 2.0f * shape);
            return std::sin (k * u) / k;
        }
    }
}

float BassControl2Dsp::saturate (float x, int mode, float drive, float bias, float even, float shape) noexcept
{
    const float b = 0.5f * bias;
    float y = shapeCurve (x * drive + b, mode, shape) - shapeCurve (b, mode, shape);
    y += even * 0.7f * y * y;   // gerade Obertöne (Gleichanteil nimmt der DC-Filter)
    return y / std::sqrt (drive);
}

//==============================================================================

void BassControl2Dsp::process (juce::AudioBuffer<float>& buffer, const Settings& s, const juce::MidiBuffer* midi)
{
    const int n = buffer.getNumSamples();
    const int numCh = juce::jmin (buffer.getNumChannels(), channels, 2);
    if (n == 0 || numCh == 0)
        return;

    // Zielwerte (pro Block), geglättet pro Sample
    sInput.setTargetValue (dbToGain (juce::jlimit (-24.0f, 24.0f, s.inputDb)));
    sOutput.setTargetValue (dbToGain (juce::jlimit (-24.0f, 24.0f, s.outputDb)));
    sDryWet.setTargetValue (juce::jlimit (0.0f, 1.0f, s.dryWet));
    sSubLevel.setTargetValue (s.subLevelDb <= -59.9f ? 0.0f : dbToGain (juce::jlimit (-60.0f, 12.0f, s.subLevelDb)));
    const float offset = activeMode == bc2::pitchZero ? bc2::zeroLatencyOffset (s.subOffset) : juce::jlimit (-24.0f, 24.0f, s.subOffset);
    sSubRatio.setTargetValue (std::pow (2.0f, offset / 12.0f));
    sBoostDb.setTargetValue (juce::jlimit (-18.0f, 18.0f, s.boostDb));
    sBoostQ.setTargetValue (juce::jlimit (0.2f, 12.0f, s.boostQ));
    const float inten = juce::jlimit (0.0f, 1.0f, s.resoIntensity);
    sResoQ.setTargetValue (0.7f + 30.0f * inten * inten);
    sResoMix.setTargetValue (juce::jlimit (0.0f, 1.0f, s.resoMix) * (1.0f + 1.5f * inten));
    sResoDrive.setTargetValue (dbToGain (juce::jlimit (0.0f, 36.0f, s.resoDriveDb)));
    sSatDrive.setTargetValue (dbToGain (juce::jlimit (0.0f, 36.0f, s.satDriveDb)));
    sSatBias.setTargetValue (juce::jlimit (-1.0f, 1.0f, s.satBias));
    sSatEven.setTargetValue (juce::jlimit (0.0f, 1.0f, s.satEven));
    sSatShape.setTargetValue (juce::jlimit (0.0f, 1.0f, s.satShape));
    sSatNarrow.setTargetValue (juce::jlimit (0.0f, 1.0f, s.satNarrow));
    sCompMix.setTargetValue (juce::jlimit (0.0f, 1.0f, s.compMix));
    const float ratio = juce::jlimit (1.0f, 30.0f, s.compRatio);
    sMakeup.setTargetValue (s.compAutoMakeup ? -0.3f * juce::jmin (0.0f, s.compThresholdDb) * (1.0f - 1.0f / ratio) : 0.0f);
    sCeiling.setTargetValue (dbToGain (juce::jlimit (-24.0f, 0.0f, s.ceilingDb)));
    sEqSub.setTargetValue (juce::jlimit (-12.0f, 12.0f, s.eqSubDb));
    sEqLow.setTargetValue (juce::jlimit (-12.0f, 12.0f, s.eqLowDb));
    sEqHigh.setTargetValue (juce::jlimit (-12.0f, 12.0f, s.eqHighDb));
    sHpHz.setTargetValue (juce::jlimit (10.0f, 400.0f, s.hpHz));
    sMonoHz.setTargetValue (juce::jlimit (20.0f, 500.0f, s.monoHz));
    sSubOn.setTargetValue (s.subOn ? 1.0f : 0.0f);
    sBoostOn.setTargetValue (s.boostOn ? 1.0f : 0.0f);
    sResoOn.setTargetValue (s.resoOn ? 1.0f : 0.0f);
    sSatOn.setTargetValue (s.satOn ? 1.0f : 0.0f);
    sCompOn.setTargetValue (s.compOn ? 1.0f : 0.0f);
    sHpOn.setTargetValue (s.hpOn ? 1.0f : 0.0f);
    sMonoOn.setTargetValue (s.monoOn ? 1.0f : 0.0f);
    sLimOn.setTargetValue (s.limiterOn ? 1.0f : 0.0f);
    sDelta.setTargetValue (s.delta ? 1.0f : 0.0f);
    sAgOn.setTargetValue (s.autoGain != bc2::autoGainOff ? 1.0f : 0.0f);

    float* data[2] = { buffer.getWritePointer (0), buffer.getWritePointer (numCh > 1 ? 1 : 0) };

    for (int offsetIn = 0; offsetIn < n; offsetIn += chunk)
    {
        const int len = juce::jmin (chunk, n - offsetIn);

        // Moduswechsel: vorher ausblenden, dann umschalten (andere Latenz), wieder einblenden
        const bool change = s.pitchMode != activeMode || s.satQuality != activeQuality;
        if (change && (switchGain <= 0.0f || written == 0))
        {
            configure (s.pitchMode, s.satQuality);
            if (written == 0)
                switchGain = 1.0f;
        }

        float* ptrs[2] = { data[0] + offsetIn, data[1] + offsetIn };
        processChunk (ptrs, numCh, len, s, midi, offsetIn);
    }

    // Filterzustände nahe null löschen (Denormale)
    for (int c = 0; c < 2; ++c)
    {
        boost[c].snap(); reso1[c].snap(); reso2[c].snap(); hp1[c].snap(); hp2[c].snap();
        monoLo1[c].snap(); monoLo2[c].snap(); monoHi1[c].snap(); monoHi2[c].snap();
    }
    for (auto& f : subHp) f.snap();
    for (auto& f : subLp) f.snap();
    for (auto* f : { &aaLp1, &aaLp2, &fundLp1, &fundLp2, &zlLp1, &zlLp2, &narrowOs[0], &narrowOs[1] })
        f->snap();
    for (auto* b : { &eqSub, &eqLow, &eqHigh, &kIn1, &kIn2, &kOut1, &kOut2 })
        b->snap();
}

void BassControl2Dsp::processChunk (float* const* data, int numCh, int n, const Settings& s, const juce::MidiBuffer* midi, int midiOffset)
{
    const int64_t chunkStart = written;
    const bool changePending = s.pitchMode != activeMode || s.satQuality != activeQuality;

    const float cGlide = coeffFor (sampleRate, juce::jmax (0.3f, s.glideMs));
    const float cGateAtt = coeffFor (sampleRate, juce::jmax (0.1f, s.gateAttackMs));
    const float cGateRel = coeffFor (sampleRate, juce::jmax (1.0f, s.gateReleaseMs));
    const float gateOpenLevel = dbToGain (s.gateDb), gateCloseLevel = dbToGain (s.gateDb - 3.0f);
    const float pitchFadeStep = (float) (1.0 / (0.02 * sampleRate));
    const int64_t hybridHold = (int64_t) (0.3 * sampleRate);
    const float zlRatio = std::pow (2.0f, bc2::zeroLatencyOffset (s.subOffset) / 12.0f);

    float* wDryL = work.getWritePointer (0);
    float* wDryR = work.getWritePointer (1);
    float* wSub = work.getWritePointer (2);
    float* wF0 = work.getWritePointer (3);
    float* wSubHz = work.getWritePointer (4);
    float* wGain = work.getWritePointer (5);

    // MIDI-Ereignisse dieses Abschnitts (nur im MIDI-Modus)
    const juce::MidiBuffer& mb = (midi != nullptr && activeMode == bc2::pitchMidi) ? *midi : emptyMidi;
    auto midiIt = mb.findNextSamplePosition (midiOffset);

    //--- A: Eingang, Tonhöhe, Sub-Oszillator, Boost, Resonanz -----------------------------------
    for (int i = 0; i < n; ++i)
    {
        while (midiIt != mb.cend() && (*midiIt).samplePosition <= midiOffset + i)
        {
            handleMidi ((*midiIt).getMessage(), s);
            ++midiIt;
        }

        const float inG = sInput.getNextValue();
        const float rawL = data[0][i], rawR = numCh > 1 ? data[1][i] : rawL;
        inRing[0][(size_t) (written & inMask)] = rawL;
        inRing[1][(size_t) (written & inMask)] = rawR;
        const float monoNow = 0.5f * (rawL + rawR) * inG;
        outTime = written - lookahead;

        if (activeMode == bc2::pitchAuto)
        {
            detectorSample (monoNow, s);
            while (evCount > 0 && events[(size_t) evHead].stamp <= outTime)
            {
                const auto& e = events[(size_t) evHead];
                acceptPitch (e.note, e.voiced, false, s);
                evHead = (evHead + 1) % maxEvents;
                --evCount;
            }
        }
        else if (activeMode == bc2::pitchZero)
        {
            zeroLatencySample (monoNow, s);
        }

        // Fallback, solange keine Tonhöhe erkannt wird
        if (! voicedOut)
        {
            const bool manualNow = s.fallback == bc2::fallbackManual
                                || (s.fallback == bc2::fallbackHybrid && (! everVoiced || outTime - unvoicedSince > hybridHold));
            if (manualNow && (! onManual || std::abs (rawNote - s.manualNote) > 0.01))
            {
                if (! havePitch)
                    note = s.manualNote;
                rawNote = juce::jlimit (12.0f, 96.0f, s.manualNote);
                onManual = havePitch = true;
                pendingRealign = activeMode != bc2::pitchZero;
            }
            else if (s.fallback == bc2::fallbackHold && ! everVoiced)
            {
                havePitch = onManual = false;
            }
        }

        note = rawNote + cGlide * (note - rawNote);
        pitchFade = havePitch ? juce::jmin (1.0f, pitchFade + pitchFadeStep) : juce::jmax (0.0f, pitchFade - pitchFadeStep);

        const double f0 = bc2::noteToHz (note);
        const float r = activeMode == bc2::pitchZero ? zlRatio : sSubRatio.getNextValue();
        if (activeMode == bc2::pitchZero)
            sSubRatio.skip (1);
        subHzNow = f0 * r;

        // trockenes Signal bei Ausgabezeit
        const auto idx = (size_t) (outTime & inMask);
        float x[2] = { inRing[0][idx] * inG, inRing[1][idx] * inG };
        const float xMono = 0.5f * (x[0] + x[1]);

        // Hüllkurve des Grundtons: Spitze eine Periode halten, dann fallen (keine Welligkeit bei tiefen Tönen)
        if ((i & 3) == 0)
        {
            const double fc = juce::jlimit (30.0, 2000.0, havePitch ? 1.5 * f0 : (double) s.rangeHiHz);
            fundLp1.set (fc, 0.7071, sampleRate);
            fundLp2.set (fc, 0.7071, sampleRate);
        }
        const float fund = std::abs (fundLp2.lowpass (fundLp1.lowpass (xMono)));
        if (fund >= env)
        {
            env = fund;
            envHoldCount = juce::roundToInt (1.15 * sampleRate / juce::jmax (20.0, f0));
        }
        else if (envHoldCount > 0)
            --envHoldCount;
        else
            env = fund + cEnvRel * (env - fund);
        envSmoothed = env * (havePitch ? fundComp : 1.0f) + cEnvSmooth * (envSmoothed - env * (havePitch ? fundComp : 1.0f));

        if (pendingRealign)
        {
            pendingRealign = false;
            realign (f0, r, outTime, inG);
            if (gateOpen && s.gateMode == bc2::gatePercussive)
                percRising = true;   // neue Note: perkussive Hüllkurve neu starten
        }

        // Gate (mit 3 dB Hysterese); perkussiv: Anstieg mit Attack, dann Abklingen mit Release
        if (! gateOpen && envSmoothed > gateOpenLevel)
        {
            gateOpen = true;
            percRising = true;
        }
        else if (gateOpen && envSmoothed < gateCloseLevel)
            gateOpen = false;

        if (s.gateMode == bc2::gatePercussive)
        {
            if (percRising)
            {
                percEnv = 1.02f + cGateAtt * (percEnv - 1.02f);
                if (percEnv >= 1.0f)
                {
                    percEnv = 1.0f;
                    percRising = false;
                }
            }
            else
                percEnv *= cGateRel;
            gateGain = percEnv;
        }
        else
        {
            follow (gateGain, gateOpen ? 1.0f : 0.0f, cGateAtt, cGateRel);
            percEnv = gateGain;
        }

        // Sub-Oszillator
        float sub;
        if (activeMode == bc2::pitchZero)
        {
            oscPhase = wrapPhase (r * zlTheta);
            sub = (float) std::sin (oscPhase);
        }
        else
        {
            const double dphi = twoPi * subHzNow / sampleRate;
            oscPhase = wrapPhase (oscPhase + dphi);
            sub = (float) std::sin (oscPhase);
            if (oscFading)
            {
                oscPhaseB = wrapPhase (oscPhaseB + dphi);
                oscFade = juce::jmin (1.0f, oscFade + oscFadeStep);
                const float fb = 0.5f - 0.5f * std::cos (juce::MathConstants<float>::pi * oscFade);
                sub = (1.0f - fb) * sub + fb * (float) std::sin (oscPhaseB);
                if (oscFade >= 1.0f)
                {
                    oscPhase = oscPhaseB;
                    oscFading = false;
                }
            }
        }
        sub *= envSmoothed * gateGain * pitchFade * sSubLevel.getNextValue() * sSubOn.getNextValue();

        // Grundton-Boost (Glocke nach Simper) und Resonanz (parallel), beide auf f0
        const float bOn = sBoostOn.getNextValue() * pitchFade;
        const float bDb = sBoostDb.getNextValue() * bOn, bQ = sBoostQ.getNextValue();
        const float rOn = sResoOn.getNextValue() * pitchFade;
        const float rMix = sResoMix.getNextValue() * rOn, rQ = sResoQ.getNextValue(), rDrive = sResoDrive.getNextValue();
        const float A = std::pow (10.0f, bDb / 40.0f);
        if ((i & 3) == 0)
            for (int c = 0; c < 2; ++c)
            {
                boost[c].set (f0, bQ * A, sampleRate);
                reso1[c].set (f0, rQ, sampleRate);
                reso2[c].set (f0, rQ, sampleRate);
            }

        for (int c = 0; c < 2; ++c)
        {
            float lp, bp, hp;
            boost[c].process (x[c], lp, bp, hp);
            x[c] += boost[c].k * (A * A - 1.0f) * bp;

            const float u = std::tanh (x[c] * rDrive) / std::sqrt (rDrive);
            float rv = reso1[c].bandpass (u);
            if (s.resoSlope > 0)
                rv = reso2[c].bandpass (rv);
            x[c] += rMix * rv;
        }

        wDryL[i] = x[0];
        wDryR[i] = x[1];
        wSub[i] = sub;
        wF0[i] = havePitch ? (float) f0 : 0.0f;
        wSubHz[i] = (float) subHzNow;
        wGain[i] = inG;
        ++written;
    }

    //--- B: Sättigung (mit Oversampling) ----------------------------------------------------------
    {
        const float on0 = sSatOn.getCurrentValue(), drive0 = sSatDrive.getCurrentValue(), bias0 = sSatBias.getCurrentValue(),
                    even0 = sSatEven.getCurrentValue(), shape0 = sSatShape.getCurrentValue(), narrow0 = sSatNarrow.getCurrentValue();
        sSatOn.skip (n); sSatDrive.skip (n); sSatBias.skip (n); sSatEven.skip (n); sSatShape.skip (n); sSatNarrow.skip (n);
        const float on1 = sSatOn.getCurrentValue(), drive1 = sSatDrive.getCurrentValue(), bias1 = sSatBias.getCurrentValue(),
                    even1 = sSatEven.getCurrentValue(), shape1 = sSatShape.getCurrentValue(), narrow1 = sSatNarrow.getCurrentValue();

        const bool active = on0 > 0.0f || on1 > 0.0f;
        const bool dryTarget = s.satTarget != bc2::targetSub, subTarget = s.satTarget != bc2::targetDry;

        juce::dsp::AudioBlock<float> block (work.getArrayOfWritePointers(), 3, 0, (size_t) n);
        juce::dsp::Oversampling<float>* os = activeQuality == bc2::quality2x ? os2.get() : activeQuality == bc2::quality4x ? os4.get() : nullptr;
        auto up = os != nullptr ? os->processSamplesUp (block) : block;

        if (active)
        {
            const int total = (int) up.getNumSamples();
            const int factor = juce::jmax (1, total / n);
            const double rate = sampleRate * factor;
            const float cDc = (float) std::exp (-twoPi * 5.0 / rate);
            float* ch[3] = { up.getChannelPointer (0), up.getChannelPointer (1), up.getChannelPointer (2) };

            for (int j = 0; j < total; ++j)
            {
                const float t = (float) j / (float) total;
                const float on = on0 + t * (on1 - on0), drive = drive0 + t * (drive1 - drive0), bias = bias0 + t * (bias1 - bias0),
                            even = even0 + t * (even1 - even0), shape = shape0 + t * (shape1 - shape0),
                            narrow = narrow0 + t * (narrow1 - narrow0);
                const int base = juce::jmin (n - 1, j / factor);

                if ((j & 7) == 0)
                {
                    const double f = wF0[base] > 0.0f ? (double) wF0[base] : 100.0;
                    narrowOs[0].set (f, 2.0, rate);
                    narrowOs[1].set (f, 2.0, rate);
                }

                for (int c = 0; c < 3; ++c)
                {
                    const float xs = ch[c][j];
                    float ys = xs;
                    if (c < 2)
                    {
                        const float band = narrowOs[(size_t) c].bandpass (xs);
                        if (dryTarget)
                        {
                            const float full = saturate (xs, s.satMode, drive, bias, even, shape);
                            const float nb = xs - band + saturate (band, s.satMode, drive, bias, even, shape);
                            ys = full + narrow * (nb - full);
                        }
                    }
                    else if (subTarget)
                    {
                        ys = saturate (xs, s.satMode, drive, bias, even, shape);
                    }

                    // nur den Unterschied ein-/ausblenden, Gleichanteil daraus entfernen
                    const float d = ys - xs;
                    dcY[c] = d - dcX[c] + cDc * dcY[c];
                    dcX[c] = d;
                    ch[c][j] = xs + on * dcY[c];
                }
            }
        }
        else
        {
            for (int c = 0; c < 3; ++c)
                dcX[c] = dcY[c] = 0.0f;
        }

        if (os != nullptr)
            os->processSamplesDown (block);
    }

    //--- C: Sub-Filter, Kompression, Ausgang ----------------------------------------------------
    const int sections = juce::jlimit (1, maxSections, 2 * (juce::jlimit (0, 3, s.subSlope) + 1));   // je Flanke
    const float halfWidth = std::pow (2.0f, juce::jlimit (0.5f, 8.0f, s.subWidthOct) * 0.5f);
    const float thr = juce::jlimit (-60.0f, 0.0f, s.compThresholdDb);
    const float ratio = juce::jlimit (1.0f, 30.0f, s.compRatio);
    const float slope = 1.0f / ratio - 1.0f;
    const float knee = s.compMode == bc2::compGlue ? 10.0f : s.compMode == bc2::compPunch ? 4.0f : s.compMode == bc2::compSustain ? 6.0f : 0.0f;
    const float cAtt = coeffFor (sampleRate, juce::jlimit (0.05f, 500.0f, s.compAttackMs));
    const float cRel = coeffFor (sampleRate, juce::jlimit (5.0f, 5000.0f, s.compReleaseMs));
    const float bcAmount = juce::jlimit (0.0f, 1.0f, (ratio - 1.0f) / 7.0f);
    const bool lufs = s.autoGain == bc2::autoGainLufs;
    constexpr float floorLevel = 1.0e-4f;

    for (int i = 0; i < n; ++i)
    {
        // Sub-Filter: Bandpass um die Sub-Frequenz, Butterworth-Flanken
        float sub = wSub[i];
        if ((i & 7) == 0)
        {
            const double sf = juce::jmax (5.0, (double) wSubHz[i]);
            for (int k = 0; k < sections; ++k)
            {
                const double q = butterworthQ (k, sections);
                subHp[(size_t) k].set (sf / halfWidth, q, sampleRate);
                subLp[(size_t) k].set (sf * halfWidth, q, sampleRate);
            }
        }
        for (int k = 0; k < sections; ++k)
        {
            sub = subHp[(size_t) k].highpass (sub);
            sub = subLp[(size_t) k].lowpass (sub);
        }

        float wet[2] = { wDryL[i] + sub, wDryR[i] + sub };

        // Kompression (verbunden)
        const float cOn = sCompOn.getNextValue() * sCompMix.getNextValue();
        const float makeupDb = sMakeup.getNextValue();
        const float level = juce::jmax (std::abs (wet[0]), std::abs (wet[1]));
        // Erkennung: Glue = RMS (10 ms), sonst Spitze mit Haltezeit (keine Welligkeit bei tiefen Tönen)
        float det;
        if (s.compMode == bc2::compGlue)
        {
            cmpMs = level * level + cRms * (cmpMs - level * level);
            det = std::sqrt (cmpMs) * 1.414f;
        }
        else
        {
            if (level >= cmpEnv)
            {
                cmpEnv = level;
                cmpHold = cmpHoldSamples;
            }
            else if (cmpHold > 0)
                --cmpHold;
            else
                cmpEnv = level + cRel * (cmpEnv - level);
            det = cmpEnv;
        }
        const float over = toDb (det) - thr;
        float gr = 0.0f;
        if (knee > 0.0f && 2.0f * std::abs (over) <= knee)
            gr = slope * (over + 0.5f * knee) * (over + 0.5f * knee) / (2.0f * knee);
        else if (over > 0.0f)
            gr = slope * over;
        cmpGrDb = gr + (gr < cmpGrDb ? cAtt : cRel) * (cmpGrDb - gr);

        // Hüllkurven aus PB Bass Control: Anschlag (Punch) und Ausklang (Sustain Power)
        if (level >= fastEnv)
        {
            fastEnv = level + cFastAtt * (fastEnv - level);
            fastHold = fastHoldSamples;
        }
        else if (fastHold > 0)
            --fastHold;
        else
            fastEnv = level + cFastRel * (fastEnv - level);
        if (level >= onsetEnv)
        {
            onsetEnv = level + cOnsetAtt * (onsetEnv - level);
            onsetHold = fastHoldSamples;
        }
        else if (onsetHold > 0)
            --onsetHold;
        else
            onsetEnv = level + cFastRel * (onsetEnv - level);
        follow (slowEnv, level, cSlowAtt, cSlowRel);

        float punchTarget = 0.0f, susTarget = 0.0f;
        if (s.compMode == bc2::compPunch)
        {
            // weich über -80..-68 dBFS eingeblendet: ein Einsatz aus der Stille springt nicht sofort hoch
            const float slowPresence = juce::jlimit (0.0f, 1.0f, (toDb (slowEnv) + 80.0f) / 12.0f);
            const float diffDb = slowEnv > floorLevel ? slowPresence * juce::jlimit (-30.0f, 30.0f, toDb (fastEnv) - toDb (slowEnv)) : 0.0f;
            punchTarget = juce::jlimit (0.0f, 12.0f, bcAmount * 0.8f * juce::jmax (0.0f, diffDb));
        }
        else if (s.compMode == bc2::compSustain)
        {
            // Abstand zum Mittel anheben; mehr als 18..24 dB darunter ist die Note zu Ende (Pause) - nicht anheben
            const float presence = juce::jlimit (0.0f, 1.0f, (toDb (onsetEnv) + 80.0f) / 20.0f);
            const float belowDb = slowEnv > floorLevel ? juce::jmax (0.0f, toDb (slowEnv) - toDb (onsetEnv)) : 0.0f;
            const float tailDb = belowDb * juce::jlimit (0.0f, 1.0f, (24.0f - belowDb) / 6.0f);
            susTarget = juce::jlimit (0.0f, 10.0f, bcAmount * 0.5f * tailDb * presence);
        }
        punchDb = punchTarget + (punchTarget > punchDb ? cGainUp : cGainDown) * (punchDb - punchTarget);
        susDb = susTarget + (susTarget > susDb ? cSusUp : cSusDown) * (susDb - susTarget);
        const float bcGainDb = punchDb + susDb;

        const float g = dbToGain (cmpGrDb + bcGainDb + makeupDb);
        float y[2] = { wet[0] * g, wet[1] * g };

        // Peak Control (Sustain): Spitzen höchstens "erlaubter Scheitelfaktor" über dem RMS
        const float yLevel = juce::jmax (std::abs (y[0]), std::abs (y[1]));
        meanSquare = yLevel * yLevel + cMs * (meanSquare - yLevel * yLevel);
        follow (peakEnv, yLevel, cPeakAtt, cPeakRel);
        float need = 1.0f;
        if (s.compMode == bc2::compSustain && bcAmount > 0.001f)
        {
            const float crest = dbToGain (18.0f - 8.4f * bcAmount);   // Peak Control bis 60 % (Scheitelfaktor 9,6 dB)
            const float ceil = juce::jmax (1.0e-6f, std::sqrt (meanSquare) * crest);
            if (peakEnv > ceil)
                need = ceil / peakEnv;
            need = 1.0f + juce::jmin (1.0f, bcAmount * 20.0f) * (need - 1.0f);
        }
        follow (reduction, need, cRedRel, cRedAtt);

        for (int c = 0; c < 2; ++c)
            wet[c] += cOn * (y[c] * reduction - wet[c]);
        const float grShown = juce::jmax (0.0f, -(cmpGrDb + bcGainDb) - toDb (reduction)) * (cOn > 0.001f ? 1.0f : 0.0f);

        // Dry/Wet mit dem trockenen Signal zur selben Zeit (Vorausschau + Oversampling)
        const auto didx = (size_t) ((chunkStart + i - lookahead - osLatency) & inMask);
        const float inG = wGain[i];
        const float rawDry[2] = { inRing[0][didx], inRing[1][didx] };
        const float dry[2] = { rawDry[0] * inG, rawDry[1] * inG };
        const float dw = sDryWet.getNextValue(), delta = sDelta.getNextValue();
        float o[2];
        for (int c = 0; c < 2; ++c)
            o[c] = dry[c] + dw * (wet[c] - dry[c]);
        const float added = 0.5f * ((o[0] - dry[0]) + (o[1] - dry[1]));
        for (int c = 0; c < 2; ++c)
            o[c] -= delta * dry[c];

        // Ausgangs-EQ (Koeffizienten nur bei Änderung)
        const float eqS = sEqSub.getNextValue(), eqL = sEqLow.getNextValue(), eqH = sEqHigh.getNextValue();
        if ((i & 15) == 0)
        {
            if (std::abs (eqS - eqShown[0]) > 0.005f) { eqSub.lowShelf (60.0, 0.7071, eqS, sampleRate);  eqShown[0] = eqS; }
            if (std::abs (eqL - eqShown[1]) > 0.005f) { eqLow.peak (180.0, 0.9, eqL, sampleRate);        eqShown[1] = eqL; }
            if (std::abs (eqH - eqShown[2]) > 0.005f) { eqHigh.highShelf (3500.0, 0.7071, eqH, sampleRate); eqShown[2] = eqH; }
        }
        const bool eqActive = std::abs (eqShown[0]) > 0.005f || std::abs (eqShown[1]) > 0.005f || std::abs (eqShown[2]) > 0.005f;

        // Hochpass (24 dB/Okt.) und Mono-Bass (Linkwitz-Riley 4. Ordnung)
        const float hpOn = sHpOn.getNextValue(), hpHz = sHpHz.getNextValue();
        const float monoOn = sMonoOn.getNextValue(), monoHz = sMonoHz.getNextValue();
        if ((i & 7) == 0)
            for (int c = 0; c < 2; ++c)
            {
                hp1[c].set (hpHz, 0.5412, sampleRate);
                hp2[c].set (hpHz, 1.3066, sampleRate);
                monoLo1[c].set (monoHz, 0.7071, sampleRate); monoLo2[c].set (monoHz, 0.7071, sampleRate);
                monoHi1[c].set (monoHz, 0.7071, sampleRate); monoHi2[c].set (monoHz, 0.7071, sampleRate);
            }

        for (int c = 0; c < 2; ++c)
        {
            if (eqActive)
                o[c] = eqHigh.process (c, eqLow.process (c, eqSub.process (c, o[c])));
            if (hpOn > 0.0f)
                o[c] += hpOn * (hp2[c].highpass (hp1[c].highpass (o[c])) - o[c]);
        }
        if (monoOn > 0.0f)
        {
            float lo[2], hi[2];
            for (int c = 0; c < 2; ++c)
            {
                lo[c] = monoLo2[c].lowpass (monoLo1[c].lowpass (o[c]));
                hi[c] = monoHi2[c].highpass (monoHi1[c].highpass (o[c]));
            }
            const float m = 0.5f * (lo[0] + lo[1]);
            for (int c = 0; c < 2; ++c)
                o[c] += monoOn * (m + hi[c] - o[c]);
        }

        const float outG = sOutput.getNextValue();
        o[0] *= outG;
        o[1] *= outG;

        // Auto-Gain: Lautheit am Ausgang an den Eingang angleichen (RMS oder K-bewertet wie LUFS)
        const float agOn = sAgOn.getNextValue();
        if (agOn > 0.0f || s.autoGain != bc2::autoGainOff)
        {
            float a2 = 0.0f, b2 = 0.0f;
            for (int c = 0; c < 2; ++c)
            {
                float a = rawDry[c], b = o[c];
                if (lufs)
                {
                    a = kIn2.process (c, kIn1.process (c, a));
                    b = kOut2.process (c, kOut1.process (c, b));
                }
                a2 += a * a;
                b2 += b * b;
            }
            msIn = 0.5f * a2 + cAgMs * (msIn - 0.5f * a2);
            msOut = 0.5f * b2 + cAgMs * (msOut - 0.5f * b2);
            if (msIn > 1.0e-8f && msOut > 1.0e-10f)
            {
                const float target = juce::jlimit (-12.0f, 12.0f, 10.0f * std::log10 (msIn / msOut));
                agDb = target + cAgGain * (agDb - target);
            }
            const float ag = dbToGain (agDb * agOn);
            o[0] *= ag;
            o[1] *= ag;
        }

        // Brickwall-Limiter ohne Vorausschau: sofortige Absenkung, 60 ms Rückkehr, danach harte Grenze
        const float limOn = sLimOn.getNextValue(), ceiling = sCeiling.getNextValue();
        if (limOn > 0.0f)
        {
            const float pk = juce::jmax (std::abs (o[0]), std::abs (o[1]));
            const float needLim = pk > ceiling ? ceiling / pk : 1.0f;
            lim = needLim < lim ? needLim : needLim + cLimRel * (lim - needLim);
            const float gl = 1.0f + limOn * (lim - 1.0f);
            for (int c = 0; c < 2; ++c)
            {
                o[c] *= gl;
                if (limOn >= 1.0f)
                    o[c] = juce::jlimit (-ceiling, ceiling, o[c]);
            }
        }
        else
            lim = 1.0f;

        // Umschalten von Modus/Qualität: kurz ausblenden
        switchGain = changePending ? juce::jmax (0.0f, switchGain - switchStep) : juce::jmin (1.0f, switchGain + switchStep);
        for (int c = 0; c < numCh; ++c)
            data[c][i] = o[c] * switchGain;

        // Anzeige
        const float dryMono = 0.5f * (dry[0] + dry[1]);
        const int w = (int) ((chunkStart + i) & (ringSize - 1));
        ringDry[(size_t) w] = dryMono;
        ringAdd[(size_t) w] = added;
        frameAcc.level = juce::jmax (frameAcc.level, std::abs (dryMono));
        frameAcc.added = juce::jmax (frameAcc.added, std::abs (added));
        frameAcc.grDb = juce::jmax (frameAcc.grDb, grShown);
        if (++frameCounter >= frameLen)
        {
            frameCounter = 0;
            frameAcc.f0 = wF0[i];
            frameAcc.subHz = s.subOn && wF0[i] > 0.0f ? wSubHz[i] : 0.0f;
            frameAcc.voiced = voicedOut;
            const auto scope = fifo.write (1);
            if (scope.blockSize1 > 0)
                frames[(size_t) scope.startIndex1] = frameAcc;
            frameAcc = {};
        }
    }

    ringWrite.store ((int) (written & (ringSize - 1)), std::memory_order_release);
    lastF0.store (havePitch ? (float) bc2::noteToHz (note) : 0.0f);
}
