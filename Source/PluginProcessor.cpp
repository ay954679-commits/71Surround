#include "PluginProcessor.h"
#include "PluginEditor.h"

#include <algorithm>
#include <cmath>
#include <memory>

namespace
{
struct ChannelParamSpec
{
    const char* id;
    const char* name;
};

constexpr std::array<ChannelParamSpec, Surround71GainAudioProcessor::kNumOutputChannels> kChannelSpecs {{
    { "gainL",   "Gain L" },
    { "gainR",   "Gain R" },
    { "gainC",   "Gain C" },
    { "gainLFE", "Gain LFE" },
    { "gainLs",  "Gain Ls" },
    { "gainRs",  "Gain Rs" },
    { "gainLrs", "Gain Lrs" },
    { "gainRrs", "Gain Rrs" }
}};

struct SpeakerNode
{
    int slotIndex;
    float angleDeg;
};

constexpr float kMinGainDb = -60.0f;
constexpr float kMaxGainDb = 6.0f;
constexpr double kSmoothingSeconds = 0.02;

float wrapAngle180 (float deg) noexcept
{
    float a = std::fmod (deg + 180.0f, 360.0f);
    if (a < 0.0f)
        a += 360.0f;
    return a - 180.0f;
}

template <size_t N>
void panOnSortedRing (const std::array<SpeakerNode, N>& ring,
                      float angleDeg,
                      std::array<float, Surround71GainAudioProcessor::kNumOutputChannels>& outGains) noexcept
{
    outGains.fill (0.0f);
    const float theta = wrapAngle180 (angleDeg);

    // Find bracketing speakers on sorted ring (-180..+180]
    size_t idxA = N - 1;
    size_t idxB = 0;
    bool wrapped = true;

    for (size_t i = 0; i + 1 < N; ++i)
    {
        if (theta >= ring[i].angleDeg && theta <= ring[i + 1].angleDeg)
        {
            idxA = i;
            idxB = i + 1;
            wrapped = false;
            break;
        }
    }

    float t = 0.0f;
    if (! wrapped)
    {
        const float span = juce::jmax (1.0e-4f, ring[idxB].angleDeg - ring[idxA].angleDeg);
        t = (theta - ring[idxA].angleDeg) / span;
    }
    else
    {
        const float startDeg = ring[idxA].angleDeg;
        const float endDeg = ring[idxB].angleDeg + 360.0f;
        const float shiftedTheta = (theta < startDeg) ? (theta + 360.0f) : theta;
        const float span = juce::jmax (1.0e-4f, endDeg - startDeg);
        t = juce::jlimit (0.0f, 1.0f, (shiftedTheta - startDeg) / span);
    }

    const float rad = t * juce::MathConstants<float>::halfPi;
    outGains[static_cast<size_t> (ring[idxA].slotIndex)] = std::cos (rad);
    outGains[static_cast<size_t> (ring[idxB].slotIndex)] = std::sin (rad);
}
} // namespace

Surround71GainAudioProcessor::Surround71GainAudioProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput  ("Input",       juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Out 1 (L)",   juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 2 (R)",   juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 3 (C)",   juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 4 (LFE)", juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 5 (Ls)",  juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 6 (Rs)",  juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 7 (Lrs)", juce::AudioChannelSet::mono(), true)
                          .withOutput ("Out 8 (Rrs)", juce::AudioChannelSet::mono(), true)),
      apvts (*this, nullptr, juce::Identifier ("Parameters"), createParameterLayout())
{
    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        rawChannelGainParams[i] = apvts.getRawParameterValue (kChannelSpecs[i].id);
        jassert (rawChannelGainParams[i] != nullptr);
    }

    rawAzimuth         = apvts.getRawParameterValue ("azimuth");
    rawElevation       = apvts.getRawParameterValue ("elevation");
    rawDistance        = apvts.getRawParameterValue ("distance");
    rawStereoWidth     = apvts.getRawParameterValue ("stereoWidth");
    rawMasterGain      = apvts.getRawParameterValue ("masterGain");
    rawOutputFormat    = apvts.getRawParameterValue ("outputFormat");
    rawUpliftOn        = apvts.getRawParameterValue ("upliftOn");
    rawUpliftAmount    = apvts.getRawParameterValue ("upliftAmount");
    rawReverbOn        = apvts.getRawParameterValue ("reverbOn");
    rawReverbPreset    = apvts.getRawParameterValue ("reverbPreset");
    rawReverbSize      = apvts.getRawParameterValue ("reverbSize");
    rawReverbHighPass  = apvts.getRawParameterValue ("reverbHighPass");
    rawReverbLowPass   = apvts.getRawParameterValue ("reverbLowPass");
    rawReverbGain      = apvts.getRawParameterValue ("reverbGain");
    rawReflectionsOn   = apvts.getRawParameterValue ("reflectionsOn");
    rawReflectionsGain = apvts.getRawParameterValue ("reflectionsGain");
    rawBypass          = apvts.getRawParameterValue ("bypass");
}

juce::AudioProcessorValueTreeState::ParameterLayout Surround71GainAudioProcessor::createParameterLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    const auto dbAttrs = juce::AudioParameterFloatAttributes()
        .withLabel ("dB")
        .withStringFromValueFunction ([] (float v, int) { return juce::String (v, 2); })
        .withValueFromStringFunction ([] (const juce::String& t) { return juce::jlimit (kMinGainDb, kMaxGainDb, t.getFloatValue()); });

    for (const auto& spec : kChannelSpecs)
    {
        layout.add (std::make_unique<juce::AudioParameterFloat> (
            juce::ParameterID { spec.id, 1 },
            spec.name,
            juce::NormalisableRange<float> (kMinGainDb, kMaxGainDb, 0.01f),
            0.0f,
            dbAttrs));
    }

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "azimuth", 1 },
        "Azimuth",
        juce::NormalisableRange<float> (-180.0f, 180.0f, 0.1f),
        0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("deg")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "elevation", 1 },
        "Elevation",
        juce::NormalisableRange<float> (-90.0f, 90.0f, 0.1f),
        0.0f,
        juce::AudioParameterFloatAttributes().withLabel ("deg")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "distance", 1 },
        "Distance",
        juce::NormalisableRange<float> (0.5f, 12.0f, 0.01f, 0.65f),
        3.0f,
        juce::AudioParameterFloatAttributes().withLabel ("m")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "stereoWidth", 1 },
        "Stereo Width",
        juce::NormalisableRange<float> (0.0f, 180.0f, 0.1f),
        60.0f,
        juce::AudioParameterFloatAttributes().withLabel ("deg")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "masterGain", 1 },
        "Master Gain",
        juce::NormalisableRange<float> (kMinGainDb, kMaxGainDb, 0.01f),
        0.0f,
        dbAttrs));

    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "outputFormat", 1 },
        "Output Format",
        juce::StringArray { "Mono", "2.0 Stereo", "4.0", "5.1", "7.1", "7.1 SDDS" },
        4));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "upliftOn", 1 },
        "Uplift Engine",
        true));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "upliftAmount", 1 },
        "Uplift Amount",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.1f),
        35.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "reverbOn", 1 },
        "Reverb",
        true));

    layout.add (std::make_unique<juce::AudioParameterChoice> (
        juce::ParameterID { "reverbPreset", 1 },
        "Virtual Acoustics",
        juce::StringArray { "Medium Recording Hall", "Small Studio Room", "Concert Hall", "Scoring Stage", "Ambient Chamber" },
        0));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "reverbSize", 1 },
        "Reverb Size",
        juce::NormalisableRange<float> (10.0f, 100.0f, 0.1f),
        75.0f,
        juce::AudioParameterFloatAttributes().withLabel ("%")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "reverbHighPass", 1 },
        "Reverb High Pass",
        juce::NormalisableRange<float> (20.0f, 1000.0f, 1.0f, 0.4f),
        80.0f,
        juce::AudioParameterFloatAttributes().withLabel ("Hz")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "reverbLowPass", 1 },
        "Reverb Low Pass",
        juce::NormalisableRange<float> (1000.0f, 20000.0f, 1.0f, 0.4f),
        12000.0f,
        juce::AudioParameterFloatAttributes().withLabel ("Hz")));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "reverbGain", 1 },
        "Reverb Gain",
        juce::NormalisableRange<float> (kMinGainDb, kMaxGainDb, 0.01f),
        -12.0f,
        dbAttrs));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "reflectionsOn", 1 },
        "Reflections",
        true));

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { "reflectionsGain", 1 },
        "Reflections Gain",
        juce::NormalisableRange<float> (kMinGainDb, kMaxGainDb, 0.01f),
        -14.0f,
        dbAttrs));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { "bypass", 1 },
        "Bypass",
        false));

    return layout;
}

float Surround71GainAudioProcessor::dbToLinearGain (float gainDb) noexcept
{
    return juce::Decibels::decibelsToGain (gainDb, kMinGainDb);
}

float Surround71GainAudioProcessor::getChannelPeak (int channel) const noexcept
{
    if (channel < 0 || channel >= kNumOutputChannels)
        return 0.0f;
    return channelPeaks[static_cast<size_t> (channel)].load (std::memory_order_relaxed);
}

bool Surround71GainAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    if (layouts.inputBuses.isEmpty() || layouts.outputBuses.size() != kNumOutputChannels)
        return false;

    const auto& mainIn = layouts.getMainInputChannelSet();
    if (mainIn != juce::AudioChannelSet::stereo() && mainIn != juce::AudioChannelSet::mono())
        return false;

    // Allow 8 discrete mono output buses (FL Studio multi-out), or bus 0 stereo fallback
    if (layouts.outputBuses[0] == juce::AudioChannelSet::stereo())
    {
        for (int i = 1; i < kNumOutputChannels; ++i)
            if (layouts.outputBuses[i] != juce::AudioChannelSet::disabled())
                return false;
        return true;
    }

    if (layouts.outputBuses[0] != juce::AudioChannelSet::mono())
        return false;

    for (int i = 1; i < kNumOutputChannels; ++i)
    {
        const auto& outSet = layouts.outputBuses[i];
        if (outSet != juce::AudioChannelSet::mono() && outSet != juce::AudioChannelSet::disabled())
            return false;
    }

    return true;
}

void Surround71GainAudioProcessor::computeRingPanGains (int formatIndex,
                                                        float angleDeg,
                                                        std::array<float, kNumOutputChannels>& outGains) noexcept
{
    outGains.fill (0.0f);

    switch (formatIndex)
    {
        case 0: // Mono
            outGains[0] = 1.0f;
            break;

        case 1: // 2.0 Stereo (constant-power lateral cosine/sine)
        {
            const float rad = wrapAngle180 (angleDeg) * juce::MathConstants<float>::pi / 180.0f;
            const float x = juce::jlimit (-1.0f, 1.0f, std::sin (rad));
            const float panAngle = (x + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);
            outGains[0] = std::cos (panAngle);
            outGains[1] = std::sin (panAngle);
            break;
        }

        case 2: // 4.0 Quad: Out 1=L, Out 2=R, Out 3=Ls, Out 4=Rs
        {
            static constexpr std::array<SpeakerNode, 4> kQuadRing {{
                { 2, -135.0f }, { 0, -45.0f }, { 1, 45.0f }, { 3, 135.0f }
            }};
            panOnSortedRing (kQuadRing, angleDeg, outGains);
            break;
        }

        case 3: // 5.1: L, R, C, (LFE=3), Ls(4), Rs(5)
        {
            static constexpr std::array<SpeakerNode, 5> k51Ring {{
                { 4, -110.0f }, { 0, -30.0f }, { 2, 0.0f }, { 1, 30.0f }, { 5, 110.0f }
            }};
            panOnSortedRing (k51Ring, angleDeg, outGains);
            break;
        }

        case 5: // 7.1 SDDS: L(0), Lc(6), C(2), Rc(7), R(1), Rs(5), Ls(4), (LFE=3)
        {
            static constexpr std::array<SpeakerNode, 7> kSddsRing {{
                { 4, -110.0f }, { 0, -45.0f }, { 6, -22.5f }, { 2, 0.0f }, { 7, 22.5f }, { 1, 45.0f }, { 5, 110.0f }
            }};
            panOnSortedRing (kSddsRing, angleDeg, outGains);
            break;
        }

        case 4: // 7.1 Standard: L(0), R(1), C(2), (LFE=3), Ls(4), Rs(5), Lrs(6), Rrs(7)
        default:
        {
            static constexpr std::array<SpeakerNode, 7> k71Ring {{
                { 6, -150.0f }, { 4, -90.0f }, { 0, -30.0f }, { 2, 0.0f }, { 1, 30.0f }, { 5, 90.0f }, { 7, 150.0f }
            }};
            panOnSortedRing (k71Ring, angleDeg, outGains);
            break;
        }
    }
}

void Surround71GainAudioProcessor::updateUpliftFilters (float upliftNorm, float elevationDeg)
{
    if (std::abs (upliftNorm - lastUpliftAmount) < 0.001f && std::abs (elevationDeg - lastElevationDeg) < 0.1f)
        return;

    lastUpliftAmount = upliftNorm;
    lastElevationDeg = elevationDeg;

    const float elevLift = juce::jlimit (0.0f, 1.0f, (elevationDeg + 15.0f) / 105.0f);
    const float lowCarveDb  = -1.8f * upliftNorm;
    const float pinnaDb     = (1.8f + 1.4f * elevLift) * upliftNorm;
    const float airShelfDb  = (3.2f + 1.8f * elevLift) * upliftNorm;

    for (size_t ch = 0; ch < 2; ++ch)
    {
        upliftLowMidCarve[ch].setPeak (currentSampleRate, 240.0f, 1.1f, lowCarveDb);
        upliftPinnaLift[ch].setPeak (currentSampleRate, 6800.0f, 1.4f, pinnaDb);
        upliftAirShelf[ch].setHighShelf (currentSampleRate, 9200.0f, 0.707f, airShelfDb);
    }
}

void Surround71GainAudioProcessor::updateReverbAndReflectionFilters (int presetIndex, float sizeNorm, float hpHz, float lpHz)
{
    if (presetIndex == lastReverbPreset && std::abs (sizeNorm - lastReverbSize) < 0.001f
        && std::abs (hpHz - lastReverbHP) < 0.5f && std::abs (lpHz - lastReverbLP) < 0.5f)
        return;

    lastReverbPreset = presetIndex;
    lastReverbSize   = sizeNorm;
    lastReverbHP     = hpHz;
    lastReverbLP     = lpHz;

    // Base prime delay times in ms
    static constexpr std::array<float, kFdnSize> kBaseDelayMs {{
        29.3f, 34.7f, 41.9f, 47.3f, 53.9f, 61.7f, 67.3f, 73.9f
    }};
    static constexpr std::array<float, kNumOutputChannels> kBaseErMs {{
        7.3f, 10.1f, 13.7f, 17.9f, 21.3f, 24.7f, 28.9f, 33.1f
    }};

    float presetSizeMul = 1.0f;
    float presetRt60Sec = 1.65f;
    float dampCutoffScale = 1.0f;

    switch (presetIndex)
    {
        case 1: // Small Studio Room
            presetSizeMul = 0.55f;
            presetRt60Sec = 0.65f;
            dampCutoffScale = 1.15f;
            break;
        case 2: // Concert Hall
            presetSizeMul = 1.35f;
            presetRt60Sec = 2.6f;
            dampCutoffScale = 0.9f;
            break;
        case 3: // Scoring Stage
            presetSizeMul = 1.15f;
            presetRt60Sec = 1.95f;
            dampCutoffScale = 1.0f;
            break;
        case 4: // Ambient Chamber
            presetSizeMul = 1.55f;
            presetRt60Sec = 3.6f;
            dampCutoffScale = 0.85f;
            break;
        case 0: // Medium Recording Hall
        default:
            presetSizeMul = 1.0f;
            presetRt60Sec = 1.55f;
            dampCutoffScale = 1.0f;
            break;
    }

    const float sizeScale = (0.45f + 0.85f * sizeNorm) * presetSizeMul;
    const float rt60 = juce::jmax (0.25f, presetRt60Sec * (0.4f + 0.9f * sizeNorm));

    double avgDelaySec = 0.0;
    for (size_t i = 0; i < kFdnSize; ++i)
    {
        const int maxSamples = static_cast<int> (fdnDelayLines[i].size()) - 2;
        const int samples = juce::jlimit (32, maxSamples,
            static_cast<int> (std::round (kBaseDelayMs[i] * sizeScale * 0.001f * static_cast<float> (currentSampleRate))));
        fdnDelaySamples[i] = samples;
        avgDelaySec += static_cast<double> (samples) / currentSampleRate;

        fdnDampLP[i].setLowPass (currentSampleRate, lpHz * dampCutoffScale);
        fdnDampHP[i].setLowPass (currentSampleRate, hpHz);
        fdnOutHP[i].setLowPass (currentSampleRate, hpHz);
        fdnOutLP[i].setLowPass (currentSampleRate, lpHz);
    }

    avgDelaySec /= static_cast<double> (kFdnSize);
    // RT60 feedback gain for Hadamard matrix (which preserves L2 norm when multiplied by 1/sqrt(8))
    const double fb = std::pow (10.0, (-3.0 * avgDelaySec) / static_cast<double> (rt60));
    fdnFeedback = static_cast<float> (juce::jlimit (0.15, 0.96, fb));

    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        const int maxSamples = static_cast<int> (erDelayLines[i].size()) - 2;
        erDelaySamples[i] = juce::jlimit (16, maxSamples,
            static_cast<int> (std::round (kBaseErMs[i] * (0.5f + 0.7f * sizeNorm) * 0.001f * static_cast<float> (currentSampleRate))));
        erLowPass[i].setLowPass (currentSampleRate, juce::jlimit (2000.0f, 16000.0f, lpHz * 0.85f));
    }
}

void Surround71GainAudioProcessor::prepareToPlay (double sampleRate, int samplesPerBlock)
{
    currentSampleRate = sampleRate;

    inputScratchBuffer.setSize (2, juce::jmax (1, samplesPerBlock), false, true, true);
    wetMixBuffer.setSize (kNumOutputChannels, juce::jmax (1, samplesPerBlock), false, true, true);

    const int maxFdnSamples = static_cast<int> (std::ceil (0.25 * sampleRate)) + 16;
    for (size_t i = 0; i < kFdnSize; ++i)
    {
        fdnDelayLines[i].assign (static_cast<size_t> (maxFdnSamples), 0.0f);
        fdnWritePos[i] = 0;
        fdnDampLP[i].reset();
        fdnDampHP[i].reset();
        fdnOutHP[i].reset();
        fdnOutLP[i].reset();
    }

    const int maxErSamples = static_cast<int> (std::ceil (0.08 * sampleRate)) + 16;
    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        erDelayLines[i].assign (static_cast<size_t> (maxErSamples), 0.0f);
        erWritePos[i] = 0;
        erLowPass[i].reset();
        channelPeaks[i].store (0.0f, std::memory_order_relaxed);
    }

    for (size_t ch = 0; ch < 2; ++ch)
    {
        upliftLowMidCarve[ch].reset();
        upliftPinnaLift[ch].reset();
        upliftAirShelf[ch].reset();
        upliftExciterHP[ch].setLowPass (sampleRate, 3500.0f);
        upliftExciterHP[ch].reset();
        upliftSideHP[ch].setLowPass (sampleRate, 280.0f);
        upliftSideHP[ch].reset();
        distanceAirLP[ch].setLowPass (sampleRate, 18000.0f);
        distanceAirLP[ch].reset();
    }

    lastUpliftAmount = -1.0f;
    lastElevationDeg = -999.0f;
    lastReverbPreset = -1;

    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        channelGainSmoothers[i].reset (sampleRate, kSmoothingSeconds);
        channelGainSmoothers[i].setCurrentAndTargetValue (dbToLinearGain (rawChannelGainParams[i]->load (std::memory_order_relaxed)));

        panWeightLSmoothers[i].reset (sampleRate, kSmoothingSeconds);
        panWeightRSmoothers[i].reset (sampleRate, kSmoothingSeconds);
    }

    masterGainSmoother.reset (sampleRate, kSmoothingSeconds);
    masterGainSmoother.setCurrentAndTargetValue (dbToLinearGain (rawMasterGain->load (std::memory_order_relaxed)));

    reverbWetSmoother.reset (sampleRate, kSmoothingSeconds);
    reverbWetSmoother.setCurrentAndTargetValue (rawReverbOn->load() > 0.5f ? dbToLinearGain (rawReverbGain->load()) : 0.0f);

    reflectionsWetSmoother.reset (sampleRate, kSmoothingSeconds);
    reflectionsWetSmoother.setCurrentAndTargetValue (rawReflectionsOn->load() > 0.5f ? dbToLinearGain (rawReflectionsGain->load()) : 0.0f);

    upliftMixSmoother.reset (sampleRate, kSmoothingSeconds);
    upliftMixSmoother.setCurrentAndTargetValue (rawUpliftOn->load() > 0.5f ? (rawUpliftAmount->load() * 0.01f) : 0.0f);

    distanceGainSmoother.reset (sampleRate, kSmoothingSeconds);
    distanceGainSmoother.setCurrentAndTargetValue (1.0f);

    // Initialize pan weights at current settings
    const int fmt = static_cast<int> (std::round (rawOutputFormat->load()));
    const float az = rawAzimuth->load();
    const float halfSpread = rawStereoWidth->load() * 0.5f;
    std::array<float, kNumOutputChannels> initL {}, initR {};
    computeRingPanGains (fmt, az - halfSpread, initL);
    computeRingPanGains (fmt, az + halfSpread, initR);
    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        panWeightLSmoothers[i].setCurrentAndTargetValue (initL[i]);
        panWeightRSmoothers[i].setCurrentAndTargetValue (initR[i]);
    }
}

void Surround71GainAudioProcessor::releaseResources()
{
    inputScratchBuffer.setSize (0, 0);
    wetMixBuffer.setSize (0, 0);
}

void Surround71GainAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer,
                                                 juce::MidiBuffer& midiMessages)
{
    juce::ignoreUnused (midiMessages);
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    if (numSamples <= 0)
        return;

    auto inBus = getBusBuffer (buffer, true, 0);
    const int inChannels = inBus.getNumChannels();
    if (inChannels <= 0)
    {
        buffer.clear();
        return;
    }

    const bool isBypassed = rawBypass->load (std::memory_order_relaxed) > 0.5f;
    if (isBypassed)
    {
        // Pass stereo/mono input to Out 1 & Out 2 cleanly on bypass
        const int maxChunk = juce::jmax (1, inputScratchBuffer.getNumSamples());
        int offset = 0;
        while (offset < numSamples)
        {
            const int chunk = std::min (maxChunk, numSamples - offset);
            inputScratchBuffer.copyFrom (0, 0, inBus, 0, offset, chunk);
            inputScratchBuffer.copyFrom (1, 0, inBus, inChannels > 1 ? 1 : 0, offset, chunk);

            for (int b = 0; b < getBusCount (false); ++b)
            {
                auto outBus = getBusBuffer (buffer, false, b);
                if (outBus.getNumChannels() == 0)
                    continue;
                if (b < 2)
                    outBus.copyFrom (0, offset, inputScratchBuffer, b, 0, chunk);
                else
                    outBus.clear (offset, chunk);
            }
            offset += chunk;
        }
        return;
    }

    const int formatIndex = juce::jlimit (0, 5, static_cast<int> (std::round (rawOutputFormat->load (std::memory_order_relaxed))));
    const float azimuthDeg = rawAzimuth->load (std::memory_order_relaxed);
    const float elevationDeg = rawElevation->load (std::memory_order_relaxed);
    const float distanceM = juce::jlimit (0.5f, 12.0f, rawDistance->load (std::memory_order_relaxed));
    const float stereoWidthDeg = rawStereoWidth->load (std::memory_order_relaxed);

    const bool upliftEnabled = rawUpliftOn->load (std::memory_order_relaxed) > 0.5f;
    const float upliftNorm = upliftEnabled ? (rawUpliftAmount->load (std::memory_order_relaxed) * 0.01f) : 0.0f;

    const bool reverbEnabled = rawReverbOn->load (std::memory_order_relaxed) > 0.5f;
    const int reverbPreset = static_cast<int> (std::round (rawReverbPreset->load (std::memory_order_relaxed)));
    const float reverbSizeNorm = rawReverbSize->load (std::memory_order_relaxed) * 0.01f;
    const float reverbHpHz = rawReverbHighPass->load (std::memory_order_relaxed);
    const float reverbLpHz = rawReverbLowPass->load (std::memory_order_relaxed);

    const bool reflectionsEnabled = rawReflectionsOn->load (std::memory_order_relaxed) > 0.5f;

    updateUpliftFilters (upliftNorm, elevationDeg);
    updateReverbAndReflectionFilters (reverbPreset, reverbSizeNorm, reverbHpHz, reverbLpHz);

    // Distance attenuation centered around 3.0 m reference (0 dB at 3.0 m)
    const float distGain = juce::jlimit (0.32f, 1.25f, 3.0f / (1.8f + 0.4f * distanceM));
    distanceGainSmoother.setTargetValue (distGain);

    const float airLpHz = juce::jlimit (5500.0f, 19500.0f, 19500.0f - (distanceM - 0.5f) * 950.0f);
    distanceAirLP[0].setLowPass (currentSampleRate, airLpHz);
    distanceAirLP[1].setLowPass (currentSampleRate, airLpHz);

    masterGainSmoother.setTargetValue (dbToLinearGain (rawMasterGain->load (std::memory_order_relaxed)));
    upliftMixSmoother.setTargetValue (upliftNorm);
    reverbWetSmoother.setTargetValue (reverbEnabled ? dbToLinearGain (rawReverbGain->load (std::memory_order_relaxed)) : 0.0f);
    reflectionsWetSmoother.setTargetValue (reflectionsEnabled ? dbToLinearGain (rawReflectionsGain->load (std::memory_order_relaxed)) : 0.0f);

    for (size_t i = 0; i < kNumOutputChannels; ++i)
        channelGainSmoothers[i].setTargetValue (dbToLinearGain (rawChannelGainParams[i]->load (std::memory_order_relaxed)));

    // Compute constant-power speaker pan weights for virtual L & R
    std::array<float, kNumOutputChannels> targetPanL {}, targetPanR {};
    const float halfSpread = stereoWidthDeg * 0.5f;
    computeRingPanGains (formatIndex, azimuthDeg - halfSpread, targetPanL);
    computeRingPanGains (formatIndex, azimuthDeg + halfSpread, targetPanR);

    // Overlap compensation keeps total energy constant across 360 deg & width sweeps
    float overlap = 0.0f;
    for (size_t i = 0; i < kNumOutputChannels; ++i)
        overlap += targetPanL[i] * targetPanR[i];
    const float normScale = 1.0f / std::sqrt (1.0f + overlap);

    for (size_t i = 0; i < kNumOutputChannels; ++i)
    {
        panWeightLSmoothers[i].setTargetValue (targetPanL[i] * normScale);
        panWeightRSmoothers[i].setTargetValue (targetPanR[i] * normScale);
    }

    const bool isStereoOutputFallback = (getBusCount (false) >= 1 && getBusBuffer (buffer, false, 0).getNumChannels() == 2);
    const int maxChunk = juce::jmax (1, inputScratchBuffer.getNumSamples());

    std::array<float, kNumOutputChannels> blockPeaks {};

    int offset = 0;
    while (offset < numSamples)
    {
        const int chunk = std::min (maxChunk, numSamples - offset);

        // Safely copy input before writing to any output bus
        inputScratchBuffer.copyFrom (0, 0, inBus, 0, offset, chunk);
        inputScratchBuffer.copyFrom (1, 0, inBus, inChannels > 1 ? 1 : 0, offset, chunk);

        float* dryL = inputScratchBuffer.getWritePointer (0);
        float* dryR = inputScratchBuffer.getWritePointer (1);

        // 1. Uplift Engine + Distance Air Cue on source stereo
        for (int n = 0; n < chunk; ++n)
        {
            const float uMix = upliftMixSmoother.getNextValue();
            const float dGain = distanceGainSmoother.getNextValue();

            float sL = dryL[n];
            float sR = dryR[n];

            if (uMix > 0.0001f)
            {
                // Clean height EQ + harmonic air + subtle side lift
                float upL = upliftAirShelf[0].process (upliftPinnaLift[0].process (upliftLowMidCarve[0].process (sL)));
                float upR = upliftAirShelf[1].process (upliftPinnaLift[1].process (upliftLowMidCarve[1].process (sR)));

                const float hiL = upliftExciterHP[0].processHighPass (sL);
                const float hiR = upliftExciterHP[1].processHighPass (sR);
                upL += std::tanh (hiL * 1.8f) * 0.055f * uMix;
                upR += std::tanh (hiR * 1.8f) * 0.055f * uMix;

                const float mid = 0.5f * (upL + upR);
                const float side = 0.5f * (upL - upR);
                const float sideHigh = upliftSideHP[0].processHighPass (side);
                const float widenedSide = side + sideHigh * (0.22f * uMix);

                upL = mid + widenedSide;
                upR = mid - widenedSide;

                sL = sL + uMix * (upL - sL);
                sR = sR + uMix * (upR - sR);
            }

            dryL[n] = distanceAirLP[0].processLowPass (sL) * dGain;
            dryR[n] = distanceAirLP[1].processLowPass (sR) * dGain;
        }

        // 2. Spatialize + Early Reflections + 8-ch Hadamard FDN Reverb
        for (int n = 0; n < chunk; ++n)
        {
            const float xL = dryL[n];
            const float xR = dryR[n];
            const float monoSum = 0.5f * (xL + xR);

            const float revWet = reverbWetSmoother.getNextValue();
            const float erWet  = reflectionsWetSmoother.getNextValue();
            const float mGain  = masterGainSmoother.getNextValue();

            std::array<float, kNumOutputChannels> panned {};

            if (formatIndex == 1) // Dedicated bit-clean 2.0 Stereo rotation
            {
                const float rad = wrapAngle180 (azimuthDeg) * juce::MathConstants<float>::pi / 180.0f;
                const float widthFactor = stereoWidthDeg / 60.0f;
                const float M = 0.70710678f * (xL + xR);
                const float S = 0.70710678f * (xL - xR) * widthFactor;

                const float x = juce::jlimit (-1.0f, 1.0f, std::sin (rad));
                const float panAngle = (x + 1.0f) * (juce::MathConstants<float>::pi * 0.25f);
                const float rotSide = S * std::cos (rad);

                panned[0] = M * std::cos (panAngle) + 0.70710678f * rotSide;
                panned[1] = M * std::sin (panAngle) - 0.70710678f * rotSide;
                // Advance pan smoothers cleanly
                for (size_t ch = 0; ch < kNumOutputChannels; ++ch)
                {
                    panWeightLSmoothers[ch].getNextValue();
                    panWeightRSmoothers[ch].getNextValue();
                }
            }
            else if (formatIndex == 0) // Mono
            {
                panned[0] = 0.70710678f * (xL + xR);
                for (size_t ch = 0; ch < kNumOutputChannels; ++ch)
                {
                    panWeightLSmoothers[ch].getNextValue();
                    panWeightRSmoothers[ch].getNextValue();
                }
            }
            else // Surround formats (4.0, 5.1, 7.1, 7.1 SDDS)
            {
                for (size_t ch = 0; ch < kNumOutputChannels; ++ch)
                {
                    const float wL = panWeightLSmoothers[ch].getNextValue();
                    const float wR = panWeightRSmoothers[ch].getNextValue();
                    panned[ch] = xL * wL + xR * wR;
                }

                // LFE slot (Bus 4 = index 3) for 5.1, 7.1, 7.1 SDDS
                if (formatIndex >= 3)
                    panned[3] = monoSum;
            }

            // Early Reflections
            std::array<float, kNumOutputChannels> erOut {};
            if (erWet > 0.0001f)
            {
                for (size_t ch = 0; ch < kNumOutputChannels; ++ch)
                {
                    auto& line = erDelayLines[ch];
                    const int len = static_cast<int> (line.size());
                    const int wp = erWritePos[ch];
                    const int rp = (wp - erDelaySamples[ch] + len) % len;
                    const float delayed = erLowPass[ch].processLowPass (line[static_cast<size_t> (rp)]);
                    // Feed alternating L/R/mono into spatial reflections
                    const float feed = (ch % 2 == 0) ? (0.7f * panned[ch] + 0.3f * xL)
                                                     : (0.7f * panned[ch] + 0.3f * xR);
                    line[static_cast<size_t> (wp)] = feed;
                    erWritePos[ch] = (wp + 1) % len;
                    erOut[ch] = delayed * erWet;
                }
            }

            // 8-channel Hadamard FDN Reverb
            std::array<float, kNumOutputChannels> revOut {};
            if (revWet > 0.0001f)
            {
                std::array<float, kFdnSize> dOut {};
                for (size_t i = 0; i < kFdnSize; ++i)
                {
                    auto& line = fdnDelayLines[i];
                    const int len = static_cast<int> (line.size());
                    const int rp = (fdnWritePos[i] - fdnDelaySamples[i] + len) % len;
                    float y = line[static_cast<size_t> (rp)];
                    y = fdnDampLP[i].processLowPass (y);
                    y = fdnDampHP[i].processHighPass (y);
                    dOut[i] = y;
                }

                // Fast 8x8 normalized Hadamard transform
                auto hadamardStep = [] (float a, float b, float& outA, float& outB) noexcept
                {
                    outA = a + b;
                    outB = a - b;
                };

                std::array<float, kFdnSize> h1 {}, h2 {}, h3 {};
                for (size_t i = 0; i < 8; i += 2) hadamardStep (dOut[i], dOut[i + 1], h1[i], h1[i + 1]);
                for (size_t i = 0; i < 8; i += 4)
                {
                    hadamardStep (h1[i],     h1[i + 2], h2[i],     h2[i + 2]);
                    hadamardStep (h1[i + 1], h1[i + 3], h2[i + 1], h2[i + 3]);
                }
                for (size_t i = 0; i < 4; ++i) hadamardStep (h2[i], h2[i + 4], h3[i], h3[i + 4]);

                constexpr float invSqrt8 = 0.35355339f;
                for (size_t i = 0; i < kFdnSize; ++i)
                {
                    const float inj = (i == 3) ? 0.0f : (0.35f * panned[i] + 0.15f * ((i % 2 == 0) ? xL : xR));
                    const float nextSample = inj + (h3[i] * invSqrt8) * fdnFeedback;
                    auto& line = fdnDelayLines[i];
                    line[static_cast<size_t> (fdnWritePos[i])] = nextSample;
                    fdnWritePos[i] = (fdnWritePos[i] + 1) % static_cast<int> (line.size());

                    float wet = fdnOutLP[i].processLowPass (fdnOutHP[i].processHighPass (dOut[i]));
                    revOut[i] = wet * revWet;
                }
            }

            // Combine Dry + Reflections + Reverb, apply per-channel & master gain, format mask & soft ceiling
            for (size_t ch = 0; ch < kNumOutputChannels; ++ch)
            {
                const float chGain = channelGainSmoothers[ch].getNextValue();

                bool channelActiveInFormat = true;
                if (formatIndex == 0 && ch > 0)      channelActiveInFormat = false; // Mono
                else if (formatIndex == 1 && ch > 1) channelActiveInFormat = false; // 2.0 Stereo
                else if (formatIndex == 2 && ch > 3) channelActiveInFormat = false; // 4.0
                else if (formatIndex == 3 && ch > 5) channelActiveInFormat = false; // 5.1

                float sample = 0.0f;
                if (channelActiveInFormat)
                {
                    const float wetSum = (ch == 3 && formatIndex >= 3) ? 0.0f : (erOut[ch] + revOut[ch]);
                    sample = (panned[ch] + wetSum) * chGain * mGain;

                    // Transparent soft-ceiling safety above -1 dBFS
                    if (std::abs (sample) > 0.90f)
                        sample = std::tanh (sample * 0.9f) / 0.9f;
                }

                wetMixBuffer.setSample (static_cast<int> (ch), n, sample);
                blockPeaks[ch] = std::max (blockPeaks[ch], std::abs (sample));
            }
        }

        // Write to output buses
        if (isStereoOutputFallback)
        {
            auto outBus = getBusBuffer (buffer, false, 0);
            outBus.copyFrom (0, offset, wetMixBuffer, 0, 0, chunk);
            outBus.copyFrom (1, offset, wetMixBuffer, 1, 0, chunk);
        }
        else
        {
            const int numOutBuses = std::min (kNumOutputChannels, getBusCount (false));
            for (int b = 0; b < numOutBuses; ++b)
            {
                auto outBus = getBusBuffer (buffer, false, b);
                if (outBus.getNumChannels() > 0)
                    outBus.copyFrom (0, offset, wetMixBuffer, b, 0, chunk);
            }
        }

        offset += chunk;
    }

    for (size_t i = 0; i < kNumOutputChannels; ++i)
        channelPeaks[i].store (blockPeaks[i], std::memory_order_relaxed);
}

bool Surround71GainAudioProcessor::hasEditor() const
{
    return true;
}

juce::AudioProcessorEditor* Surround71GainAudioProcessor::createEditor()
{
    return new Surround71GainAudioProcessorEditor (*this);
}

const juce::String Surround71GainAudioProcessor::getName() const
{
   #ifdef JucePlugin_Name
    return JucePlugin_Name;
   #else
    return "My71Surround";
   #endif
}

bool Surround71GainAudioProcessor::acceptsMidi() const      { return false; }
bool Surround71GainAudioProcessor::producesMidi() const     { return false; }
bool Surround71GainAudioProcessor::isMidiEffect() const     { return false; }
double Surround71GainAudioProcessor::getTailLengthSeconds() const { return 2.5; }
int Surround71GainAudioProcessor::getNumPrograms()         { return 1; }
int Surround71GainAudioProcessor::getCurrentProgram()      { return 0; }
void Surround71GainAudioProcessor::setCurrentProgram (int index) { juce::ignoreUnused (index); }
const juce::String Surround71GainAudioProcessor::getProgramName (int index) { juce::ignoreUnused (index); return {}; }
void Surround71GainAudioProcessor::changeProgramName (int index, const juce::String& newName) { juce::ignoreUnused (index, newName); }

void Surround71GainAudioProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    const auto state = apvts.copyState();
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void Surround71GainAudioProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xmlState = getXmlFromBinary (data, sizeInBytes))
        if (xmlState->hasTagName (apvts.state.getType()))
            apvts.replaceState (juce::ValueTree::fromXml (*xmlState));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new Surround71GainAudioProcessor();
}