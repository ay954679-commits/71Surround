#pragma once

#include <array>
#include <atomic>
#include <vector>
#include <juce_audio_processors/juce_audio_processors.h>

class Surround71GainAudioProcessor final : public juce::AudioProcessor
{
public:
    Surround71GainAudioProcessor();
    ~Surround71GainAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;

    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;

    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override;

    const juce::String getName() const override;

    bool acceptsMidi() const override;
    bool producesMidi() const override;
    bool isMidiEffect() const override;
    double getTailLengthSeconds() const override;

    int getNumPrograms() override;
    int getCurrentProgram() override;
    void setCurrentProgram (int index) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int index, const juce::String& newName) override;

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorValueTreeState& getAPVTS() noexcept { return apvts; }
    float getChannelPeak (int channel) const noexcept;

    static constexpr int kNumOutputChannels = 8;

private:
    enum Channel
    {
        L = 0,
        R,
        C,
        LFE,
        Ls,
        Rs,
        Lrs,
        Rrs
    };

    struct TptSvf
    {
        double sampleRate = 44100.0;
        float ic1eq = 0.0f;
        float ic2eq = 0.0f;
        float g = 0.0f;
        float k = 1.41421356f;
        float a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;

        void reset() noexcept { ic1eq = 0.0f; ic2eq = 0.0f; }

        void setLowPass (double sr, float cutoffHz, float q = 0.7071f) noexcept
        {
            sampleRate = sr;
            const float fc = juce::jlimit (20.0f, static_cast<float> (sr * 0.45), cutoffHz);
            g = std::tan (juce::MathConstants<float>::pi * fc / static_cast<float> (sr));
            k = 1.0f / q;
            a1 = 1.0f / (1.0f + g * (g + k));
            a2 = g * a1;
            a3 = g * a2;
        }

        float processLowPass (float v0) noexcept
        {
            const float v3 = v0 - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            return v2;
        }

        float processHighPass (float v0) noexcept
        {
            const float v3 = v0 - ic2eq;
            const float v1 = a1 * ic1eq + a2 * v3;
            const float v2 = ic2eq + a2 * ic1eq + a3 * v3;
            ic1eq = 2.0f * v1 - ic1eq;
            ic2eq = 2.0f * v2 - ic2eq;
            return v0 - k * v1 - v2;
        }
    };

    struct BiquadFilter
    {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;

        void reset() noexcept { z1 = 0.0f; z2 = 0.0f; }

        void setPeak (double sr, float freqHz, float q, float gainDb) noexcept
        {
            const float fc = juce::jlimit (20.0f, static_cast<float> (sr * 0.45), freqHz);
            const float a = std::pow (10.0f, gainDb / 40.0f);
            const float w0 = juce::MathConstants<float>::twoPi * fc / static_cast<float> (sr);
            const float cosW = std::cos (w0);
            const float alpha = std::sin (w0) / (2.0f * q);

            const float a0Inv = 1.0f / (1.0f + alpha / a);
            b0 = (1.0f + alpha * a) * a0Inv;
            b1 = (-2.0f * cosW) * a0Inv;
            b2 = (1.0f - alpha * a) * a0Inv;
            a1 = (-2.0f * cosW) * a0Inv;
            a2 = (1.0f - alpha / a) * a0Inv;
        }

        void setHighShelf (double sr, float freqHz, float slope, float gainDb) noexcept
        {
            const float fc = juce::jlimit (20.0f, static_cast<float> (sr * 0.45), freqHz);
            const float a = std::pow (10.0f, gainDb / 40.0f);
            const float w0 = juce::MathConstants<float>::twoPi * fc / static_cast<float> (sr);
            const float cosW = std::cos (w0);
            const float sinW = std::sin (w0);
            const float alpha = (sinW * 0.5f) * std::sqrt ((a + 1.0f / a) * (1.0f / slope - 1.0f) + 2.0f);
            const float twoSqrtAAlpha = 2.0f * std::sqrt (a) * alpha;

            const float a0 = (a + 1.0f) - (a - 1.0f) * cosW + twoSqrtAAlpha;
            const float a0Inv = 1.0f / a0;

            b0 = (a * ((a + 1.0f) + (a - 1.0f) * cosW + twoSqrtAAlpha)) * a0Inv;
            b1 = (-2.0f * a * ((a - 1.0f) + (a + 1.0f) * cosW)) * a0Inv;
            b2 = (a * ((a + 1.0f) + (a - 1.0f) * cosW - twoSqrtAAlpha)) * a0Inv;
            a1 = (2.0f * ((a - 1.0f) - (a + 1.0f) * cosW)) * a0Inv;
            a2 = ((a + 1.0f) - (a - 1.0f) * cosW - twoSqrtAAlpha) * a0Inv;
        }

        float process (float x) noexcept
        {
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();
    static float dbToLinearGain (float gainDb) noexcept;
    static void computeRingPanGains (int formatIndex, float angleDeg, std::array<float, kNumOutputChannels>& outGains) noexcept;

    void updateUpliftFilters (float upliftNorm, float elevationDeg);
    void updateReverbAndReflectionFilters (int presetIndex, float sizeNorm, float hpHz, float lpHz);

    juce::AudioProcessorValueTreeState apvts;

    // Atomic parameter pointers
    std::array<std::atomic<float>*, kNumOutputChannels> rawChannelGainParams {};
    std::atomic<float>* rawAzimuth = nullptr;
    std::atomic<float>* rawElevation = nullptr;
    std::atomic<float>* rawDistance = nullptr;
    std::atomic<float>* rawStereoWidth = nullptr;
    std::atomic<float>* rawMasterGain = nullptr;
    std::atomic<float>* rawOutputFormat = nullptr;
    std::atomic<float>* rawUpliftOn = nullptr;
    std::atomic<float>* rawUpliftAmount = nullptr;
    std::atomic<float>* rawReverbOn = nullptr;
    std::atomic<float>* rawReverbPreset = nullptr;
    std::atomic<float>* rawReverbSize = nullptr;
    std::atomic<float>* rawReverbHighPass = nullptr;
    std::atomic<float>* rawReverbLowPass = nullptr;
    std::atomic<float>* rawReverbGain = nullptr;
    std::atomic<float>* rawReflectionsOn = nullptr;
    std::atomic<float>* rawReflectionsGain = nullptr;
    std::atomic<float>* rawBypass = nullptr;

    // Smoothers
    std::array<juce::LinearSmoothedValue<float>, kNumOutputChannels> channelGainSmoothers;
    std::array<juce::LinearSmoothedValue<float>, kNumOutputChannels> panWeightLSmoothers;
    std::array<juce::LinearSmoothedValue<float>, kNumOutputChannels> panWeightRSmoothers;
    juce::LinearSmoothedValue<float> masterGainSmoother;
    juce::LinearSmoothedValue<float> reverbWetSmoother;
    juce::LinearSmoothedValue<float> reflectionsWetSmoother;
    juce::LinearSmoothedValue<float> upliftMixSmoother;
    juce::LinearSmoothedValue<float> distanceGainSmoother;

    // Pre-allocated audio scratch buffers
    juce::AudioBuffer<float> inputScratchBuffer;
    juce::AudioBuffer<float> wetMixBuffer;

    // Uplift Engine DSP (stereo pre-spatializer + spatial height clarity)
    std::array<BiquadFilter, 2> upliftLowMidCarve;
    std::array<BiquadFilter, 2> upliftPinnaLift;
    std::array<BiquadFilter, 2> upliftAirShelf;
    std::array<TptSvf, 2> upliftExciterHP;
    std::array<TptSvf, 2> upliftSideHP;
    float lastUpliftAmount = -1.0f;
    float lastElevationDeg = -999.0f;

    // 8-channel Hadamard FDN Reverb
    static constexpr int kFdnSize = 8;
    std::array<std::vector<float>, kFdnSize> fdnDelayLines;
    std::array<int, kFdnSize> fdnWritePos {};
    std::array<int, kFdnSize> fdnDelaySamples {};
    std::array<TptSvf, kFdnSize> fdnDampLP;
    std::array<TptSvf, kFdnSize> fdnDampHP;
    std::array<TptSvf, kFdnSize> fdnOutHP;
    std::array<TptSvf, kFdnSize> fdnOutLP;
    float fdnFeedback = 0.72f;

    // 8-channel Early Reflections
    std::array<std::vector<float>, kNumOutputChannels> erDelayLines;
    std::array<int, kNumOutputChannels> erWritePos {};
    std::array<int, kNumOutputChannels> erDelaySamples {};
    std::array<TptSvf, kNumOutputChannels> erLowPass;

    // Air absorption for distance
    std::array<TptSvf, 2> distanceAirLP;

    double currentSampleRate = 44100.0;
    int lastReverbPreset = -1;
    float lastReverbSize = -1.0f;
    float lastReverbHP = -1.0f;
    float lastReverbLP = -1.0f;

    // UI Peak Metering
    std::array<std::atomic<float>, kNumOutputChannels> channelPeaks {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Surround71GainAudioProcessor)
};