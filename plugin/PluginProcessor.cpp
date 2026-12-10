// PluginProcessor.cpp
#include "PluginProcessor.h"

#include <cmath>

#include <juce_core/juce_core.h>

#include "CrossoverParams.h"
#include "../gui/AccentEditor.h"

namespace accent {

namespace {
constexpr double kSpectrumFifoSeconds = 0.5; // headroom so the GUI can lag
constexpr auto kStateRoot = "PARAMETERS";
} // namespace

AudioProcessor::AudioProcessor()
    : juce::AudioProcessor(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                               .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
      apvts(*this, nullptr, kStateRoot, params::createLayout()),
      spectrumFifo_(std::make_unique<dsp::SPSCRingBuffer>(4096)) {
    shared.spectrum = spectrumFifo_.get();
}

void AudioProcessor::prepareToPlay(double sampleRate, int samplesPerBlock) {
    lastSampleRate_ = sampleRate;
    // Lock-free publish for the analyzer worker (bin tables depend on it).
    shared.sampleRateHz.store(sampleRate, std::memory_order_release);
    preparedBlock_ = std::max(preparedBlock_, samplesPerBlock);

    const int requestedCh = std::max(1, static_cast<int>(getTotalNumOutputChannels()));
    const int allocCh = std::max({ requestedCh, preparedChannels_, 8 });
    const int allocBlock = std::max({ samplesPerBlock, preparedBlock_, 8192 });
    preparedBlock_ = allocBlock;

    // Keep analyzer ring large enough for the GUI lag (message thread only).
    const std::size_t desiredCapacity = static_cast<std::size_t>(allocBlock * 4u);
    const std::size_t minCapacity = 16384u;
    const std::size_t fifoCapacity = std::max(desiredCapacity, minCapacity);
    if (!spectrumFifo_ || spectrumFifo_->capacity() < fifoCapacity) {
        spectrumFifo_ = std::make_unique<dsp::SPSCRingBuffer>(fifoCapacity);
        shared.spectrum = spectrumFifo_.get();
    }

    monoInput_.setSize(1, allocBlock, false, false, true);

    shaper_.prepare(static_cast<float>(sampleRate), allocBlock, allocCh);
    preparedChannels_ = allocCh;

    // Lookahead toggle is persisted: align DSP + reported latency with the
    // loaded state before the first block.
    const bool lookOn =
        apvts.getRawParameterValue(params::ids::lookaheadEnabled)->load() >= 0.5f;
    shaper_.setLookaheadEnabled(lookOn);
    reportedLatency_ = lookaheadLatencySamples(sampleRate, lookOn);
    setLatencySamples(reportedLatency_);
}

void AudioProcessor::releaseResources() {
    shaper_.reset();
}

void AudioProcessor::handleAsyncUpdate() {
    // Message thread only: safe to take the listener lock inside
    // setLatencySamples (the VST3 wrapper then raises kLatencyChanged).
    // Re-reads the parameter so a toggle-toggled-back state settles correctly.
    const bool lookOn =
        apvts.getRawParameterValue(params::ids::lookaheadEnabled)->load() >= 0.5f;
    const double sr = lastSampleRate_.load(std::memory_order_acquire);
    const int want = lookaheadLatencySamples(sr, lookOn);
    if (want != reportedLatency_.load(std::memory_order_acquire)) {
        reportedLatency_.store(want, std::memory_order_release);
        setLatencySamples(want);
    }
}

void AudioProcessor::fillControls(dsp::Controls& c) const noexcept {
    // Step 4C: all six band triplets are functional (bands 1..5 still
    // UI-invisible/dormant, but state load or host automation driving them
    // shapes only their band). Band 0 reads exactly as before.
    for (int band = 0; band < dsp::kMaxBands; ++band) {
        auto& b = c.bands[(std::size_t)band];
        b.attackDb = apvts.getRawParameterValue(params::ids::bandAttack(band))->load();
        b.sustainDb = apvts.getRawParameterValue(params::ids::bandSustain(band))->load();
        b.disabled = !apvts.getRawParameterValue(params::ids::bandEnabled(band))->load();
        // Step 4D dormant routing (persisted, UI-invisible). Fresh atomic
        // reads like every other control; the DSP ramps weights ~10 ms.
        b.mute = apvts.getRawParameterValue(params::ids::bandMute(band))->load() >= 0.5f;
        b.solo = apvts.getRawParameterValue(params::ids::bandSolo(band))->load() >= 0.5f;
        // Step 4M1 Aggressive (persisted band_N_relax — ID frozen, ON =
        // aggressive, default OFF = relaxed standard). Value flows straight
        // through; the flip is in the DSP default path. The DSP ramps the
        // exponent divisor ~10 ms; release times switch state-continuously
        // (inherently click-free).
        b.aggressive = apvts.getRawParameterValue(params::ids::bandRelax(band))->load() >= 0.5f;
    }
    c.mix = apvts.getRawParameterValue(params::ids::mix)->load();
    c.outputDb = apvts.getRawParameterValue(params::ids::output)->load();
    c.bypass = apvts.getRawParameterValue(params::ids::bypass)->load() >= 0.5f;
    c.lookaheadEnabled =
        apvts.getRawParameterValue(params::ids::lookaheadEnabled)->load() >= 0.5f;
    // Crossover node target (Step 4A): fresh atomic reads like every other
    // control, coerced to ascending + min-ratio here on the audio thread
    // (no allocation: fixed local arrays, insertion sort in the helper).
    // Zero enabled nodes => bypassed, bit-identical to the previous path.
    // Step 4N17 dev-build cap: at most kMaxActiveXovers nodes sound (the
    // lowest in frequency order); the DSP never sees a fifth band. The
    // trailing hz entries still copy (fixed-size array) but are never
    // read past numXovers — RT-safe: one constexpr min, no branches.
    {
        bool en[dsp::kMaxXovers]{};
        float hz[dsp::kMaxXovers]{};
        for (int n = 0; n < dsp::kMaxXovers; ++n) {
            en[n] = apvts.getRawParameterValue(params::ids::xoverEnabled(n))->load() >= 0.5f;
            hz[n] = apvts.getRawParameterValue(params::ids::xoverHz(n))->load();
        }
        const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
        c.numXovers = juce::jmin(t.count, params::kMaxActiveXovers);
        c.xoverHz = t.hz;
    }
}

int AudioProcessor::lookaheadLatencySamples(double sampleRate, bool enabled) const noexcept {
    if (!enabled || sampleRate <= 0.0)
        return 0;
    return (int)std::lround(
        (double)dsp::DetectorConfig{}.lookaheadMs * 0.001 * sampleRate);
}

void AudioProcessor::processBlock(juce::AudioBuffer<float>& buffer,
                                  juce::MidiBuffer& /*midi*/) {
    juce::ScopedNoDenormals noDenormals;

    const int numSamples = buffer.getNumSamples();
    const int numChannels = std::max(1, buffer.getNumChannels());
    // Real-time safe: never allocate here. Hosts must call prepareToPlay
    // before changing rate/layout; if they don't, we clamp to prepared
    // capacity (prepared for 8 ch / 8192 samples, so normal hosts never hit this).
    if (numSamples > preparedBlock_ || numChannels > preparedChannels_) {
        // Truncate to what we pre-allocated — still produces audio, host
        // will call prepareToPlay soon after.
    }

    // ---- feed the input (pre-DSP) to the analyzer --------------------------
    if (numSamples > 0 && spectrumFifo_ && monoInput_.getNumSamples() >= numSamples) {
        auto* mono = monoInput_.getWritePointer(0);
        if (numChannels == 1) {
            juce::FloatVectorOperations::copy(mono, buffer.getReadPointer(0), numSamples);
        } else {
            for (int s = 0; s < numSamples; ++s) {
                float sum = 0.0f;
                for (int ch = 0; ch < numChannels; ++ch)
                    sum += buffer.getReadPointer(ch)[s];
                mono[s] = sum / static_cast<float>(numChannels);
            }
        }
        spectrumFifo_->write(mono, static_cast<std::size_t>(numSamples));
    }
    // Lock-free block-ready signal for the analyzer worker (single relaxed
    // increment; no locks, no waits, no allocation on this thread).
    shared.spectrumEpoch.fetch_add(1u, std::memory_order_relaxed);

    // ---- DSP ---------------------------------------------------------------
    dsp::Controls c;
    fillControls(c);

    // Lookahead toggle: request a message-thread latency re-report; the DSP
    // crossfades path alignment over ~10 ms (click-free). setLatencySamples
    // takes the listener lock, so it must never run here on the audio thread
    // (see handleAsyncUpdate). Hosts apply PDC from the reported value.
    {
        const double sr = lastSampleRate_.load(std::memory_order_acquire);
        const int want = lookaheadLatencySamples(sr, c.lookaheadEnabled);
        if (want != reportedLatency_.load(std::memory_order_acquire))
            triggerAsyncUpdate(); // coalesced; handler re-reads the parameter
    }

    auto* writePtrs = buffer.getArrayOfWritePointers();
    const float* const* readPtrs = const_cast<const float* const*>(writePtrs);
    shaper_.process(readPtrs, writePtrs, numSamples,
                    numChannels, c);

    // Publish meter reads lock-free for the GUI (audio thread only writes
    // atomics; UI reads with acquire; no UI objects touched here).
    const auto m = shaper_.meters();
    shared.attackMeter.store(m.attackPeak, std::memory_order_release);
    shared.sustainMeter.store(m.sustainPeak, std::memory_order_release);
    // Actual DSP processing amounts for the future meter (dB, 0 = none).
    shared.attackProcDb.store(m.attackProcDb, std::memory_order_release);
    shared.sustainProcDb.store(m.sustainProcDb, std::memory_order_release);
    // Step 4D per-band meters (observation-only publish; same release/acquire
    // convention, no locks, no allocation — fixed loop over six atomics).
    for (int b = 0; b < dsp::kMaxBands; ++b) {
        shared.bandGainDb[(std::size_t)b].store(
            m.bandGainDb[(std::size_t)b], std::memory_order_release);
        shared.bandPeak[(std::size_t)b].store(
            m.bandPeak[(std::size_t)b], std::memory_order_release);
    }
}

juce::AudioProcessorEditor* AudioProcessor::createEditor() {
    return new gui::AccentEditor(*this, apvts, shared);
}

void AudioProcessor::getStateInformation(juce::MemoryBlock& dest) {
    juce::ValueTree tree = apvts.copyState();
    std::unique_ptr<juce::XmlElement> xml(tree.createXml());
    xml->setAttribute(params::kSchemaVersionLabel, params::kSchemaVersion);
    juce::AudioProcessor::copyXmlToBinary(*xml, dest);
}

void AudioProcessor::setStateInformation(const void* data, int sizeInBytes) {
    // JUCE's decoder can parse a clipped XML payload. Require the complete
    // length-prefixed payload and terminator before parsing it.
    constexpr int headerBytes = 2 * sizeof(juce::uint32);
    if (data == nullptr || sizeInBytes <= headerBytes)
        return;
    const auto* bytes = static_cast<const char*>(data);
    const auto xmlBytes = juce::ByteOrder::littleEndianInt(bytes + sizeof(juce::uint32));
    if (xmlBytes >= static_cast<juce::uint32>(sizeInBytes - headerBytes)
        || bytes[headerBytes + xmlBytes] != '\0')
        return;
    std::unique_ptr<juce::XmlElement> xml(juce::AudioProcessor::getXmlFromBinary(data, sizeInBytes));
    if (xml == nullptr || xml->getTagName() != kStateRoot)
        return;
    const int version = xml->getIntAttribute(params::kSchemaVersionLabel, 0);
    if (version < 1 || version > params::kSchemaVersion
        || xml->getStringAttribute(params::kSchemaVersionLabel) != juce::String(version))
        return;
    apvts.replaceState(juce::ValueTree::fromXml(*xml));
    // Step 4N17 dev-build cap: a saved state with more than kMaxActiveXovers
    // enabled nodes is truncated deterministically on load — nodes beyond
    // the third in ascending frequency order are disabled (no warning;
    // accepted dev-build policy, the plugin never shipped). Band triplets
    // are untouched (storage stays six-band).
    {
        bool en[dsp::kMaxXovers]{};
        float hz[dsp::kMaxXovers]{};
        for (int n = 0; n < dsp::kMaxXovers; ++n) {
            if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                    apvts.getParameter(params::ids::xoverEnabled(n))))
                en[n] = p->get();
            if (auto* q = dynamic_cast<juce::AudioParameterFloat*>(
                    apvts.getParameter(params::ids::xoverHz(n))))
                hz[n] = q->get();
        }
        const dsp::XoverTarget t = dsp::normalizeXoverNodes(en, hz);
        // Descending: disabling a node never reorders the ones below it,
        // so each resolution sees current state and nothing is skipped.
        for (int o = t.count - 1; o >= params::kMaxActiveXovers; --o) {
            const int victim = params::xoverSlotForOrderIndex(apvts, o);
            if (victim < 0)
                continue;
            if (auto* p = dynamic_cast<juce::AudioParameterBool*>(
                    apvts.getParameter(params::ids::xoverEnabled(victim))))
                p->setValueNotifyingHost(0.0f);
        }
    }
}

} // namespace accent

// Required entry point macro for the plugin standalones / wrappers.
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter() {
    return new accent::AudioProcessor();
}
