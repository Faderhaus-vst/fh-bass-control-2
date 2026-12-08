#include "PbPlugin.h"
#include "BassControl2Dsp.h"
#include "ProEditor.h"

using namespace juce;

/**
    FH Bass Control 2: Bass-Enhancer, der der Tonhöhe folgt (Sub-Schicht, Grundton-Boost, Resonanz, Sättigung,
    Kompression, Ausgang). Tonhöhe automatisch (Latenz 20 ms), per MIDI oder Zero Latency (Latenz 0);
    Qualität 2x/4x der Sättigung kommt mit wenigen Samples dazu. Die Latenz wird je Modus gemeldet.
*/
class BassControl2Processor : public pb::Processor,
                              private AudioProcessorValueTreeState::Listener
{
public:
    BassControl2Processor() : pb::Processor (createLayout())
    {
        params.addParameterListener ("pitchMode", this);
        params.addParameterListener ("satQuality", this);
    }

    ~BassControl2Processor() override
    {
        params.removeParameterListener ("pitchMode", this);
        params.removeParameterListener ("satQuality", this);
    }

    static StringArray noteChoices()
    {
        StringArray s;
        for (int n = 12; n <= 72; ++n)
            s.add (bc2::noteName (n));
        return s;
    }

    static pb::Layout createLayout()
    {
        pb::Layout layout;

        // Tonhöhe
        layout.add (pb::choiceParam ("pitchMode", "param.pitchMode", bc2::pitchModeNames(), bc2::pitchAuto));
        layout.add (pb::hzParam ("rangeLo", "param.rangeLo", 20.0f, 200.0f, 30.0f));
        layout.add (pb::hzParam ("rangeHi", "param.rangeHi", 80.0f, 1200.0f, 500.0f));
        layout.add (pb::percentParam ("confidence", "param.confidence", 0.5f));
        layout.add (pb::dbParam ("noiseGate", "param.noiseGate", -90.0f, -20.0f, -60.0f));
        layout.add (pb::floatParam ("transient", "param.transient", 0.0f, 100.0f, 0.0f, "ms", 20.0f, 0));
        layout.add (pb::choiceParam ("key", "param.key", bc2::keyNames(), 0));
        layout.add (pb::choiceParam ("scale", "param.scale", bc2::scaleNames(), 0));
        layout.add (pb::choiceParam ("fallback", "param.fallback", bc2::fallbackNames(), bc2::fallbackHold));
        layout.add (pb::choiceParam ("manualNote", "param.manualNote", noteChoices(), 33 - 12));
        layout.add (pb::msParam ("glide", "param.glide", 0.5f, 500.0f, 5.0f));
        layout.add (pb::boolParam ("octaveLock", "param.octaveLock", false));

        // Sub-Schicht
        layout.add (pb::boolParam ("subOn", "param.subOn", true));
        layout.add (std::make_unique<pb::Translated<AudioParameterFloat>> (
            ParameterID { "subOffset", 1 }, "param.subOffset", NormalisableRange<float> (-24.0f, 24.0f, 1.0f), -12.0f,
            AudioParameterFloatAttributes().withLabel ("unit.st").withStringFromValueFunction ([] (float v, int)
            {
                const int st = roundToInt (v);
                return (st > 0 ? "+" : "") + String (st) + " " + pb::tr ("unit.st");
            })));
        layout.add (pb::dbParam ("subLevel", "param.subLevel", -60.0f, 12.0f, -3.0f));
        layout.add (pb::floatParam ("subWidth", "param.subWidth", 1.0f, 6.0f, 2.0f, "unit.oct", 0.0f, 1));
        layout.add (pb::choiceParam ("subSlope", "param.subSlope", bc2::slopeNames(), bc2::slope48));
        layout.add (pb::dbParam ("gateThreshold", "param.gateThreshold", -80.0f, 0.0f, -60.0f));
        layout.add (pb::msParam ("gateAttack", "param.gateAttack", 0.1f, 100.0f, 3.0f));
        layout.add (pb::msParam ("gateRelease", "param.gateRelease", 5.0f, 2000.0f, 120.0f));
        layout.add (pb::choiceParam ("gateMode", "param.gateMode", bc2::gateModeNames(), bc2::gateNormal));

        // Grundton-Boost
        layout.add (pb::boolParam ("boostOn", "param.boostOn", false));
        layout.add (pb::dbParam ("boostGain", "param.boostGain", -18.0f, 18.0f, 4.0f));
        layout.add (pb::floatParam ("boostQ", "param.boostQ", 0.3f, 12.0f, 2.0f, {}, 2.0f, 2));

        // Resonanz
        layout.add (pb::boolParam ("resoOn", "param.resoOn", false));
        layout.add (pb::percentParam ("resoIntensity", "param.resoIntensity", 0.5f));
        layout.add (pb::choiceParam ("resoSlope", "param.resoSlope", bc2::resoSlopeNames(), 0));
        layout.add (pb::dbParam ("resoDrive", "param.resoDrive", 0.0f, 36.0f, 0.0f));
        layout.add (pb::percentParam ("resoMix", "param.resoMix", 0.3f));

        // Sättigung
        layout.add (pb::boolParam ("satOn", "param.satOn", false));
        layout.add (pb::choiceParam ("satMode", "param.satMode", bc2::satModeNames(), bc2::satTube));
        layout.add (pb::dbParam ("satDrive", "param.satDrive", 0.0f, 36.0f, 6.0f));
        layout.add (pb::floatParam ("satBias", "param.satBias", -100.0f, 100.0f, 0.0f, "%", 0.0f, 0));
        layout.add (pb::choiceParam ("satQuality", "param.satQuality", bc2::qualityNames(), bc2::quality2x));
        layout.add (pb::percentParam ("satEven", "param.satEven", 0.3f));
        layout.add (pb::percentParam ("satShape", "param.satShape", 0.3f));
        layout.add (pb::percentParam ("satNarrow", "param.satNarrow", 0.0f));
        layout.add (pb::choiceParam ("satTarget", "param.satTarget", bc2::satTargetNames(), bc2::targetBoth));

        // Kompression
        layout.add (pb::boolParam ("compOn", "param.compOn", false));
        layout.add (pb::choiceParam ("compMode", "param.compMode", bc2::compModeNames(), bc2::compGlue));
        layout.add (pb::dbParam ("compThreshold", "param.compThreshold", -60.0f, 0.0f, -18.0f));
        layout.add (pb::floatParam ("compRatio", "param.compRatio", 1.0f, 20.0f, 3.0f, ":1", 4.0f, 1));
        layout.add (pb::msParam ("compAttack", "param.compAttack", 0.1f, 200.0f, 10.0f));
        layout.add (pb::msParam ("compRelease", "param.compRelease", 10.0f, 2000.0f, 120.0f));
        layout.add (pb::boolParam ("compMakeup", "param.compMakeup", true));
        layout.add (pb::percentParam ("compMix", "param.compMix", 1.0f));

        // Ausgang
        layout.add (pb::dbParam ("inGain", "param.inGain", -24.0f, 24.0f, 0.0f));
        layout.add (pb::percentParam ("dryWet", "param.dryWet", 1.0f));
        layout.add (pb::dbParam ("eqSub", "param.eqSub", -12.0f, 12.0f, 0.0f));
        layout.add (pb::dbParam ("eqLow", "param.eqLow", -12.0f, 12.0f, 0.0f));
        layout.add (pb::dbParam ("eqHigh", "param.eqHigh", -12.0f, 12.0f, 0.0f));
        layout.add (pb::dbParam ("outGain", "param.outGain", -24.0f, 24.0f, 0.0f));
        layout.add (pb::boolParam ("hpOn", "param.hpOn", false));
        layout.add (pb::hzParam ("hpFreq", "param.hpFreq", 10.0f, 300.0f, 25.0f));
        layout.add (pb::boolParam ("monoOn", "param.monoOn", false));
        layout.add (pb::hzParam ("monoFreq", "param.monoFreq", 20.0f, 400.0f, 120.0f));
        layout.add (pb::boolParam ("limiter", "param.limiter", false));
        layout.add (pb::dbParam ("ceiling", "param.ceiling", -12.0f, 0.0f, -0.3f));
        layout.add (pb::choiceParam ("autoGain", "param.autoGain", bc2::autoGainNames(), bc2::autoGainOff));
        layout.add (pb::boolParam ("delta", "param.delta", false));
        return layout;
    }

    // Alle Bauteile setzt der eigene Editor (Source/ProEditor.h, FH Profi-Linie)
    StringArray getEditorParameters() const override { return {}; }

    // Ausgeschaltete Module sind im Editor gesperrt (grau, nicht bedienbar); der Schalter im Modulkopf bleibt
    // bedienbar, Automation der Parameter bleibt unverändert.
    bool isControlActive (const String& id) const override
    {
        static const std::pair<const char*, StringArray> modules[] = {
            { "subOn",   { "subOffset", "subLevel", "subWidth", "subSlope", "gateThreshold", "gateMode", "gateAttack", "gateRelease" } },
            { "boostOn", { "boostGain", "boostQ" } },
            { "resoOn",  { "resoIntensity", "resoSlope", "resoDrive", "resoMix" } },
            { "satOn",   { "satMode", "satDrive", "satBias", "satQuality", "satEven", "satShape", "satNarrow", "satTarget" } },
            { "compOn",  { "compMode", "compThreshold", "compRatio", "compAttack", "compRelease", "compMakeup", "compMix" } } };
        for (auto& [power, ids] : modules)
            if (ids.contains (id))
                return param (power) > 0.5f;
        return true;
    }

    AudioProcessorEditor* createEditor() override
    {
        // Prüfbilder: PB_BC2_SET="satOn=1,compOn=1" setzt Parameter (Rohwerte) vor dem Editor-Bild
        for (auto& item : StringArray::fromTokens (SystemStats::getEnvironmentVariable ("PB_BC2_SET", {}), ",;", {}))
            if (auto* p = params.getParameter (item.upToFirstOccurrenceOf ("=", false, false).trim()))
                p->setValueNotifyingHost (p->convertTo0to1 (item.fromFirstOccurrenceOf ("=", false, false).getFloatValue()));

        // Editor-Bild ohne Host (PB_DEMO): echter DSP-Lauf mit einer Basslinie (Sprünge und ein Glide)
        if (SystemStats::getEnvironmentVariable ("PB_DEMO", {}).isNotEmpty() && demo == nullptr)
            runDemo();
        return new bc2ui::Editor (*this, dsp, demo.get());
    }
    Colour getPluginColour() const override { return Colour (0xffffa235); }   // Amber (FH Bass Control 2)

    bool acceptsMidi() const override { return true; }

    // Werks-Presets: nur Abweichungen vom Standard (Anzeige-Einheiten: % / dB / Hz / ms, Auswahl = Index, Schalter 0/1).
    // Standard: Automatisch, Sub an (-12, -3 dB, 2 Okt., 48 dB), alle anderen Module aus.
    // Indizes: satMode 0 Röhre 1 Band 2 Diode 3 Vintage 4 Kristall; satTarget 0 trocken 1 Sub 2 beides;
    // compMode 0 Glue 1 Punch 2 Sustain 3 Eigen; gateMode 1 perkussiv; pitchMode 1 MIDI 2 Zero Latency; autoGain 2 LUFS.
    std::vector<pb::Preset> getFactoryPresets() const override
    {
        return {
            { "cat.808", "preset.808Weight",     { { "subLevel", -6 }, { "boostOn", 1 }, { "boostGain", 4 }, { "satOn", 1 }, { "satMode", 1 },
                                                   { "satDrive", 6 }, { "compOn", 1 }, { "compMode", 2 }, { "compRatio", 3 } } },
            { "cat.808", "preset.808Grit",       { { "subLevel", -10 }, { "satOn", 1 }, { "satMode", 2 }, { "satDrive", 14 }, { "satEven", 50 },
                                                   { "satNarrow", 60 }, { "satTarget", 0 }, { "compOn", 1 }, { "compMode", 1 }, { "compRatio", 4 } } },
            { "cat.808", "preset.808Glide",      { { "subOffset", 0 }, { "subLevel", -4 }, { "glide", 25 }, { "octaveLock", 1 }, { "boostOn", 1 },
                                                   { "boostGain", 3 }, { "boostQ", 1.5f } } },
            { "cat.808", "preset.808Clean",      { { "subLevel", -8 }, { "subSlope", 3 }, { "subWidth", 1.5f }, { "hpOn", 1 }, { "hpFreq", 22 },
                                                   { "limiter", 1 }, { "ceiling", -1 } } },

            { "cat.eBass", "preset.bassOctave",  { { "subLevel", -6 }, { "gateThreshold", -45 }, { "gateAttack", 5 }, { "boostOn", 1 },
                                                   { "boostGain", 3 }, { "boostQ", 1.5f }, { "compOn", 1 }, { "compThreshold", -20 } } },
            { "cat.eBass", "preset.bassGrowl",   { { "subOn", 0 }, { "satOn", 1 }, { "satDrive", 10 }, { "satEven", 40 }, { "satTarget", 0 },
                                                   { "boostOn", 1 }, { "boostGain", 5 }, { "boostQ", 3 }, { "compOn", 1 } } },
            { "cat.eBass", "preset.bassRound",   { { "subLevel", -9 }, { "resoOn", 1 }, { "resoIntensity", 40 }, { "resoMix", 25 }, { "compOn", 1 },
                                                   { "compMode", 2 }, { "compRatio", 2.5f } } },

            { "cat.synthBass", "preset.synthSub",     { { "subLevel", -4 }, { "subWidth", 1.5f }, { "subSlope", 2 }, { "monoOn", 1 } } },
            { "cat.synthBass", "preset.synthReese",   { { "subLevel", -8 }, { "boostOn", 1 }, { "boostGain", 3 }, { "compOn", 1 }, { "compThreshold", -16 },
                                                        { "monoOn", 1 }, { "monoFreq", 150 }, { "hpOn", 1 } } },
            { "cat.synthBass", "preset.synthTwoDown", { { "subOffset", -24 }, { "subLevel", -6 }, { "subSlope", 3 }, { "rangeLo", 40 } } },

            { "cat.kick", "preset.kickTail",     { { "subOffset", 0 }, { "subLevel", 0 }, { "gateMode", 1 }, { "gateRelease", 300 }, { "transient", 15 },
                                                   { "boostOn", 1 }, { "boostGain", 6 } } },
            { "cat.kick", "preset.kickPunch",    { { "subOffset", 0 }, { "subLevel", -6 }, { "gateMode", 1 }, { "gateRelease", 150 }, { "transient", 10 },
                                                   { "boostOn", 1 }, { "boostGain", 4 }, { "compOn", 1 }, { "compMode", 1 }, { "compRatio", 6 } } },
            { "cat.kick", "preset.kickBoom",     { { "subOffset", -12 }, { "subLevel", -6 }, { "gateMode", 1 }, { "gateRelease", 500 }, { "transient", 15 },
                                                   { "resoOn", 1 }, { "resoIntensity", 70 }, { "resoMix", 40 }, { "resoDrive", 6 } } },

            { "Gesang", "preset.vocalOctave",    { { "subLevel", -14 }, { "subWidth", 1.5f }, { "rangeLo", 70 }, { "rangeHi", 900 }, { "confidence", 70 },
                                                   { "gateThreshold", -40 }, { "gateAttack", 10 }, { "gateRelease", 200 }, { "glide", 20 } } },
            { "Gesang", "preset.vocalBody",      { { "subOn", 0 }, { "rangeLo", 70 }, { "rangeHi", 900 }, { "boostOn", 1 }, { "boostGain", 4 },
                                                   { "boostQ", 1.2f }, { "satOn", 1 }, { "satDrive", 4 }, { "satEven", 50 }, { "satTarget", 0 } } },
            { "Gesang", "preset.vocalFifth",     { { "subOffset", -7 }, { "subLevel", -16 }, { "rangeLo", 70 }, { "rangeHi", 900 }, { "scale", 1 },
                                                   { "gateThreshold", -40 }, { "glide", 15 } } },

            { "cat.bus", "preset.busMidi",       { { "pitchMode", 1 }, { "subLevel", -6 }, { "monoOn", 1 }, { "monoFreq", 100 }, { "limiter", 1 } } },
            { "cat.bus", "preset.busGlue",       { { "subOn", 0 }, { "boostOn", 1 }, { "boostGain", 2 }, { "boostQ", 1 }, { "compOn", 1 },
                                                   { "compThreshold", -20 }, { "compRatio", 2 }, { "compMix", 60 }, { "monoOn", 1 }, { "autoGain", 2 } } },
            { "cat.bus", "preset.busZero",       { { "pitchMode", 2 }, { "subLevel", -8 }, { "monoOn", 1 } } },

            { "Kreativ", "preset.crystalUp",     { { "subOffset", 12 }, { "subLevel", -10 }, { "subWidth", 3 }, { "satOn", 1 }, { "satMode", 4 },
                                                   { "satDrive", 12 }, { "satShape", 60 }, { "satTarget", 1 } } },
            { "Kreativ", "preset.resoWobble",    { { "subOn", 0 }, { "resoOn", 1 }, { "resoIntensity", 100 }, { "resoSlope", 1 }, { "resoDrive", 6 },
                                                   { "resoMix", 40 }, { "glide", 60 }, { "outGain", -3 } } },
            { "Kreativ", "preset.foldedDepth",   { { "subOffset", -24 }, { "subLevel", -4 }, { "satOn", 1 }, { "satMode", 4 }, { "satDrive", 9 },
                                                   { "satTarget", 1 }, { "subWidth", 4 }, { "subSlope", 0 } } },
        };
    }

    void processBlock (AudioBuffer<float>& buffer, MidiBuffer& midi) override
    {
        midiIn = &midi;
        pb::Processor::processBlock (buffer, midi);
        midiIn = nullptr;
        midi.clear();   // Effekt: keine Noten weitergeben
    }
    using pb::Processor::processBlock;

    void prepareDsp (double newSampleRate, int maxBlockSize, int numChannels) override
    {
        dsp.prepare (newSampleRate, maxBlockSize, numChannels);
        setDspLatency (dsp.latencyFor ((int) param ("pitchMode"), (int) param ("satQuality")));
    }

    void resetDsp() override { dsp.reset(); }

    void processDsp (AudioBuffer<float>& buffer) override
    {
        const auto s = settings();
        // Ziel-Latenz sofort melden: der DSP blendet beim Wechsel 5 ms aus und schaltet dann um
        setDspLatency (dsp.latencyFor (s.pitchMode, s.satQuality));
        dsp.process (buffer, s, midiIn);
    }

private:
    void runDemo()
    {
        demo = std::make_unique<BassControl2Dsp>();
        constexpr double sr = 48000.0;
        demo->prepare (sr, 512, 2);
        auto s = settings();
        AudioBuffer<float> b (2, 480);
        double ph = 0.0;
        const int total = (int) (sr * 4.0);
        for (int pos = 0; pos < total; pos += b.getNumSamples())
        {
            for (int i = 0; i < b.getNumSamples(); ++i)
            {
                const double t = (pos + i) / sr, beat = std::fmod (t, 0.5);
                static constexpr double line[] = { 41.2, 41.2, 55.0, 49.0, 41.2, 61.7, 55.0, 55.0 };
                double hz = line[(int) (t / 0.5) % 8];
                if (t > 2.5 && t < 3.0)
                    hz = 55.0 * std::pow (2.0, (t - 2.5) / 0.5 * 7.0 / 12.0);   // Glide
                ph += MathConstants<double>::twoPi * hz / sr;
                const double envl = 0.7 * std::exp (-beat / 0.35) + 0.08;
                const double x = envl * (std::sin (ph) + 0.35 * std::sin (2.0 * ph) + 0.15 * std::sin (3.0 * ph));
                b.setSample (0, i, (float) x);
                b.setSample (1, i, (float) x);
            }
            demo->process (b, s);
        }
    }

    // Modus/Qualität im Editor oder per Preset geändert: Latenz gleich an den Host (auch ohne laufendes Audio)
    void parameterChanged (const String&, float) override
    {
        if (auto* mm = MessageManager::getInstanceWithoutCreating(); mm != nullptr && mm->isThisTheMessageThread())
            setLatencySamples (dsp.latencyFor ((int) param ("pitchMode"), (int) param ("satQuality")));
    }

    BassControl2Dsp::Settings settings() const
    {
        BassControl2Dsp::Settings s;
        s.pitchMode = (int) param ("pitchMode");
        s.rangeLoHz = param ("rangeLo");
        s.rangeHiHz = param ("rangeHi");
        s.confidence = param ("confidence");
        s.noiseGateDb = param ("noiseGate");
        s.transientMs = param ("transient");
        s.key = (int) param ("key");
        s.scale = (int) param ("scale");
        s.fallback = (int) param ("fallback");
        s.manualNote = 12.0f + param ("manualNote");
        s.glideMs = param ("glide");
        s.octaveLock = param ("octaveLock") > 0.5f;

        s.subOn = param ("subOn") > 0.5f;
        s.subOffset = (float) roundToInt (param ("subOffset"));
        s.subLevelDb = param ("subLevel");
        s.subWidthOct = param ("subWidth");
        s.subSlope = (int) param ("subSlope");
        s.gateDb = param ("gateThreshold");
        s.gateAttackMs = param ("gateAttack");
        s.gateReleaseMs = param ("gateRelease");
        s.gateMode = (int) param ("gateMode");

        s.boostOn = param ("boostOn") > 0.5f;
        s.boostDb = param ("boostGain");
        s.boostQ = param ("boostQ");

        s.resoOn = param ("resoOn") > 0.5f;
        s.resoIntensity = param ("resoIntensity");
        s.resoSlope = (int) param ("resoSlope");
        s.resoDriveDb = param ("resoDrive");
        s.resoMix = param ("resoMix");

        s.satOn = param ("satOn") > 0.5f;
        s.satMode = (int) param ("satMode");
        s.satDriveDb = param ("satDrive");
        s.satBias = param ("satBias") / 100.0f;
        s.satQuality = (int) param ("satQuality");
        s.satEven = param ("satEven");
        s.satShape = param ("satShape");
        s.satNarrow = param ("satNarrow");
        s.satTarget = (int) param ("satTarget");

        s.compOn = param ("compOn") > 0.5f;
        s.compMode = (int) param ("compMode");
        s.compThresholdDb = param ("compThreshold");
        s.compRatio = param ("compRatio");
        s.compAttackMs = param ("compAttack");
        s.compReleaseMs = param ("compRelease");
        s.compAutoMakeup = param ("compMakeup") > 0.5f;
        s.compMix = param ("compMix");

        s.inputDb = param ("inGain");
        s.dryWet = param ("dryWet");
        s.eqSubDb = param ("eqSub");
        s.eqLowDb = param ("eqLow");
        s.eqHighDb = param ("eqHigh");
        s.outputDb = param ("outGain");
        s.hpOn = param ("hpOn") > 0.5f;
        s.hpHz = param ("hpFreq");
        s.monoOn = param ("monoOn") > 0.5f;
        s.monoHz = param ("monoFreq");
        s.limiterOn = param ("limiter") > 0.5f;
        s.ceilingDb = param ("ceiling");
        s.autoGain = (int) param ("autoGain");
        s.delta = param ("delta") > 0.5f;
        return s;
    }

    BassControl2Dsp dsp;
    std::unique_ptr<BassControl2Dsp> demo;   // nur für das Editor-Bild (PB_DEMO)
    const MidiBuffer* midiIn = nullptr;
};

AudioProcessor* JUCE_CALLTYPE createPluginFilter() { return new BassControl2Processor(); }
