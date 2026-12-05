/*
  ==============================================================================

    HostedPluginInstrument.cpp

    Implementation of Vst3HostedInstrument and PluginEditorWindow.

  ==============================================================================
*/

#include "HostedPluginInstrument.h"

#include <cmath>

namespace mmg
{

//==============================================================================
// Vst3HostedInstrument
//==============================================================================

Vst3HostedInstrument::Vst3HostedInstrument(std::unique_ptr<juce::AudioPluginInstance> instance,
                                           const juce::String& pluginIdIn,
                                           const juce::String& pluginNameIn,
                                           const juce::String& formatNameIn)
    : pluginId(pluginIdIn),
      pluginName(pluginNameIn),
      formatName(formatNameIn.isNotEmpty() ? formatNameIn : "VST3")
{
    if (instance != nullptr)
    {
        if (pluginName.isEmpty())
            pluginName = instance->getName();

        if (pluginName.isEmpty())
            pluginName = instance->getPluginDescription().name;

        if (formatNameIn.isEmpty())
        {
            const auto descFormat = instance->getPluginDescription().pluginFormatName;
            if (descFormat.isNotEmpty())
                formatName = descFormat;
        }
    }

    processor = std::move(instance);
    workingMidiBuffer.ensureSize(kWorkingMidiReserveBytes);
    allNotesOffMidiBuffer.ensureSize(kAllNotesOffMidiReserveBytes);
}

Vst3HostedInstrument::Vst3HostedInstrument(std::unique_ptr<juce::AudioProcessor> processorIn,
                                           const juce::String& pluginIdIn,
                                           const juce::String& pluginNameIn,
                                           const juce::String& formatNameIn)
    : processor(std::move(processorIn)),
      pluginId(pluginIdIn),
      pluginName(pluginNameIn),
      formatName(formatNameIn.isNotEmpty() ? formatNameIn : "VST3")
{
    if (processor != nullptr && pluginName.isEmpty())
        pluginName = processor->getName();

    workingMidiBuffer.ensureSize(kWorkingMidiReserveBytes);
    allNotesOffMidiBuffer.ensureSize(kAllNotesOffMidiReserveBytes);
}

Vst3HostedInstrument::~Vst3HostedInstrument()
{
    const juce::ScopedLock lock(processLock);

    if (processor != nullptr)
    {
        if (prepared)
        {
            processor->releaseResources();
            prepared = false;
        }

        processor.reset();
    }
}

juce::String Vst3HostedInstrument::getPluginId() const
{
    return pluginId;
}

juce::String Vst3HostedInstrument::getPluginName() const
{
    return pluginName;
}

juce::String Vst3HostedInstrument::getFormatName() const
{
    return formatName;
}

void Vst3HostedInstrument::negotiateStereoBusLayoutLocked()
{
    if (processor == nullptr)
        return;

    processor->enableAllBuses();

    const int numOutBuses = processor->getBusCount(false);
    if (numOutBuses <= 0)
        return;

    // Prefer a clean stereo main output bus with auxiliary output buses disabled
    // when the plugin accepts that layout (minimizes scratch channel overhead).
    {
        auto candidate = processor->getBusesLayout();
        if (!candidate.outputBuses.isEmpty())
        {
            candidate.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
            for (int i = 1; i < candidate.outputBuses.size(); ++i)
                candidate.outputBuses.getReference(i) = juce::AudioChannelSet::disabled();

            if (processor->checkBusesLayoutSupported(candidate)
                && processor->setBusesLayout(candidate))
            {
                return;
            }
        }
    }

    // Fallback: keep all auxiliary buses enabled, request stereo on main output bus.
    {
        auto candidate = processor->getBusesLayout();
        if (!candidate.outputBuses.isEmpty())
        {
            candidate.outputBuses.getReference(0) = juce::AudioChannelSet::stereo();
            if (processor->checkBusesLayoutSupported(candidate)
                && processor->setBusesLayout(candidate))
            {
                return;
            }
        }
    }

    // Final fallback: keep plugin's default supported bus layout.
    processor->enableAllBuses();
}

void Vst3HostedInstrument::prepare(double sampleRate, int maxBlockSize)
{
    const juce::ScopedLock lock(processLock);

    const double safeRate = (sampleRate > 0.0 && std::isfinite(sampleRate)) ? sampleRate : 44100.0;
    const int safeBlockSize = juce::jmax(1, maxBlockSize);

    preparedSampleRate = safeRate;
    preparedMaxBlockSize = safeBlockSize;

    if (processor == nullptr)
    {
        prepared = false;
        return;
    }

    if (prepared)
    {
        processor->releaseResources();
        prepared = false;
    }

    negotiateStereoBusLayoutLocked();

    processor->setRateAndBufferSizeDetails(safeRate, safeBlockSize);
    processor->setNonRealtime(nonRealtime.load(std::memory_order_acquire));
    processor->prepareToPlay(safeRate, safeBlockSize);

    const int totalIn = juce::jmax(0, processor->getTotalNumInputChannels());
    const int totalOut = juce::jmax(0, processor->getTotalNumOutputChannels());
    const int requiredChannels = juce::jmax(2, juce::jmax(totalIn, totalOut));

    mainOutputChannelOffset = 0;
    mainOutputChannelCount = juce::jmin(totalOut, requiredChannels);

    if (processor->getBusCount(false) > 0)
    {
        const int busOffset = processor->getChannelIndexInProcessBlockBuffer(false, 0, 0);
        const int busChannels = processor->getChannelCountOfBus(false, 0);
        if (busOffset >= 0 && busChannels > 0 && (busOffset + busChannels) <= requiredChannels)
        {
            mainOutputChannelOffset = busOffset;
            mainOutputChannelCount = busChannels;
        }
    }

    scratchBuffer.setSize(requiredChannels, safeBlockSize, false, true, false);
    scratchChannelPtrs.resize(static_cast<size_t>(requiredChannels), nullptr);
    for (int ch = 0; ch < requiredChannels; ++ch)
        scratchChannelPtrs[static_cast<size_t>(ch)] = scratchBuffer.getWritePointer(ch);

    const int allNotesOffBlock = juce::jmin(kMaxAllNotesOffBlockSize, safeBlockSize);
    allNotesOffAudioBuffer.setSize(requiredChannels, allNotesOffBlock, false, true, false);

    workingMidiBuffer.ensureSize(kWorkingMidiReserveBytes);
    workingMidiBuffer.clear();
    allNotesOffMidiBuffer.ensureSize(kAllNotesOffMidiReserveBytes);
    allNotesOffMidiBuffer.clear();

    prepared = true;
}

void Vst3HostedInstrument::reset()
{
    const juce::ScopedLock lock(processLock);

    if (processor != nullptr)
        processor->reset();

    if (scratchBuffer.getNumChannels() > 0 && scratchBuffer.getNumSamples() > 0)
        scratchBuffer.clear();
}

void Vst3HostedInstrument::setNonRealtime(bool isNonRealtime)
{
    nonRealtime.store(isNonRealtime, std::memory_order_release);

    const juce::ScopedLock lock(processLock);
    if (processor != nullptr)
        processor->setNonRealtime(isNonRealtime);
}

void Vst3HostedInstrument::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                           const juce::MidiBuffer& midiMessages,
                                           int startSample,
                                           int numSamples)
{
    juce::ScopedNoDenormals noDenormals;

    const int outChannels = outputBuffer.getNumChannels();
    const int outTotalSamples = outputBuffer.getNumSamples();
    if (outChannels <= 0 || numSamples <= 0 || startSample < 0
        || (startSample + numSamples) > outTotalSamples)
    {
        return;
    }

    if (nonRealtime.load(std::memory_order_acquire))
    {
        const juce::ScopedLock lock(processLock);
        renderNextBlockLocked(outputBuffer, midiMessages, startSample, numSamples);
    }
    else
    {
        const juce::ScopedTryLock tryLock(processLock);
        if (!tryLock.isLocked())
            return;

        renderNextBlockLocked(outputBuffer, midiMessages, startSample, numSamples);
    }
}

void Vst3HostedInstrument::renderNextBlockLocked(juce::AudioBuffer<float>& outputBuffer,
                                                 const juce::MidiBuffer& midiMessages,
                                                 int startSample,
                                                 int numSamples)
{
    if (processor == nullptr || !prepared)
        return;

    const int maxChunk = scratchBuffer.getNumSamples();
    const int procChannels = scratchBuffer.getNumChannels();
    if (maxChunk <= 0 || procChannels <= 0)
        return;

    bool injectAllNotesOff = pendingAllNotesOff.exchange(false, std::memory_order_acq_rel);
    int processed = 0;

    while (processed < numSamples)
    {
        const int chunkSamples = juce::jmin(maxChunk, numSamples - processed);
        const int chunkStart = startSample + processed;

        for (int ch = 0; ch < procChannels; ++ch)
            juce::FloatVectorOperations::clear(scratchBuffer.getWritePointer(ch), chunkSamples);

        workingMidiBuffer.clear();
        if (injectAllNotesOff)
        {
            appendAllNotesOffEvents(workingMidiBuffer, 0);
            injectAllNotesOff = false;
        }

        if (!midiMessages.isEmpty())
            workingMidiBuffer.addEvents(midiMessages, chunkStart, chunkSamples, -chunkStart);

        if (procChannels <= kMaxStackChannelPtrs)
        {
            float* stackPtrs[kMaxStackChannelPtrs];
            for (int ch = 0; ch < procChannels; ++ch)
                stackPtrs[ch] = scratchBuffer.getWritePointer(ch);

            juce::AudioBuffer<float> chunkView(stackPtrs, procChannels, chunkSamples);
            processor->processBlock(chunkView, workingMidiBuffer);
        }
        else
        {
            for (int ch = 0; ch < procChannels; ++ch)
                scratchChannelPtrs[static_cast<size_t>(ch)] = scratchBuffer.getWritePointer(ch);

            juce::AudioBuffer<float> chunkView(scratchChannelPtrs.data(), procChannels, chunkSamples);
            processor->processBlock(chunkView, workingMidiBuffer);
        }

        mixSanitizedChunkToOutput(outputBuffer, chunkStart, chunkSamples);
        processed += chunkSamples;
    }
}

void Vst3HostedInstrument::mixSanitizedChunkToOutput(juce::AudioBuffer<float>& outputBuffer,
                                                     int outputStartSample,
                                                     int numSamples) const noexcept
{
    if (mainOutputChannelCount <= 0 || numSamples <= 0)
        return;

    const int outChannels = outputBuffer.getNumChannels();
    if (outChannels <= 0)
        return;

    const int scratchChannels = scratchBuffer.getNumChannels();
    if (mainOutputChannelOffset < 0 || mainOutputChannelOffset >= scratchChannels)
        return;

    const int availableSrcChannels = juce::jmin(mainOutputChannelCount,
                                                scratchChannels - mainOutputChannelOffset);
    if (availableSrcChannels <= 0)
        return;

    if (availableSrcChannels == 1)
    {
        const float* src = scratchBuffer.getReadPointer(mainOutputChannelOffset);
        float* dstL = outputBuffer.getWritePointer(0, outputStartSample);

        if (outChannels == 1)
        {
            for (int i = 0; i < numSamples; ++i)
                dstL[i] += sanitizeSample(src[i]);
        }
        else
        {
            float* dstR = outputBuffer.getWritePointer(1, outputStartSample);
            for (int i = 0; i < numSamples; ++i)
            {
                const float s = sanitizeSample(src[i]);
                dstL[i] += s;
                dstR[i] += s;
            }
        }
        return;
    }

    if (availableSrcChannels == 2)
    {
        const float* srcL = scratchBuffer.getReadPointer(mainOutputChannelOffset);
        const float* srcR = scratchBuffer.getReadPointer(mainOutputChannelOffset + 1);
        float* dstL = outputBuffer.getWritePointer(0, outputStartSample);

        if (outChannels == 1)
        {
            for (int i = 0; i < numSamples; ++i)
                dstL[i] += 0.5f * (sanitizeSample(srcL[i]) + sanitizeSample(srcR[i]));
        }
        else
        {
            float* dstR = outputBuffer.getWritePointer(1, outputStartSample);
            for (int i = 0; i < numSamples; ++i)
            {
                dstL[i] += sanitizeSample(srcL[i]);
                dstR[i] += sanitizeSample(srcR[i]);
            }
        }
        return;
    }

    // Multi-channel (>2) main bus: fold even channels to L and odd channels to R safely.
    const int leftCount = (availableSrcChannels + 1) / 2;
    const int rightCount = availableSrcChannels / 2;
    const float invLeft = (leftCount > 0) ? (1.0f / static_cast<float>(leftCount)) : 1.0f;
    const float invRight = (rightCount > 0) ? (1.0f / static_cast<float>(rightCount)) : 1.0f;

    float* dstL = outputBuffer.getWritePointer(0, outputStartSample);
    float* dstR = (outChannels >= 2) ? outputBuffer.getWritePointer(1, outputStartSample) : nullptr;

    for (int i = 0; i < numSamples; ++i)
    {
        float sumL = 0.0f;
        float sumR = 0.0f;
        for (int ch = 0; ch < availableSrcChannels; ++ch)
        {
            const float sample = sanitizeSample(scratchBuffer.getSample(mainOutputChannelOffset + ch, i));
            if ((ch & 1) == 0)
                sumL += sample;
            else
                sumR += sample;
        }

        const float outL = sanitizeSample(sumL * invLeft);
        const float outR = sanitizeSample(sumR * invRight);

        if (dstR != nullptr)
        {
            dstL[i] += outL;
            dstR[i] += outR;
        }
        else
        {
            dstL[i] += 0.5f * (outL + outR);
        }
    }
}

void Vst3HostedInstrument::appendAllNotesOffEvents(juce::MidiBuffer& target, int sampleOffset)
{
    for (int ch = 1; ch <= 16; ++ch)
    {
        target.addEvent(juce::MidiMessage::allNotesOff(ch), sampleOffset);
        target.addEvent(juce::MidiMessage::allSoundOff(ch), sampleOffset);
    }
}

float Vst3HostedInstrument::sanitizeSample(float value) noexcept
{
    if (!std::isfinite(value))
        return 0.0f;

    return juce::jlimit(-kOutputClampLimit, kOutputClampLimit, value);
}

juce::String Vst3HostedInstrument::saveStateBase64() const
{
    const juce::ScopedLock lock(processLock);

    if (processor == nullptr)
        return {};

    juce::MemoryBlock stateBlock;
    processor->getStateInformation(stateBlock);
    if (stateBlock.getSize() == 0)
        return {};

    return juce::Base64::toBase64(stateBlock.getData(), stateBlock.getSize());
}

bool Vst3HostedInstrument::loadStateBase64(const juce::String& base64State)
{
    const juce::String trimmed = base64State.trim();
    if (trimmed.isEmpty())
        return false;

    juce::MemoryOutputStream decoded;
    if (!juce::Base64::convertFromBase64(decoded, trimmed))
        return false;

    if (decoded.getDataSize() == 0)
        return false;

    const juce::ScopedLock lock(processLock);
    if (processor == nullptr)
        return false;

    processor->setStateInformation(decoded.getData(), static_cast<int>(decoded.getDataSize()));
    return true;
}

bool Vst3HostedInstrument::hasEditor() const
{
    const juce::ScopedLock lock(processLock);
    return processor != nullptr && processor->hasEditor();
}

juce::AudioProcessor* Vst3HostedInstrument::getAudioProcessor()
{
    return processor.get();
}

void Vst3HostedInstrument::allNotesOff()
{
    const juce::ScopedLock lock(processLock);

    if (processor == nullptr)
        return;

    if (!prepared
        || allNotesOffAudioBuffer.getNumChannels() <= 0
        || allNotesOffAudioBuffer.getNumSamples() <= 0)
    {
        pendingAllNotesOff.store(true, std::memory_order_release);
        return;
    }

    const int numChannels = allNotesOffAudioBuffer.getNumChannels();
    const int numSamples = allNotesOffAudioBuffer.getNumSamples();
    for (int ch = 0; ch < numChannels; ++ch)
        juce::FloatVectorOperations::clear(allNotesOffAudioBuffer.getWritePointer(ch), numSamples);

    allNotesOffMidiBuffer.clear();
    appendAllNotesOffEvents(allNotesOffMidiBuffer, 0);

    processor->processBlock(allNotesOffAudioBuffer, allNotesOffMidiBuffer);
}

bool Vst3HostedInstrument::isPrepared() const noexcept
{
    const juce::ScopedLock lock(processLock);
    return prepared;
}

bool Vst3HostedInstrument::isNonRealtime() const noexcept
{
    return nonRealtime.load(std::memory_order_acquire);
}

//==============================================================================
// PluginEditorWindow
//==============================================================================

PluginEditorWindow::PluginEditorWindow(const juce::String& title,
                                       juce::AudioProcessor& processor,
                                       std::function<void()> onClosedCallback,
                                       bool showImmediately)
    : juce::DocumentWindow(title.isNotEmpty() ? title : processor.getName(),
                           juce::Colour(0xff1e1e22),
                           juce::DocumentWindow::minimiseButton | juce::DocumentWindow::closeButton),
      attachedProcessor(&processor),
      onClosed(std::move(onClosedCallback))
{
    setUsingNativeTitleBar(true);

    juce::AudioProcessorEditor* editor = nullptr;
    if (processor.hasEditor())
        editor = processor.createEditorIfNeeded();

    if (editor == nullptr)
    {
        editor = new juce::GenericAudioProcessorEditor(processor);
        usingGenericEditor = true;
    }

    if (editor->getWidth() <= 0 || editor->getHeight() <= 0)
        editor->setSize(480, 320);

    setContentOwned(editor, true);
    setResizable(editor->isResizable(), false);

    if (auto* editorConstrainer = editor->getConstrainer())
        setConstrainer(editorConstrainer);

    centreWithSize(getWidth(), getHeight());
    setVisible(showImmediately);
}

PluginEditorWindow::~PluginEditorWindow()
{
    detachEditor();
}

void PluginEditorWindow::detachEditor()
{
    // Clear any constrainer borrowed from the editor BEFORE deleting the editor.
    setConstrainer(nullptr);
    clearContentComponent();
    attachedProcessor = nullptr;
}

bool PluginEditorWindow::hasAttachedEditor() const noexcept
{
    return getContentComponent() != nullptr;
}

juce::AudioProcessor* PluginEditorWindow::getAttachedProcessor() const noexcept
{
    return attachedProcessor;
}

bool PluginEditorWindow::isUsingGenericEditor() const noexcept
{
    return usingGenericEditor;
}

void PluginEditorWindow::closeButtonPressed()
{
    setVisible(false);
    detachEditor();

    if (!closeNotified)
    {
        closeNotified = true;
        auto callbackCopy = std::move(onClosed);
        onClosed = nullptr;
        if (callbackCopy)
            callbackCopy();
    }
}

} // namespace mmg
