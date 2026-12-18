/*
  ==============================================================================

    AgentSettingsDialog.cpp

    Implementation of the 5-tab native JUCE Agent Settings / Auth / Usage / Memory dialog.

  ==============================================================================
*/

#include "AgentSettingsDialog.h"
#include "../Theme/ColourScheme.h"
#include "../../Application/UpdateManager.h"
#include "../../Communication/AgentBridgeClient.h"
#include <cmath>
#include <memory>
#include <thread>
#include <unordered_map>
#include <vector>

namespace
{
    juce::String toJsonString(const juce::var& v)
    {
        return juce::JSON::toString(v, true);
    }

    void styleButton(juce::TextButton& b, bool primary = false)
    {
        b.setColour(juce::TextButton::buttonColourId, primary ? AppColours::primary : AppColours::surfaceAlt);
        b.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    }

    void styleEditor(juce::TextEditor& ed, const juce::String& placeholder)
    {
        ed.setTextToShowWhenEmpty(placeholder, AppColours::textSecondary.withAlpha(0.75f));
        ed.setColour(juce::TextEditor::backgroundColourId, AppColours::surface.darker(0.15f));
        ed.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
        ed.setColour(juce::TextEditor::outlineColourId, AppColours::border);
        ed.setFont(juce::Font(juce::FontOptions(12.0f)));
    }

    juce::String makeSlugId(const juce::String& name, const juce::String& prefix)
    {
        juce::String slug = name.toLowerCase()
            .retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_ -")
            .replaceCharacter(' ', '_')
            .replaceCharacter('-', '_');
        while (slug.contains("__"))
            slug = slug.replace("__", "_");
        slug = slug.trimCharactersAtStart("_").trimCharactersAtEnd("_");
        if (slug.isEmpty())
            slug = prefix + "_" + juce::Uuid().toString().substring(0, 6);
        return slug;
    }

    juce::String extractFirstAuthMethodId(const juce::var& authMethodsVar)
    {
        if (auto* arr = authMethodsVar.getArray())
        {
            for (const auto& item : *arr)
            {
                if (auto* obj = item.getDynamicObject())
                {
                    const auto id = obj->getProperty("id").toString().trim();
                    if (id.isNotEmpty())
                        return id;
                }
            }
        }
        return {};
    }

    juce::var parseEnvOverrides(const juce::String& raw)
    {
        juce::DynamicObject::Ptr envObj = new juce::DynamicObject();
        const juce::String normalized = raw.replace("\r\n", ";").replace("\n", ";").replace(",", ";");
        auto pairs = juce::StringArray::fromTokens(normalized, ";", "\"");
        for (const auto& pairRaw : pairs)
        {
            const auto pair = pairRaw.trim();
            const int eqIdx = pair.indexOfChar('=');
            if (eqIdx > 0)
            {
                const auto k = pair.substring(0, eqIdx).trim();
                const auto v = pair.substring(eqIdx + 1).trim().unquoted();
                if (k.isNotEmpty())
                    envObj->setProperty(k, v);
            }
        }
        return juce::var(envObj.get());
    }

    class RemovableToggleRow : public juce::Component
    {
    public:
        RemovableToggleRow(const juce::String& label, bool enabled, bool removable,
                           std::function<void(bool)> onToggled,
                           std::function<void()> onRemoved)
            : canRemove(removable)
        {
            toggle.setButtonText(label);
            toggle.setToggleState(enabled, juce::dontSendNotification);
            toggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            toggle.onClick = [this, cb = std::move(onToggled)]() {
                if (cb)
                    cb(toggle.getToggleState());
            };
            addAndMakeVisible(toggle);

            if (canRemove)
            {
                styleButton(removeBtn, false);
                removeBtn.onClick = [cb = std::move(onRemoved)]() {
                    if (cb)
                        cb();
                };
                addAndMakeVisible(removeBtn);
            }
        }

        void resized() override
        {
            auto r = getLocalBounds();
            if (canRemove)
            {
                removeBtn.setBounds(r.removeFromRight(66).reduced(0, 1));
                r.removeFromRight(6);
            }
            toggle.setBounds(r);
        }

    private:
        bool canRemove = false;
        juce::ToggleButton toggle;
        juce::TextButton removeBtn { "Remove" };
    };
}

//==============================================================================
// Tab 1: Providers & Auth (BYOK Direct HTTP, ACP CLI Hosts, Zed-style Registry)
//==============================================================================
class AgentSettingsContent::ProvidersAuthTab : public juce::Component,
                                             private juce::Timer
{
public:
    static constexpr int64_t kProbeTimeoutMs = 25000;
    static constexpr int64_t kLoginTimeoutMs = 15000;
    static constexpr int64_t kNeuralStemsFocusLockMs = 1800;

    explicit ProvidersAuthTab(AgentSettingsContent& p)
        : owner(p),
          commercialPlanCard(*this, p),
          modelStorageCard(*this, p),
          rsiLocalModelsCard(*this, p),
          neuralStemsCard(*this, p)
    {
        viewport.setViewedComponent(&listContainer, false);
        viewport.setScrollBarsShown(true, false);
        viewport.onUserScroll = [this]() {
            pendingFocusNeuralStems = false;
            pendingFocusUntilMs = 0;
        };
        addAndMakeVisible(viewport);

        // (1) Unified top card: Apollo Plan, API Credits & Sponsors
        commercialPlanHeader.setText("Apollo Plan, API Credits & Sponsors", juce::dontSendNotification);
        commercialPlanHeader.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        commercialPlanHeader.setColour(juce::Label::textColourId, AppColours::accent);
        listContainer.addAndMakeVisible(commercialPlanHeader);
        listContainer.addAndMakeVisible(commercialPlanCard);

        modelStorageHeader.setText("Local Model Storage & Tiers (External GGUF / Remote 26B)", juce::dontSendNotification);
        modelStorageHeader.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        modelStorageHeader.setColour(juce::Label::textColourId, AppColours::accent);
        listContainer.addAndMakeVisible(modelStorageHeader);
        listContainer.addAndMakeVisible(modelStorageCard);

        rsiLocalModelsHeader.setText("RSI & Local Models (Fast-Loop, Opt-In Distillation & Checkpoint Registry)", juce::dontSendNotification);
        rsiLocalModelsHeader.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        rsiLocalModelsHeader.setColour(juce::Label::textColourId, AppColours::accent);
        listContainer.addAndMakeVisible(rsiLocalModelsHeader);
        listContainer.addAndMakeVisible(rsiLocalModelsCard);

        neuralStemsHeader.setText("Neural Stems (Audio-Native GPU / Colab / BYOK)", juce::dontSendNotification);
        neuralStemsHeader.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        neuralStemsHeader.setColour(juce::Label::textColourId, AppColours::mpcAccent);
        listContainer.addAndMakeVisible(neuralStemsHeader);
        listContainer.addAndMakeVisible(neuralStemsCard);

        // --- Add BYOK / Remote Model Instance form (scrollable inside listContainer) ---
        addByokLabel.setText("Add BYOK / Remote Model Instance", juce::dontSendNotification);
        addByokLabel.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        addByokLabel.setColour(juce::Label::textColourId, AppColours::accent);
        listContainer.addAndMakeVisible(addByokLabel);
        listContainer.addAndMakeVisible(addByokCard);

        styleEditor(byokNameInput, "Instance name (e.g. Remote Gemma 26B)");
        addByokCard.addAndMakeVisible(byokNameInput);

        byokPresetCombo.addItem("Gemini AI Studio", 1);
        byokPresetCombo.addItem("Anthropic Claude", 2);
        byokPresetCombo.addItem("OpenAI", 3);
        byokPresetCombo.addItem("OpenAI-Compatible / Remote", 4);
        byokPresetCombo.setSelectedId(1, juce::dontSendNotification);
        byokPresetCombo.onChange = [this]() { applyByokPresetDefaults(); };
        addByokCard.addAndMakeVisible(byokPresetCombo);

        styleEditor(byokModelInput, "Model ID (e.g. gemini-2.5-flash)");
        addByokCard.addAndMakeVisible(byokModelInput);

        styleEditor(byokBaseUrlInput, "Base URL (e.g. https://generativelanguage.googleapis.com/v1beta)");
        addByokCard.addAndMakeVisible(byokBaseUrlInput);

        styleButton(addByokBtn, true);
        addByokBtn.onClick = [this]() { handleAddByokInstance(); };
        addByokCard.addAndMakeVisible(addByokBtn);

        // --- ACP Registry & Custom ACP Host form (scrollable inside listContainer) ---
        addAcpLabel.setText("ACP Registry & Custom ACP Stdio Host", juce::dontSendNotification);
        addAcpLabel.setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        addAcpLabel.setColour(juce::Label::textColourId, AppColours::accent);
        listContainer.addAndMakeVisible(addAcpLabel);
        listContainer.addAndMakeVisible(addAcpCard);

        registryCombo.setTextWhenNothingSelected("Loading ACP / BYOK Registry...");
        addAcpCard.addAndMakeVisible(registryCombo);

        styleButton(addRegistryBtn, false);
        addRegistryBtn.onClick = [this]() { handleAddFromRegistry(); };
        addAcpCard.addAndMakeVisible(addRegistryBtn);

        styleEditor(acpNameInput, "Custom ACP name");
        styleEditor(acpCmdInput, "CLI command (e.g. agy acp or gemini --acp -e none)");
        styleEditor(acpEnvInput, "Env overrides (e.g. GEMINI_CONFIG_DIR=C:\\path)");
        addAcpCard.addAndMakeVisible(acpNameInput);
        addAcpCard.addAndMakeVisible(acpCmdInput);
        addAcpCard.addAndMakeVisible(acpEnvInput);

        styleButton(addAcpBtn, true);
        addAcpBtn.onClick = [this]() { handleAddCustomAcp(); };
        addAcpCard.addAndMakeVisible(addAcpBtn);

        // --- Compact 1-line OS Credential Manager hint & live probe/login feedback banner ---
        feedbackLabel.setText(
            "API keys are stored in OS Credential Manager (never in settings JSON). Click Test or Sign In to verify.",
            juce::dontSendNotification);
        feedbackLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
        feedbackLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        feedbackLabel.setColour(juce::Label::backgroundColourId, AppColours::surface.darker(0.18f));
        feedbackLabel.setColour(juce::Label::outlineColourId, AppColours::border);
        feedbackLabel.setJustificationType(juce::Justification::centredLeft);
        addAndMakeVisible(feedbackLabel);

        applyByokPresetDefaults();
    }

    ~ProvidersAuthTab() override
    {
        stopTimer();
    }

    void visibilityChanged() override
    {
        if (!isVisible())
            neuralStemsCard.stopStatusPolling();
    }

    int getByokCount() const { return byokRowCount; }
    int getAcpCount() const { return acpRowCount; }
    int getRegistryCount() const { return (int)registryEntries.size(); }
    juce::String getFeedbackText() const { return feedbackLabel.getText(); }

    bool isProbeInFlight(const juce::String& providerId) const
    {
        const auto it = inFlightProbeUntilMs.find(providerId.toStdString());
        return it != inFlightProbeUntilMs.end() && juce::Time::currentTimeMillis() < it->second;
    }

    bool isLoginInFlight(const juce::String& providerId) const
    {
        const auto it = inFlightLoginUntilMs.find(providerId.toStdString());
        return it != inFlightLoginUntilMs.end() && juce::Time::currentTimeMillis() < it->second;
    }

    void markProbeInFlight(const juce::String& providerId)
    {
        if (providerId.isEmpty())
            return;
        inFlightProbeUntilMs[providerId.toStdString()] = juce::Time::currentTimeMillis() + kProbeTimeoutMs;
        if (!isTimerRunning())
            startTimer(500);
    }

    void markLoginInFlight(const juce::String& providerId)
    {
        if (providerId.isEmpty())
            return;
        inFlightLoginUntilMs[providerId.toStdString()] = juce::Time::currentTimeMillis() + kLoginTimeoutMs;
        if (!isTimerRunning())
            startTimer(500);
    }

    bool triggerProviderLoginForTesting(const juce::String& providerId)
    {
        auto it = acpRowLookup.find(providerId.toStdString());
        if (it == acpRowLookup.end() || it->second == nullptr)
            return false;
        return it->second->triggerLoginAction();
    }

    bool triggerProviderProbeForTesting(const juce::String& providerId)
    {
        if (auto it = byokRowLookup.find(providerId.toStdString()); it != byokRowLookup.end() && it->second != nullptr)
            return it->second->triggerTestAction();
        if (auto it = acpRowLookup.find(providerId.toStdString()); it != acpRowLookup.end() && it->second != nullptr)
            return it->second->triggerTestAction();
        return false;
    }

    juce::String getProviderLoginButtonLabel(const juce::String& providerId) const
    {
        if (auto it = acpRowLookup.find(providerId.toStdString()); it != acpRowLookup.end() && it->second != nullptr)
            return it->second->getSignInButtonText();
        return {};
    }

    juce::String getProviderTestButtonLabel(const juce::String& providerId) const
    {
        if (auto it = byokRowLookup.find(providerId.toStdString()); it != byokRowLookup.end() && it->second != nullptr)
            return it->second->getTestButtonText();
        if (auto it = acpRowLookup.find(providerId.toStdString()); it != acpRowLookup.end() && it->second != nullptr)
            return it->second->getTestButtonText();
        return {};
    }

    juce::String getModelStorageDir() const { return modelStorageCard.getModelsDir(); }
    juce::String getModelStorageActiveTier() const { return modelStorageCard.getActiveTierId(); }
    juce::String getModelStorageRemoteEndpoint() const { return modelStorageCard.getRemoteEndpoint(); }
    juce::String getModelStorageRemoteModelId() const { return modelStorageCard.getRemoteModelId(); }
    juce::String getModelStorageStatusSummary() const { return modelStorageCard.getStatusSummaryText(); }
    juce::String getModelStorageDiscoveredSummary() const { return modelStorageCard.getDiscoveredSummaryText(); }
    int getModelStorageDiscoveredCount() const { return modelStorageCard.getDiscoveredCount(); }
    int getModelStorageTierCount() const { return modelStorageCard.getTierCount(); }
    bool isModelStorageRemoteConfigVisible() const { return modelStorageCard.isRemoteConfigVisible(); }

    void setModelStorageInputsForTesting(const juce::String& modelsDir,
                                         const juce::String& activeTier,
                                         const juce::String& remoteEndpoint,
                                         const juce::String& remoteModelId)
    {
        modelStorageCard.setInputsForTesting(modelsDir, activeTier, remoteEndpoint, remoteModelId);
    }

    void triggerSaveModelStorageForTesting()
    {
        modelStorageCard.saveModelStorage();
    }

    int getRsiFastLocalBestOfN() const { return rsiLocalModelsCard.getBestOfN(); }
    bool getRsiFastFrontierHardGateOnly() const { return rsiLocalModelsCard.getHardGateOnly(); }
    double getRsiDailyUsdCap() const { return rsiLocalModelsCard.getDailyUsdCap(); }
    int getRsiDailyTokenCap() const { return rsiLocalModelsCard.getDailyTokenCap(); }
    bool getRsiFrontierDistillOptIn() const { return rsiLocalModelsCard.getDistillOptIn(); }
    bool isRsiDistillProviderAllowed(const juce::String& providerId) const { return rsiLocalModelsCard.isProviderAllowed(providerId); }
    juce::StringArray getRsiDistillProviderIds() const { return rsiLocalModelsCard.getProviderIds(); }
    juce::String getRsiModelRegistryActiveVersion() const { return rsiLocalModelsCard.getActiveVersion(); }
    juce::String getRsiModelRegistryPreviousVersion() const { return rsiLocalModelsCard.getPreviousStableVersion(); }
    double getRsiModelRegistryRollingFailureRate() const { return rsiLocalModelsCard.getRollingFailureRate(); }
    juce::String getRsiModelRegistryStatusText() const { return rsiLocalModelsCard.getRegistryStatusText(); }
    void setRsiDistillOptInForTesting(bool optIn) { rsiLocalModelsCard.setDistillOptInForTesting(optIn); }
    bool setRsiDistillProviderAllowedForTesting(const juce::String& providerId, bool allowed)
    {
        return rsiLocalModelsCard.setProviderAllowedForTesting(providerId, allowed);
    }
    void setRsiFastLoopInputsForTesting(int bestOfN, bool hardGateOnly, double dailyUsdCap, int dailyTokenCap)
    {
        rsiLocalModelsCard.setFastLoopInputsForTesting(bestOfN, hardGateOnly, dailyUsdCap, dailyTokenCap);
    }
    void triggerSaveRsiSettingsForTesting() { rsiLocalModelsCard.saveRsiSettings(); }
    void triggerRsiRollbackForTesting(const juce::String& reason) { rsiLocalModelsCard.triggerRollback(reason); }
    void triggerRsiExportDistillBundleForTesting(const juce::String& outputDir) { rsiLocalModelsCard.triggerExportBundle(outputDir); }
    void updateRsiModelStatusFromVar(const juce::var& statusVar) { rsiLocalModelsCard.updateModelStatusFromVar(statusVar); }

    void focusNeuralStemsSection()
    {
        pendingFocusNeuralStems = true;
        pendingFocusUntilMs = juce::Time::currentTimeMillis() + kNeuralStemsFocusLockMs;
        scrollToNeuralStemsNow();

        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        {
            juce::Component::SafePointer<ProvidersAuthTab> safeThis(this);
            juce::MessageManager::callAsync([safeThis]() {
                if (safeThis != nullptr && safeThis->isPendingFocusNeuralStemsActive())
                    safeThis->scrollToNeuralStemsNow();
            });
        }
    }

    int getScrollYForTest() const { return viewport.getViewPositionY(); }
    int getNeuralStemsHeaderYForTest() const { return neuralStemsHeader.getY(); }
    int getViewportHeightForTest() const { return viewport.getHeight(); }

    bool isAddByokInsideScrollContentForTest() const
    {
        const auto* viewed = viewport.getViewedComponent();
        if (viewed == nullptr)
            return false;
        return viewed->isParentOf(&addByokLabel)
            && viewed->isParentOf(&addByokCard)
            && viewed->isParentOf(&byokNameInput)
            && viewed->isParentOf(&byokPresetCombo)
            && viewed->isParentOf(&byokModelInput)
            && viewed->isParentOf(&byokBaseUrlInput)
            && viewed->isParentOf(&addByokBtn)
            && addByokLabel.getParentComponent() != this
            && addByokBtn.getParentComponent() != this;
    }

    bool isAddAcpInsideScrollContentForTest() const
    {
        const auto* viewed = viewport.getViewedComponent();
        if (viewed == nullptr)
            return false;
        return viewed->isParentOf(&addAcpLabel)
            && viewed->isParentOf(&addAcpCard)
            && viewed->isParentOf(&registryCombo)
            && viewed->isParentOf(&addRegistryBtn)
            && viewed->isParentOf(&acpNameInput)
            && viewed->isParentOf(&acpCmdInput)
            && viewed->isParentOf(&acpEnvInput)
            && viewed->isParentOf(&addAcpBtn)
            && addAcpLabel.getParentComponent() != this
            && addAcpBtn.getParentComponent() != this;
    }

    bool isCommercialPlanInProvidersTabForTest() const
    {
        const auto* viewed = viewport.getViewedComponent();
        if (viewed == nullptr)
            return false;
        return viewed->isParentOf(&commercialPlanHeader)
            && viewed->isParentOf(&commercialPlanCard)
            && commercialPlanHeader.isVisible()
            && commercialPlanCard.isVisible()
            && commercialPlanCard.hasAttachedControls();
    }

    void setCommercialPlanState(ApolloMonetization::PlanTier tier,
                                const juce::String& sponsorFeedUrl,
                                int64_t balanceMicroUsd)
    {
        commercialPlanCard.setCommercialPlanState(tier, sponsorFeedUrl, balanceMicroUsd);
    }

    ApolloMonetization::PlanTier getSelectedPlanTier() const { return commercialPlanCard.getSelectedPlanTier(); }
    juce::String getSponsorFeedUrlInput() const { return commercialPlanCard.getSponsorFeedUrlInput(); }
    juce::String getGatewayCreditsSummaryText() const { return commercialPlanCard.getGatewayCreditsSummaryText(); }
    void setPlanTierForTesting(ApolloMonetization::PlanTier tier) { commercialPlanCard.setPlanTierForTesting(tier); }
    void setSponsorFeedUrlForTesting(const juce::String& url) { commercialPlanCard.setSponsorFeedUrlForTesting(url); }
    void triggerSaveCommercialPlanForTesting() { commercialPlanCard.triggerSaveCommercialPlanForTesting(); }
    void setLicenseState(const ApolloMonetization::LicenseState& state) { commercialPlanCard.setLicenseState(state); }
    juce::String getLicenseKeyInput() const { return commercialPlanCard.getLicenseKeyInput(); }
    juce::String getLicenseStatusTextForTest() const { return commercialPlanCard.getLicenseStatusTextForTest(); }
    void setLicenseKeyInputForTesting(const juce::String& key) { commercialPlanCard.setLicenseKeyInputForTesting(key); }
    void triggerActivateLicenseForTesting() { commercialPlanCard.triggerActivateLicenseForTesting(); }
    void triggerDeactivateLicenseForTesting() { commercialPlanCard.triggerDeactivateLicenseForTesting(); }
    void setUpdateStatus(const juce::String& statusText,
                         bool updateAvailable,
                         const juce::String& latestVersion)
    {
        commercialPlanCard.setUpdateStatus(statusText, updateAvailable, latestVersion);
    }
    juce::String getUpdateStatusTextForTest() const { return commercialPlanCard.getUpdateStatusTextForTest(); }
    bool isInstallUpdateEnabledForTest() const { return commercialPlanCard.isInstallUpdateEnabledForTest(); }
    void triggerCheckForUpdatesForTesting() { commercialPlanCard.triggerCheckForUpdatesForTesting(); }
    void triggerInstallUpdateForTesting() { commercialPlanCard.triggerInstallUpdateForTesting(); }

    void triggerAsyncRelayoutForTest()
    {
        neuralStemsCard.resized();
        resized();
    }

    void refreshScrollPinAfterAsyncUpdate()
    {
        if (isPendingFocusNeuralStemsActive())
            pinViewportToNeuralStems();
    }

    void probeNeuralStems() { neuralStemsCard.triggerProbe(false); }
    void saveNeuralStemConfig() { neuralStemsCard.triggerSave(); }
    void updateNeuralStemProbeFromVar(const juce::var& probeVar) { neuralStemsCard.applyProbePayload(probeVar, true); }
    void refreshNeuralStemServerStatus() { neuralStemsCard.triggerServerStatus(false); }
    void updateNeuralStemServerStatusFromVar(const juce::var& statusVar) { neuralStemsCard.applyServerStatusPayload(statusVar); }
    juce::String getNeuralStemBackend() const { return neuralStemsCard.getBackendId(); }
    juce::String getNeuralStemEndpointUrl() const { return neuralStemsCard.getEndpointUrl(); }
    juce::String getNeuralStemModelId() const { return neuralStemsCard.getModelId(); }
    juce::String getNeuralStemStatusText() const { return neuralStemsCard.getStatusText(); }
    juce::String getNeuralStemLocalServerStatusText() const { return neuralStemsCard.getLocalGpuStatusText(); }
    int getNeuralStemIdleOffloadSeconds() const { return neuralStemsCard.getIdleOffloadSeconds(); }
    bool isEnableAndStartLocalGpuVisible() const { return neuralStemsCard.isEnableAndStartLocalGpuVisible(); }
    bool isNeuralStemAvailable() const { return neuralStemsCard.isAvailable(); }
    void setNeuralStemInputsForTesting(const juce::String& backend,
                                       const juce::String& endpointUrl,
                                       const juce::String& apiKey,
                                       const juce::String& modelId)
    {
        neuralStemsCard.setInputsForTesting(backend, endpointUrl, apiKey, modelId);
    }
    void triggerStartLocalStemServerForTesting() { neuralStemsCard.triggerStartLocal(); }
    void triggerOffloadStemVramForTesting() { neuralStemsCard.triggerOffloadVram(); }
    void triggerStopLocalStemServerForTesting() { neuralStemsCard.triggerStopLocal(); }
    void triggerExtendStemIdleForTesting(int extendSeconds) { neuralStemsCard.triggerExtendIdle(extendSeconds); }
    void setStemIdleOffloadSecondsForTesting(int seconds) { neuralStemsCard.setIdleOffloadPolicy(seconds); }
    void triggerEnableAndStartLocalGpuForTesting() { neuralStemsCard.triggerEnableAndStartLocalGpu(); }
    void stopNeuralStemStatusPolling() { neuralStemsCard.stopStatusPolling(); }
    bool isNeuralStemStatusPollingForTest() const { return neuralStemsCard.isStatusPolling(); }
    void triggerNeuralStemPollTickForTest() { neuralStemsCard.performStatusPollTick(); }

    void updateSettingsFromJson(const juce::var& parsed)
    {
        for (auto* c : rows)
            listContainer.removeChildComponent(c);
        rows.clear();
        rowHeights.clear();
        byokRowLookup.clear();
        acpRowLookup.clear();
        byokRowCount = 0;
        acpRowCount = 0;

        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        auto addHeader = [this](const juce::String& title) {
            auto* lbl = new juce::Label({}, title);
            lbl->setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
            lbl->setColour(juce::Label::textColourId, AppColours::accent);
            rows.add(lbl);
            rowHeights.push_back(22);
            listContainer.addAndMakeVisible(lbl);
        };

        std::vector<juce::var> byokItems;
        std::vector<juce::var> acpItems;
        bool usingProviderInstances = false;

        if (auto* arr = obj->getProperty("provider_instances").getArray())
        {
            usingProviderInstances = true;
            for (const auto& item : *arr)
            {
                if (auto* inst = item.getDynamicObject())
                {
                    const auto pid = inst->getProperty("provider_id").toString();
                    const auto driver = inst->getProperty("driver_kind").toString().toLowerCase();
                    if (pid == "apollo_local" || driver == "apollo_local")
                        continue;

                    const auto firstMethod = extractFirstAuthMethodId(inst->getProperty("auth_methods"));
                    if (pid.isNotEmpty() && firstMethod.isNotEmpty())
                        cachedAuthMethodIds[pid.toStdString()] = firstMethod;

                    if (driver == "byok_http")
                        byokItems.push_back(item);
                    else if (driver == "acp_stdio")
                        acpItems.push_back(item);
                }
            }
        }

        // Backward-compatible fallback if older server only sends acp_hosts
        if (!usingProviderInstances)
        {
            if (auto* arr = obj->getProperty("acp_hosts").getArray())
            {
                for (const auto& item : *arr)
                    acpItems.push_back(item);
            }
        }

        addHeader("BYOK API Keys (Direct HTTP / OS Credential Manager)");
        if (byokItems.empty())
        {
            auto* emptyLbl = new juce::Label({}, "No BYOK HTTP providers configured yet. Add one below or from the Registry.");
            emptyLbl->setFont(juce::Font(juce::FontOptions(11.5f)));
            emptyLbl->setColour(juce::Label::textColourId, AppColours::textSecondary);
            rows.add(emptyLbl);
            rowHeights.push_back(22);
            listContainer.addAndMakeVisible(emptyLbl);
        }
        else
        {
            for (const auto& item : byokItems)
            {
                if (auto* inst = item.getDynamicObject())
                {
                    const auto pid = inst->getProperty("provider_id").toString();
                    const auto name = inst->getProperty("display_name").toString();
                    const auto modelId = inst->getProperty("model_id").toString();
                    const auto authStatus = inst->getProperty("auth_status").toString().toLowerCase();
                    const bool enabled = inst->hasProperty("enabled") ? (bool)inst->getProperty("enabled") : true;
                    const bool requiresKey = inst->hasProperty("requires_api_key") ? (bool)inst->getProperty("requires_api_key") : true;
                    const bool hasKey = (bool)inst->getProperty("has_api_key");
                    const bool isCustom = (bool)inst->getProperty("custom");

                    auto* row = new ByokProviderRow(*this, owner, pid, name, modelId, authStatus, enabled, requiresKey, hasKey, isCustom);
                    if (isProbeInFlight(pid))
                        row->setTestInFlight(true);
                    rows.add(row);
                    rowHeights.push_back(62);
                    listContainer.addAndMakeVisible(row);
                    byokRowLookup[pid.toStdString()] = row;
                    ++byokRowCount;
                }
            }
        }

        addHeader("ACP Stdio CLI Hosts (Reuses Subscription CLI Login)");
        if (acpItems.empty())
        {
            auto* emptyLbl = new juce::Label({}, "No ACP CLI hosts configured. Add from Registry or define a custom ACP CLI below.");
            emptyLbl->setFont(juce::Font(juce::FontOptions(11.5f)));
            emptyLbl->setColour(juce::Label::textColourId, AppColours::textSecondary);
            rows.add(emptyLbl);
            rowHeights.push_back(22);
            listContainer.addAndMakeVisible(emptyLbl);
        }
        else
        {
            for (const auto& item : acpItems)
            {
                if (auto* inst = item.getDynamicObject())
                {
                    const bool isLegacyHost = !inst->hasProperty("provider_id");
                    const auto pid = isLegacyHost ? inst->getProperty("host_id").toString()
                                                  : inst->getProperty("provider_id").toString();
                    const auto name = inst->getProperty("display_name").toString();
                    const auto cmd = inst->getProperty("command").toString();
                    const auto authStatus = inst->getProperty("auth_status").toString().toLowerCase();
                    const bool enabled = inst->hasProperty("enabled") ? (bool)inst->getProperty("enabled") : true;
                    const bool isCustom = (bool)inst->getProperty("custom");

                    auto* row = new AcpProviderRow(*this, owner, pid, name, cmd, authStatus, enabled, isCustom, isLegacyHost);
                    if (isProbeInFlight(pid))
                        row->setTestInFlight(true);
                    if (isLoginInFlight(pid))
                        row->setLoginInFlight(true);
                    rows.add(row);
                    rowHeights.push_back(32);
                    listContainer.addAndMakeVisible(row);
                    acpRowLookup[pid.toStdString()] = row;
                    ++acpRowCount;
                }
            }
        }

        commercialPlanCard.updateFromSettingsJson(obj);

        if (obj->hasProperty("model_storage"))
            modelStorageCard.updateFromJson(obj->getProperty("model_storage"));
        if (obj->hasProperty("rsi"))
            rsiLocalModelsCard.updateFromRsiSettingsJson(obj->getProperty("rsi"));
        if (obj->hasProperty("rsi_model_status"))
            rsiLocalModelsCard.updateModelStatusFromVar(obj->getProperty("rsi_model_status"));
        else if (obj->hasProperty("model_registry"))
            rsiLocalModelsCard.updateModelStatusFromVar(obj->getProperty("model_registry"));

        resized();
    }

    void updateRegistryFromJson(const juce::var& parsed)
    {
        registryEntries.clear();
        registryCombo.clear(juce::dontSendNotification);

        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        if (auto* arr = obj->getProperty("entries").getArray())
        {
            int idx = 1;
            for (const auto& item : *arr)
            {
                if (auto* e = item.getDynamicObject())
                {
                    RegistryEntry entry;
                    entry.registryId = e->getProperty("registry_id").toString();
                    entry.displayName = e->getProperty("display_name").toString();
                    entry.driverKind = e->getProperty("driver_kind").toString();
                    entry.providerPreset = e->getProperty("provider_preset").toString();
                    entry.command = e->getProperty("command").toString();
                    entry.baseUrl = e->getProperty("base_url").toString();
                    entry.defaultModel = e->getProperty("default_model").toString();
                    entry.authHint = e->getProperty("auth_hint").toString();
                    entry.description = e->getProperty("description").toString();
                    entry.installed = (bool)e->getProperty("installed");
                    if (auto* argsArr = e->getProperty("args").getArray())
                    {
                        for (const auto& a : *argsArr)
                            entry.args.add(a.toString());
                    }

                    if (entry.registryId.isEmpty())
                        continue;

                    juce::String label = entry.displayName.isNotEmpty() ? entry.displayName : entry.registryId;
                    if (entry.driverKind == "byok_http")
                        label += " [BYOK]";
                    else if (entry.driverKind == "acp_stdio")
                        label += " [ACP]";
                    if (entry.installed)
                        label += " (Added)";

                    registryEntries.push_back(entry);
                    registryCombo.addItem(label, idx++);
                }
            }
        }

        if (!registryEntries.empty())
            registryCombo.setSelectedId(1, juce::dontSendNotification);
        else
            registryCombo.setTextWhenNothingSelected("No registry entries available");
    }

    void updateProbeResultFromJson(const juce::var& parsed)
    {
        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        const auto pid = obj->getProperty("provider_id").toString();
        const bool avail = (bool)obj->getProperty("available");
        const auto authStatus = obj->getProperty("auth_status").toString().toLowerCase();
        const auto detail = obj->getProperty("status_detail").toString();
        const int latencyMs = (int)obj->getProperty("latency_ms");

        const auto firstMethod = extractFirstAuthMethodId(obj->getProperty("auth_methods"));
        if (pid.isNotEmpty() && firstMethod.isNotEmpty())
            cachedAuthMethodIds[pid.toStdString()] = firstMethod;

        juce::String msg = "Probe " + (pid.isNotEmpty() ? pid : juce::String("provider"));
        if (authStatus.isNotEmpty())
            msg << " [" << authStatus << "]";
        if (detail.isNotEmpty())
            msg << ": " << detail;
        if (latencyMs > 0)
            msg << " (" << juce::String(latencyMs) << "ms)";

        juce::Colour colour = AppColours::textPrimary;
        if (avail && authStatus == "ready")
            colour = AppColours::success;
        else if (authStatus == "auth_required" || authStatus == "missing_key")
            colour = AppColours::warning;
        else if (!avail || authStatus == "error" || authStatus == "not_installed")
            colour = AppColours::error;

        setFeedbackMessage(msg, colour);

        inFlightProbeUntilMs.erase(pid.toStdString());
        if (inFlightProbeUntilMs.empty() && inFlightLoginUntilMs.empty())
            stopTimer();

        if (auto it = byokRowLookup.find(pid.toStdString()); it != byokRowLookup.end() && it->second != nullptr)
        {
            it->second->setTestInFlight(false);
            it->second->applyLiveStatus(authStatus, avail);
        }
        if (auto it = acpRowLookup.find(pid.toStdString()); it != acpRowLookup.end() && it->second != nullptr)
        {
            it->second->setTestInFlight(false);
            it->second->applyLiveStatus(authStatus, avail);
        }
    }

    void updateLoginResultFromJson(const juce::var& parsed)
    {
        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        const auto pid = obj->getProperty("provider_id").toString();
        const auto status = obj->getProperty("status").toString().toLowerCase();
        const auto message = obj->getProperty("message").toString();

        juce::String text = "Login " + (pid.isNotEmpty() ? pid : juce::String("provider"));
        if (status.isNotEmpty())
            text << " [" << status << "]";
        if (message.isNotEmpty())
            text << ": " << message;

        juce::Colour colour = AppColours::textPrimary;
        if (status == "authenticated" || status == "launched_terminal")
            colour = AppColours::success;
        else if (status == "needs_api_key")
            colour = AppColours::warning;
        else if (status == "error")
            colour = AppColours::error;

        setFeedbackMessage(text, colour);

        inFlightLoginUntilMs.erase(pid.toStdString());
        if (inFlightProbeUntilMs.empty() && inFlightLoginUntilMs.empty())
            stopTimer();

        if (auto it = acpRowLookup.find(pid.toStdString()); it != acpRowLookup.end() && it->second != nullptr)
            it->second->setLoginInFlight(false);
    }

    juce::String getPreferredAuthMethodId(const juce::String& providerId) const
    {
        auto it = cachedAuthMethodIds.find(providerId.toStdString());
        return it != cachedAuthMethodIds.end() ? it->second : juce::String();
    }

    void setFeedbackMessage(const juce::String& text, juce::Colour colour)
    {
        feedbackLabel.setText(text, juce::dontSendNotification);
        feedbackLabel.setColour(juce::Label::textColourId, colour);
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(10);

        // Compact 1-line OS Credential Manager footer hint & live feedback banner
        feedbackLabel.setBounds(b.removeFromBottom(22));
        b.removeFromBottom(4);

        const auto prevPos = viewport.getViewPosition();
        ScrollDetectingViewport::ScopedProgrammaticGuard scrollGuard(viewport);
        viewport.setBounds(b);

        const int rowW = juce::jmax(240, viewport.getWidth() - 18);
        const int cardW = rowW - 8;
        int y = 4;

        // (1) Apollo Plan, API Credits & Sponsors (unified top card)
        commercialPlanHeader.setBounds(4, y, cardW, 22);
        y += 26;

        const int planCardH = commercialPlanCard.getPreferredHeight();
        commercialPlanCard.setBounds(4, y, cardW, planCardH);
        y += planCardH + 10;

        // (2) BYOK API Keys & (3) ACP Stdio CLI Hosts
        for (int i = 0; i < rows.size(); ++i)
        {
            const int h = (i < (int)rowHeights.size()) ? rowHeights[(size_t)i] : 28;
            rows[i]->setBounds(4, y, cardW, h);
            y += h + 4;
        }

        if (!rows.isEmpty())
            y += 6;

        // (4) Local Model Storage & Tiers (External GGUF / Remote 26B)
        modelStorageHeader.setBounds(4, y, cardW, 22);
        y += 26;

        const int storageCardH = modelStorageCard.getPreferredHeight();
        modelStorageCard.setBounds(4, y, cardW, storageCardH);
        y += storageCardH + 10;

        // (4b) RSI & Local Models
        rsiLocalModelsHeader.setBounds(4, y, cardW, 22);
        y += 26;

        const int rsiCardH = rsiLocalModelsCard.getPreferredHeight();
        rsiLocalModelsCard.setBounds(4, y, cardW, rsiCardH);
        y += rsiCardH + 10;

        // (5) Neural Stems (including Local GPU Server controls)
        neuralStemsHeader.setBounds(4, y, cardW, 22);
        y += 26;

        const int stemCardH = neuralStemsCard.getPreferredHeight();
        neuralStemsCard.setBounds(4, y, cardW, stemCardH);
        y += stemCardH + 10;

        // (6) Add BYOK / Remote Model Instance (scrollable inside listContainer)
        addByokLabel.setBounds(4, y, cardW, 22);
        y += 26;

        const int byokCardH = 70;
        addByokCard.setBounds(4, y, cardW, byokCardH);
        {
            auto byokForm = addByokCard.getLocalBounds().reduced(8, 8);
            auto byokRow1 = byokForm.removeFromTop(24);
            const int byokNameW = juce::jmax(120, byokRow1.getWidth() * 34 / 100);
            const int presetW = juce::jmax(130, byokRow1.getWidth() * 34 / 100);
            byokNameInput.setBounds(byokRow1.removeFromLeft(byokNameW));
            byokRow1.removeFromLeft(5);
            byokPresetCombo.setBounds(byokRow1.removeFromLeft(presetW));
            byokRow1.removeFromLeft(5);
            byokModelInput.setBounds(byokRow1);
            byokForm.removeFromTop(6);
            auto byokRow2 = byokForm.removeFromTop(24);
            addByokBtn.setBounds(byokRow2.removeFromRight(84));
            byokRow2.removeFromRight(6);
            byokBaseUrlInput.setBounds(byokRow2);
        }
        y += byokCardH + 10;

        // (7) ACP Registry & Custom ACP Stdio Host (scrollable inside listContainer)
        addAcpLabel.setBounds(4, y, cardW, 22);
        y += 26;

        const int acpCardH = 70;
        addAcpCard.setBounds(4, y, cardW, acpCardH);
        {
            auto acpForm = addAcpCard.getLocalBounds().reduced(8, 8);
            auto regRow = acpForm.removeFromTop(24);
            addRegistryBtn.setBounds(regRow.removeFromRight(126));
            regRow.removeFromRight(6);
            registryCombo.setBounds(regRow);
            acpForm.removeFromTop(6);
            auto customAcpRow = acpForm.removeFromTop(24);
            addAcpBtn.setBounds(customAcpRow.removeFromRight(74));
            customAcpRow.removeFromRight(6);
            const int nameW = juce::jmax(100, customAcpRow.getWidth() * 26 / 100);
            const int cmdW = juce::jmax(130, customAcpRow.getWidth() * 39 / 100);
            acpNameInput.setBounds(customAcpRow.removeFromLeft(nameW));
            customAcpRow.removeFromLeft(5);
            acpCmdInput.setBounds(customAcpRow.removeFromLeft(cmdW));
            customAcpRow.removeFromLeft(5);
            acpEnvInput.setBounds(customAcpRow);
        }
        y += acpCardH + 6;

        const int contentH = juce::jmax(viewport.getHeight(), y + 6);
        listContainer.setSize(rowW, contentH);

        if (isPendingFocusNeuralStemsActive())
        {
            pinViewportToNeuralStems();
        }
        else if (viewport.getHeight() > 0)
        {
            const int maxX = juce::jmax(0, listContainer.getWidth() - viewport.getViewWidth());
            const int maxY = juce::jmax(0, listContainer.getHeight() - viewport.getViewHeight());
            viewport.setViewPositionProgrammatic(
                juce::jlimit(0, maxX, prevPos.x),
                juce::jlimit(0, maxY, prevPos.y));
        }
    }

private:
    class ScrollDetectingViewport : public juce::Viewport
    {
    public:
        struct ScopedProgrammaticGuard
        {
            explicit ScopedProgrammaticGuard(ScrollDetectingViewport& vp) noexcept
                : viewportRef(vp)
            {
                ++viewportRef.programmaticDepth;
            }

            ~ScopedProgrammaticGuard() noexcept
            {
                if (viewportRef.programmaticDepth > 0)
                    --viewportRef.programmaticDepth;
            }

        private:
            ScrollDetectingViewport& viewportRef;
            JUCE_DECLARE_NON_COPYABLE(ScopedProgrammaticGuard)
        };

        std::function<void()> onUserScroll;

        void visibleAreaChanged(const juce::Rectangle<int>& newVisibleArea) override
        {
            const auto newPos = newVisibleArea.getPosition();
            const bool posChanged = (newPos != lastSeenViewPos);
            lastSeenViewPos = newPos;
            juce::Viewport::visibleAreaChanged(newVisibleArea);
            if (programmaticDepth == 0 && posChanged && onUserScroll)
                onUserScroll();
        }

        void setViewPositionProgrammatic(int x, int y)
        {
            ScopedProgrammaticGuard guard(*this);
            setViewPosition(x, y);
        }

    private:
        int programmaticDepth = 0;
        juce::Point<int> lastSeenViewPos { 0, 0 };
    };

    bool isPendingFocusNeuralStemsActive()
    {
        if (!pendingFocusNeuralStems)
            return false;
        if (juce::Time::currentTimeMillis() > pendingFocusUntilMs)
        {
            pendingFocusNeuralStems = false;
            pendingFocusUntilMs = 0;
            return false;
        }
        return true;
    }

    void pinViewportToNeuralStems()
    {
        if (viewport.getHeight() <= 0)
            return;
        const int targetY = juce::jmax(0, neuralStemsHeader.getY() - 8);
        viewport.setViewPositionProgrammatic(0, targetY);
    }

    void scrollToNeuralStemsNow()
    {
        resized();
        pinViewportToNeuralStems();
    }
    struct RegistryEntry
    {
        juce::String registryId;
        juce::String displayName;
        juce::String driverKind;
        juce::String providerPreset;
        juce::String command;
        juce::StringArray args;
        juce::String baseUrl;
        juce::String defaultModel;
        juce::String authHint;
        juce::String description;
        bool installed = false;
    };

    class CardPanelFrame : public juce::Component
    {
    public:
        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::border.withAlpha(0.7f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
        }
    };

    class CommercialPlanCard : public juce::Component
    {
    public:
        CommercialPlanCard(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner)
            : tab(tabParent), owner(contentOwner)
        {
            planTierLabel.setText("Plan Tier:", juce::dontSendNotification);
            planTierLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            planTierLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(planTierLabel);

            planTierCombo.addItem(ApolloMonetization::planTierDisplayName(ApolloMonetization::PlanTier::Free), 1);
            planTierCombo.addItem(ApolloMonetization::planTierDisplayName(ApolloMonetization::PlanTier::Pro), 2);
            planTierCombo.addItem(ApolloMonetization::planTierDisplayName(ApolloMonetization::PlanTier::Studio), 3);
            planTierCombo.setSelectedId(1, juce::dontSendNotification);
            planTierCombo.onChange = [this]() { applyPlanTierSelection(); };
            addAndMakeVisible(planTierCombo);

            licenseKeyLabel.setText("License Key:", juce::dontSendNotification);
            licenseKeyLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            licenseKeyLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(licenseKeyLabel);

            styleEditor(licenseKeyEditor, "APOLLO-PRO-XXXX-XXXX-XXXX");
            licenseKeyEditor.onReturnKey = [this]() { triggerActivateLicense(); };
            addAndMakeVisible(licenseKeyEditor);

            styleButton(activateLicenseBtn, true);
            activateLicenseBtn.setTooltip("Activate Apollo Pro or Studio license key on this PC");
            activateLicenseBtn.onClick = [this]() { triggerActivateLicense(); };
            addAndMakeVisible(activateLicenseBtn);

            styleButton(deactivateLicenseBtn, false);
            deactivateLicenseBtn.setEnabled(false);
            deactivateLicenseBtn.setTooltip("Deactivate this PC seat and return to Apollo Free");
            deactivateLicenseBtn.onClick = [this]() { triggerDeactivateLicense(); };
            addAndMakeVisible(deactivateLicenseBtn);

            styleButton(upgradeBillingBtn, false);
            upgradeBillingBtn.setTooltip("View Apollo Pro & Founder plans at likulabs-apollo.pages.dev");
            upgradeBillingBtn.onClick = []() {
                juce::URL("https://likulabs-apollo.pages.dev/#pricing").launchInDefaultBrowser();
            };
            addAndMakeVisible(upgradeBillingBtn);

            licenseStatusLabel.setFont(juce::Font(juce::FontOptions(11.0f)));
            licenseStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            licenseStatusLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(licenseStatusLabel);

            creditsSummaryLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            creditsSummaryLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            creditsSummaryLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(creditsSummaryLabel);

            sponsorFeedLabel.setText("Sponsor Feed URL:", juce::dontSendNotification);
            sponsorFeedLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            sponsorFeedLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            addAndMakeVisible(sponsorFeedLabel);

            styleEditor(sponsorFeedInput, "https://... (optional; blank = built-in partner/house cards)");
            addAndMakeVisible(sponsorFeedInput);

            styleButton(applySponsorFeedBtn, false);
            applySponsorFeedBtn.onClick = [this]() { applySponsorFeedUrl(); };
            addAndMakeVisible(applySponsorFeedBtn);

            updateStatusLabel.setText(
                "Apollo v" + juce::String(ApolloUpdates::kCurrentAppVersion) + " - Up to date",
                juce::dontSendNotification);
            updateStatusLabel.setFont(juce::Font(juce::FontOptions(11.0f)));
            updateStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            updateStatusLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(updateStatusLabel);

            styleButton(checkUpdatesBtn, false);
            checkUpdatesBtn.setTooltip("Check Apollo update manifest for a newer verified release");
            checkUpdatesBtn.onClick = [this]() { triggerCheckForUpdates(); };
            addAndMakeVisible(checkUpdatesBtn);

            styleButton(installUpdateBtn, true);
            installUpdateBtn.setEnabled(false);
            installUpdateBtn.setTooltip("Download, verify SHA-256 checksum, and launch the Apollo upgrade installer");
            installUpdateBtn.onClick = [this]() { triggerInstallUpdate(); };
            addAndMakeVisible(installUpdateBtn);

            refreshLicenseStatusUi();
            refreshCreditsSummaryText();
        }

        void updateFromSettingsJson(juce::DynamicObject* obj)
        {
            if (obj == nullptr)
                return;

            if (auto* ent = obj->getProperty("entitlement").getDynamicObject())
            {
                const auto tier = ApolloMonetization::planTierFromString(
                    ent->getProperty("plan_tier").toString());
                setPlanTierSelectionInternal(tier);

                if (ent->hasProperty("credits_balance_microusd"))
                    creditsBalanceMicroUsd = juce::jmax<int64_t>(0, (int64_t)ent->getProperty("credits_balance_microusd"));

                if (auto* provArr = ent->getProperty("gateway_providers").getArray())
                {
                    juce::StringArray parsedProviders;
                    for (const auto& item : *provArr)
                    {
                        const auto provName = item.toString().trim();
                        if (provName.isNotEmpty())
                            parsedProviders.add(provName);
                    }
                    if (!parsedProviders.isEmpty())
                        gatewayProviders = parsedProviders;
                }
                refreshCreditsSummaryText();
            }

            if (auto* sf = obj->getProperty("sponsor_feed").getDynamicObject())
            {
                const auto feedUrl = sf->getProperty("feed_url").toString().trim();
                sponsorFeedInput.setText(feedUrl, juce::dontSendNotification);
            }

            if (obj->hasProperty("license") && obj->getProperty("license").isObject())
                setLicenseState(ApolloMonetization::licenseStateFromVar(obj->getProperty("license")));
        }

        void setCommercialPlanState(ApolloMonetization::PlanTier tier,
                                    const juce::String& sponsorFeedUrl,
                                    int64_t balanceMicroUsd)
        {
            setPlanTierSelectionInternal(tier);
            creditsBalanceMicroUsd = juce::jmax<int64_t>(0, balanceMicroUsd);
            const auto trimmedUrl = sponsorFeedUrl.trim();
            sponsorFeedInput.setText(
                ApolloMonetization::isSafeHttpsUrl(trimmedUrl) ? trimmedUrl : juce::String(),
                juce::dontSendNotification);
            refreshCreditsSummaryText();
        }

        void setLicenseState(const ApolloMonetization::LicenseState& state)
        {
            currentLicenseState = state;
            const auto statusNorm = ApolloMonetization::sanitizeLicenseStatus(state.status);
            const bool isEntitled = (state.planTier != ApolloMonetization::PlanTier::Free)
                                 && (statusNorm == "active" || statusNorm == "offline_grace");

            if (isEntitled)
                setPlanTierSelectionInternal(state.planTier);
            else
                setPlanTierSelectionInternal(ApolloMonetization::PlanTier::Free);

            refreshLicenseStatusUi();
        }

        juce::String getLicenseKeyInput() const
        {
            return licenseKeyEditor.getText().trim();
        }

        juce::String getLicenseStatusTextForTest() const
        {
            return licenseStatusLabel.getText();
        }

        void setLicenseKeyInputForTesting(const juce::String& key)
        {
            licenseKeyEditor.setText(key, juce::dontSendNotification);
        }

        void triggerActivateLicenseForTesting()
        {
            triggerActivateLicense();
        }

        void triggerDeactivateLicenseForTesting()
        {
            triggerDeactivateLicense();
        }

        void setUpdateStatus(const juce::String& statusText,
                             bool updateAvailable,
                             const juce::String& latestVersion)
        {
            const juce::String trimmedVersion = latestVersion.trim();

            juce::String displayText = statusText.trim();
            if (displayText.isEmpty())
            {
                if (updateAvailable && trimmedVersion.isNotEmpty())
                    displayText = "Update v" + trimmedVersion + " available";
                else if (updateAvailable)
                    displayText = "Update available";
                else
                    displayText = "Apollo v" + juce::String(ApolloUpdates::kCurrentAppVersion) + " - Up to date";
            }

            updateStatusLabel.setText(displayText, juce::dontSendNotification);
            updateStatusLabel.setColour(
                juce::Label::textColourId,
                updateAvailable ? AppColours::success : AppColours::textSecondary);
            installUpdateBtn.setEnabled(updateAvailable);
            if (updateAvailable && trimmedVersion.isNotEmpty())
            {
                installUpdateBtn.setTooltip(
                    "Download, verify SHA-256, and install Apollo v" + trimmedVersion);
            }
            else
            {
                installUpdateBtn.setTooltip(
                    "Download, verify SHA-256 checksum, and launch the Apollo upgrade installer");
            }
        }

        juce::String getUpdateStatusTextForTest() const
        {
            return updateStatusLabel.getText();
        }

        bool isInstallUpdateEnabledForTest() const
        {
            return installUpdateBtn.isEnabled();
        }

        void triggerCheckForUpdatesForTesting()
        {
            triggerCheckForUpdates();
        }

        void triggerInstallUpdateForTesting()
        {
            triggerInstallUpdate();
        }

        ApolloMonetization::PlanTier getSelectedPlanTier() const
        {
            const int sel = planTierCombo.getSelectedId();
            if (sel == 2)
                return ApolloMonetization::PlanTier::Pro;
            if (sel == 3)
                return ApolloMonetization::PlanTier::Studio;
            return ApolloMonetization::PlanTier::Free;
        }

        juce::String getSponsorFeedUrlInput() const
        {
            return sponsorFeedInput.getText().trim();
        }

        juce::String getGatewayCreditsSummaryText() const
        {
            return creditsSummaryLabel.getText();
        }

        void setPlanTierForTesting(ApolloMonetization::PlanTier tier)
        {
            setPlanTierSelectionInternal(tier);
            applyPlanTierSelection();
        }

        void setSponsorFeedUrlForTesting(const juce::String& url)
        {
            sponsorFeedInput.setText(url, juce::dontSendNotification);
        }

        void triggerSaveCommercialPlanForTesting()
        {
            applyPlanTierSelection();
            applySponsorFeedUrl();
        }

        bool hasAttachedControls() const
        {
            return isParentOf(&planTierLabel)
                && isParentOf(&planTierCombo)
                && isParentOf(&licenseKeyLabel)
                && isParentOf(&licenseKeyEditor)
                && isParentOf(&activateLicenseBtn)
                && isParentOf(&deactivateLicenseBtn)
                && isParentOf(&upgradeBillingBtn)
                && isParentOf(&licenseStatusLabel)
                && isParentOf(&creditsSummaryLabel)
                && isParentOf(&sponsorFeedLabel)
                && isParentOf(&sponsorFeedInput)
                && isParentOf(&applySponsorFeedBtn)
                && isParentOf(&updateStatusLabel)
                && isParentOf(&checkUpdatesBtn)
                && isParentOf(&installUpdateBtn)
                && planTierCombo.isVisible()
                && licenseKeyEditor.isVisible()
                && activateLicenseBtn.isVisible()
                && deactivateLicenseBtn.isVisible()
                && upgradeBillingBtn.isVisible()
                && licenseStatusLabel.isVisible()
                && creditsSummaryLabel.isVisible()
                && sponsorFeedInput.isVisible()
                && applySponsorFeedBtn.isVisible()
                && updateStatusLabel.isVisible()
                && checkUpdatesBtn.isVisible()
                && installUpdateBtn.isVisible();
        }

        int getPreferredHeight() const { return 178; }

        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::border.withAlpha(0.7f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(8, 8);
            const int labelW = 116;

            auto tierRow = r.removeFromTop(24);
            planTierLabel.setBounds(tierRow.removeFromLeft(labelW));
            tierRow.removeFromLeft(6);
            planTierCombo.setBounds(tierRow);
            r.removeFromTop(6);

            auto licenseRow = r.removeFromTop(24);
            licenseKeyLabel.setBounds(licenseRow.removeFromLeft(labelW));
            licenseRow.removeFromLeft(6);
            upgradeBillingBtn.setBounds(licenseRow.removeFromRight(68));
            licenseRow.removeFromRight(5);
            deactivateLicenseBtn.setBounds(licenseRow.removeFromRight(96));
            licenseRow.removeFromRight(5);
            activateLicenseBtn.setBounds(licenseRow.removeFromRight(68));
            licenseRow.removeFromRight(6);
            licenseKeyEditor.setBounds(licenseRow);
            r.removeFromTop(4);

            licenseStatusLabel.setBounds(r.removeFromTop(18));
            r.removeFromTop(6);

            creditsSummaryLabel.setBounds(r.removeFromTop(20));
            r.removeFromTop(6);

            auto feedRow = r.removeFromTop(24);
            sponsorFeedLabel.setBounds(feedRow.removeFromLeft(labelW));
            feedRow.removeFromLeft(6);
            applySponsorFeedBtn.setBounds(feedRow.removeFromRight(68));
            feedRow.removeFromRight(6);
            sponsorFeedInput.setBounds(feedRow);
            r.removeFromTop(6);

            auto updateRow = r.removeFromTop(24);
            installUpdateBtn.setBounds(updateRow.removeFromRight(106));
            updateRow.removeFromRight(5);
            checkUpdatesBtn.setBounds(updateRow.removeFromRight(106));
            updateRow.removeFromRight(6);
            updateStatusLabel.setBounds(updateRow);
        }

    private:
        static juce::String formatGatewayProviderDisplayName(const juce::String& id)
        {
            const auto low = id.trim().toLowerCase();
            if (low == "openai")    return "OpenAI";
            if (low == "anthropic") return "Anthropic";
            if (low == "xai")       return "xAI";
            if (low == "google")    return "Google";
            return id.trim();
        }

        void setPlanTierSelectionInternal(ApolloMonetization::PlanTier tier)
        {
            int id = 1;
            if (tier == ApolloMonetization::PlanTier::Pro)
                id = 2;
            else if (tier == ApolloMonetization::PlanTier::Studio)
                id = 3;
            planTierCombo.setSelectedId(id, juce::dontSendNotification);
        }

        void refreshLicenseStatusUi()
        {
            const auto statusNorm = ApolloMonetization::sanitizeLicenseStatus(currentLicenseState.status);
            const bool isEntitled = (currentLicenseState.planTier != ApolloMonetization::PlanTier::Free)
                                 && (statusNorm == "active" || statusNorm == "offline_grace");

            deactivateLicenseBtn.setEnabled(isEntitled);

            if (isEntitled)
            {
                const juce::String tierName = (currentLicenseState.planTier == ApolloMonetization::PlanTier::Studio)
                    ? juce::String("Studio")
                    : juce::String("Pro");
                const juce::String billingNorm = ApolloMonetization::sanitizeBillingType(currentLicenseState.billingType);
                const juce::String billingLabel = ApolloMonetization::billingTypeDisplayName(billingNorm);

                const int64_t nowSec = static_cast<int64_t>(juce::Time::currentTimeMillis() / 1000);
                int graceDays = ApolloMonetization::getOfflineGraceRemainingDays(currentLicenseState, nowSec);
                if (graceDays == 0 && currentLicenseState.offlineGraceUntilEpochSec > 0)
                {
                    if (currentLicenseState.lastVerifiedEpochSec > 0
                        && currentLicenseState.offlineGraceUntilEpochSec > currentLicenseState.lastVerifiedEpochSec)
                    {
                        graceDays = ApolloMonetization::getOfflineGraceRemainingDays(
                            currentLicenseState, currentLicenseState.lastVerifiedEpochSec);
                    }
                    else if (currentLicenseState.issuedAtEpochSec > 0
                             && currentLicenseState.offlineGraceUntilEpochSec > currentLicenseState.issuedAtEpochSec)
                    {
                        graceDays = ApolloMonetization::getOfflineGraceRemainingDays(
                            currentLicenseState, currentLicenseState.issuedAtEpochSec);
                    }
                }

                juce::String statusText;
                statusText << ((statusNorm == "offline_grace") ? "Offline Grace: " : "Active: ")
                           << tierName;
                if (billingNorm != "free")
                    statusText << " (" << billingLabel << ")";
                statusText << " | Devices " << juce::jmax(0, currentLicenseState.activeDevices)
                           << "/" << juce::jmax(1, currentLicenseState.maxDevices)
                           << " | Offline grace: " << graceDays << "d";

                licenseStatusLabel.setText(statusText, juce::dontSendNotification);
                licenseStatusLabel.setColour(
                    juce::Label::textColourId,
                    (statusNorm == "offline_grace") ? AppColours::info : AppColours::success);

                if (currentLicenseState.licenseKey.isNotEmpty())
                {
                    licenseKeyEditor.setTextToShowWhenEmpty(
                        currentLicenseState.maskLicenseKey(),
                        AppColours::textSecondary.withAlpha(0.75f));
                }
            }
            else if (statusNorm == "revoked")
            {
                licenseKeyEditor.setTextToShowWhenEmpty(
                    "APOLLO-PRO-XXXX-XXXX-XXXX",
                    AppColours::textSecondary.withAlpha(0.75f));
                licenseStatusLabel.setText("License revoked - reverted to Free Tier", juce::dontSendNotification);
                licenseStatusLabel.setColour(juce::Label::textColourId, AppColours::error);
            }
            else if (statusNorm == "expired")
            {
                licenseKeyEditor.setTextToShowWhenEmpty(
                    "APOLLO-PRO-XXXX-XXXX-XXXX",
                    AppColours::textSecondary.withAlpha(0.75f));
                licenseStatusLabel.setText(
                    "Offline grace expired - reconnect online or enter a License Key",
                    juce::dontSendNotification);
                licenseStatusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else
            {
                licenseKeyEditor.setTextToShowWhenEmpty(
                    "APOLLO-PRO-XXXX-XXXX-XXXX",
                    AppColours::textSecondary.withAlpha(0.75f));
                licenseStatusLabel.setText(
                    "Free Tier - enter a License Key to unlock Pro (3 devices, 30d offline)",
                    juce::dontSendNotification);
                licenseStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            }
        }

        void triggerActivateLicense()
        {
            const juce::String rawKey = licenseKeyEditor.getText().trim();
            if (rawKey.isEmpty())
            {
                licenseKeyEditor.setColour(juce::TextEditor::outlineColourId, AppColours::warning);
                licenseKeyEditor.repaint();
                tab.setFeedbackMessage("Enter an Apollo license key to activate.", AppColours::warning);
                return;
            }

            if (!ApolloMonetization::isValidLicenseKeyFormat(rawKey))
            {
                licenseKeyEditor.setColour(juce::TextEditor::outlineColourId, AppColours::error);
                licenseKeyEditor.repaint();
                tab.setFeedbackMessage(
                    "Invalid license key format. Expected APOLLO-PRO-XXXX-XXXX-XXXX.",
                    AppColours::warning);
                return;
            }

            const juce::String normKey = ApolloMonetization::normalizeLicenseKey(rawKey);
            licenseKeyEditor.setColour(juce::TextEditor::outlineColourId, AppColours::border);
            licenseKeyEditor.repaint();
            tab.setFeedbackMessage(
                "Activating license key " + ApolloMonetization::maskLicenseKey(normKey) + "...",
                AppColours::textSecondary);

            if (owner.onLicenseActivateRequested)
                owner.onLicenseActivateRequested(normKey);
        }

        void triggerDeactivateLicense()
        {
            tab.setFeedbackMessage("Deactivating Apollo license on this PC...", AppColours::textSecondary);
            if (owner.onLicenseDeactivateRequested)
                owner.onLicenseDeactivateRequested();
        }

        void triggerCheckForUpdates()
        {
            tab.setFeedbackMessage("Checking for Apollo updates...", AppColours::textSecondary);
            if (owner.onCheckForUpdatesRequested)
                owner.onCheckForUpdatesRequested();
        }

        void triggerInstallUpdate()
        {
            if (!installUpdateBtn.isEnabled())
                return;
            tab.setFeedbackMessage("Downloading and verifying Apollo update...", AppColours::textSecondary);
            if (owner.onInstallUpdateRequested)
                owner.onInstallUpdateRequested();
        }

        void refreshCreditsSummaryText()
        {
            juce::StringArray prettyProviders;
            for (const auto& prov : gatewayProviders)
            {
                const auto formatted = formatGatewayProviderDisplayName(prov);
                if (formatted.isNotEmpty())
                    prettyProviders.add(formatted);
            }
            if (prettyProviders.isEmpty())
                prettyProviders = { "OpenAI", "Anthropic", "xAI", "Google" };

            const double balanceUsd = static_cast<double>(creditsBalanceMicroUsd) / 1000000.0;
            juce::String summary;
            summary << prettyProviders.joinIntoString(", ")
                    << " - Balance: $" << juce::String(balanceUsd, 2)
                    << " (Pre-Release Preview)";
            creditsSummaryLabel.setText(summary, juce::dontSendNotification);
        }

        void applyPlanTierSelection()
        {
            const auto tier = getSelectedPlanTier();
            const bool sponsorsEnabled = (tier == ApolloMonetization::PlanTier::Free);

            juce::DynamicObject::Ptr ent = new juce::DynamicObject();
            ent->setProperty("plan_tier", ApolloMonetization::planTierToString(tier));
            ent->setProperty("sponsors_enabled", sponsorsEnabled);

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("entitlement", juce::var(ent.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            if (owner.onPlanTierChanged)
                owner.onPlanTierChanged(tier);

            tab.setFeedbackMessage(
                "Updated Apollo plan tier: " + ApolloMonetization::planTierDisplayName(tier),
                AppColours::success);
        }

        void applySponsorFeedUrl()
        {
            const auto rawUrl = sponsorFeedInput.getText().trim();
            if (rawUrl.isNotEmpty() && !ApolloMonetization::isSafeHttpsUrl(rawUrl))
            {
                sponsorFeedInput.setColour(juce::TextEditor::outlineColourId, AppColours::error);
                sponsorFeedInput.repaint();
                tab.setFeedbackMessage("Sponsor Feed URL must use https://", AppColours::warning);
                return;
            }

            sponsorFeedInput.setColour(juce::TextEditor::outlineColourId, AppColours::border);
            sponsorFeedInput.repaint();

            juce::DynamicObject::Ptr sf = new juce::DynamicObject();
            sf->setProperty("feed_url", rawUrl);

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("sponsor_feed", juce::var(sf.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            if (owner.onSponsorFeedUrlChanged)
                owner.onSponsorFeedUrlChanged(rawUrl);

            tab.setFeedbackMessage(
                rawUrl.isNotEmpty()
                    ? "Applied sponsor feed URL."
                    : "Cleared sponsor feed URL (using built-in cards).",
                AppColours::success);
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;
        juce::Label planTierLabel;
        juce::ComboBox planTierCombo;
        juce::Label licenseKeyLabel;
        juce::TextEditor licenseKeyEditor;
        juce::TextButton activateLicenseBtn { "Activate" };
        juce::TextButton deactivateLicenseBtn { "Deactivate PC" };
        juce::TextButton upgradeBillingBtn { "Upgrade" };
        juce::Label licenseStatusLabel;
        juce::Label creditsSummaryLabel;
        juce::Label sponsorFeedLabel;
        juce::TextEditor sponsorFeedInput;
        juce::TextButton applySponsorFeedBtn { "Apply" };
        juce::Label updateStatusLabel;
        juce::TextButton checkUpdatesBtn { "Check Updates" };
        juce::TextButton installUpdateBtn { "Install Update" };
        ApolloMonetization::LicenseState currentLicenseState;
        int64_t creditsBalanceMicroUsd = 0;
        juce::StringArray gatewayProviders { "openai", "anthropic", "xai", "google" };
    };

    class ByokProviderRow : public juce::Component
    {
    public:
        ByokProviderRow(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner,
                        const juce::String& id, const juce::String& name, const juce::String& modelId,
                        const juce::String& authStatus, bool enabled, bool reqKey, bool hasKey, bool removable)
            : tab(tabParent), owner(contentOwner), providerId(id), displayName(name),
              requiresApiKey(reqKey), hasApiKey(hasKey), canRemove(removable)
        {
            juce::String title = displayName.isNotEmpty() ? displayName : providerId;
            if (modelId.isNotEmpty())
                title += " (" + modelId + ")";
            toggle.setButtonText(title);
            toggle.setToggleState(enabled, juce::dontSendNotification);
            toggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            toggle.onClick = [this]() {
                juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
                tObj->setProperty("provider_id", providerId);
                tObj->setProperty("enabled", toggle.getToggleState());
                juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                patch->setProperty("toggle_provider_instance", juce::var(tObj.get()));
                if (owner.onUpdateSettings)
                    owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            };
            addAndMakeVisible(toggle);

            statusLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            statusLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(statusLabel);
            refreshBadge(authStatus, enabled);

            if (canRemove)
            {
                styleButton(removeBtn, false);
                removeBtn.onClick = [this]() {
                    juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                    patch->setProperty("remove_provider_instance", providerId);
                    if (owner.onUpdateSettings)
                        owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                };
                addAndMakeVisible(removeBtn);
            }

            // Masked API key editor - NEVER pre-filled or persisted in JUCE settings
            keyInput.setPasswordCharacter('*');
            styleEditor(keyInput, hasApiKey
                ? "Key saved in OS Credential Manager (enter new to replace)"
                : "Paste API key (stored in OS Credential Manager)");
            addAndMakeVisible(keyInput);

            styleButton(saveKeyBtn, true);
            saveKeyBtn.onClick = [this]() {
                const auto secretKey = keyInput.getText().trim();
                if (secretKey.isEmpty())
                    return;
                keyInput.clear();
                tab.setFeedbackMessage("Saving API key for " + displayName + "...", AppColours::textSecondary);
                if (owner.onSetProviderKey)
                    owner.onSetProviderKey(providerId, secretKey);
            };
            addAndMakeVisible(saveKeyBtn);

            styleButton(clearKeyBtn, false);
            clearKeyBtn.setEnabled(hasApiKey);
            clearKeyBtn.onClick = [this]() {
                keyInput.clear();
                tab.setFeedbackMessage("Clearing API key for " + displayName + "...", AppColours::textSecondary);
                if (owner.onDeleteProviderKey)
                    owner.onDeleteProviderKey(providerId);
            };
            addAndMakeVisible(clearKeyBtn);

            styleButton(testBtn, false);
            testBtn.onClick = [this]() { triggerTestAction(); };
            addAndMakeVisible(testBtn);
        }

        bool triggerTestAction()
        {
            if (tab.isProbeInFlight(providerId))
                return false;
            tab.markProbeInFlight(providerId);
            setTestInFlight(true);
            tab.setFeedbackMessage("Testing " + displayName + "...", AppColours::textSecondary);
            if (owner.onProbeProvider)
                owner.onProbeProvider(providerId);
            return true;
        }

        void setTestInFlight(bool inFlight)
        {
            testBtn.setEnabled(!inFlight);
            testBtn.setButtonText(inFlight ? "Testing..." : "Test");
        }

        juce::String getTestButtonText() const { return testBtn.getButtonText(); }

        void applyLiveStatus(const juce::String& authStatus, bool available)
        {
            if (authStatus == "ready" && available)
            {
                statusLabel.setText(hasApiKey ? "[Key Saved | Ready]" : "[Ready]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::success);
            }
            else if (authStatus == "missing_key")
            {
                statusLabel.setText("[Missing Key]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else if (authStatus == "auth_required")
            {
                statusLabel.setText("[Auth Failed]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else if (authStatus == "error")
            {
                statusLabel.setText("[Error]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::error);
            }
        }

        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::border.withAlpha(0.7f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(6, 4);
            auto top = r.removeFromTop(24);
            if (canRemove)
            {
                removeBtn.setBounds(top.removeFromRight(62).reduced(0, 1));
                top.removeFromRight(6);
            }
            statusLabel.setBounds(top.removeFromRight(124));
            top.removeFromRight(6);
            toggle.setBounds(top);

            r.removeFromTop(4);
            auto bottom = r.removeFromTop(24);
            testBtn.setBounds(bottom.removeFromRight(68));
            bottom.removeFromRight(4);
            clearKeyBtn.setBounds(bottom.removeFromRight(68));
            bottom.removeFromRight(4);
            saveKeyBtn.setBounds(bottom.removeFromRight(68));
            bottom.removeFromRight(6);
            keyInput.setBounds(bottom);
        }

    private:
        void refreshBadge(const juce::String& authStatus, bool enabled)
        {
            if (!enabled || authStatus == "disabled")
            {
                statusLabel.setText("[Disabled]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            }
            else if (hasApiKey)
            {
                statusLabel.setText("[Key Saved]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::success);
            }
            else if (requiresApiKey || authStatus == "missing_key")
            {
                statusLabel.setText("[Missing Key]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else
            {
                statusLabel.setText("[Key Optional]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::success);
            }
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;
        juce::String providerId;
        juce::String displayName;
        bool requiresApiKey = true;
        bool hasApiKey = false;
        bool canRemove = false;

        juce::ToggleButton toggle;
        juce::Label statusLabel;
        juce::TextEditor keyInput;
        juce::TextButton saveKeyBtn { "Save Key" };
        juce::TextButton clearKeyBtn { "Clear Key" };
        juce::TextButton testBtn { "Test" };
        juce::TextButton removeBtn { "Remove" };
    };

    class AcpProviderRow : public juce::Component
    {
    public:
        AcpProviderRow(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner,
                       const juce::String& id, const juce::String& name, const juce::String& cmd,
                       const juce::String& authStatus, bool enabled, bool removable, bool legacyHost)
            : tab(tabParent), owner(contentOwner), providerId(id), displayName(name),
              canRemove(removable), isLegacyAcpHost(legacyHost)
        {
            juce::String title = displayName.isNotEmpty() ? displayName : providerId;
            if (cmd.isNotEmpty())
                title += "  [" + cmd + "]";
            toggle.setButtonText(title);
            toggle.setToggleState(enabled, juce::dontSendNotification);
            toggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            toggle.onClick = [this]() {
                juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
                juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                if (isLegacyAcpHost)
                {
                    tObj->setProperty("host_id", providerId);
                    tObj->setProperty("enabled", toggle.getToggleState());
                    patch->setProperty("toggle_acp_host", juce::var(tObj.get()));
                }
                else
                {
                    tObj->setProperty("provider_id", providerId);
                    tObj->setProperty("enabled", toggle.getToggleState());
                    patch->setProperty("toggle_provider_instance", juce::var(tObj.get()));
                }
                if (owner.onUpdateSettings)
                    owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            };
            addAndMakeVisible(toggle);

            statusLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            statusLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(statusLabel);
            applyStatusBadge(authStatus, enabled);

            styleButton(testBtn, false);
            testBtn.onClick = [this]() { triggerTestAction(); };
            addAndMakeVisible(testBtn);

            styleButton(signInBtn, true);
            signInBtn.onClick = [this]() { triggerLoginAction(); };
            addAndMakeVisible(signInBtn);

            if (canRemove)
            {
                styleButton(removeBtn, false);
                removeBtn.onClick = [this]() {
                    juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                    patch->setProperty(isLegacyAcpHost ? "remove_acp_host" : "remove_provider_instance", providerId);
                    if (owner.onUpdateSettings)
                        owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                };
                addAndMakeVisible(removeBtn);
            }
        }

        bool triggerTestAction()
        {
            if (tab.isProbeInFlight(providerId))
                return false;
            tab.markProbeInFlight(providerId);
            setTestInFlight(true);
            tab.setFeedbackMessage("Probing " + displayName + "...", AppColours::textSecondary);
            if (owner.onProbeProvider)
                owner.onProbeProvider(providerId);
            return true;
        }

        bool triggerLoginAction()
        {
            if (tab.isLoginInFlight(providerId))
                return false;
            tab.markLoginInFlight(providerId);
            setLoginInFlight(true);
            const auto methodId = tab.getPreferredAuthMethodId(providerId);
            tab.setFeedbackMessage("Launching Sign In for " + displayName + "...", AppColours::textSecondary);
            if (owner.onLoginProvider)
                owner.onLoginProvider(providerId, methodId);
            return true;
        }

        void setTestInFlight(bool inFlight)
        {
            testBtn.setEnabled(!inFlight);
            testBtn.setButtonText(inFlight ? "Testing..." : "Test");
        }

        void setLoginInFlight(bool inFlight)
        {
            signInBtn.setEnabled(!inFlight);
            signInBtn.setButtonText(inFlight ? "Opening..." : "Sign In");
        }

        juce::String getTestButtonText() const { return testBtn.getButtonText(); }
        juce::String getSignInButtonText() const { return signInBtn.getButtonText(); }

        void applyLiveStatus(const juce::String& authStatus, bool available)
        {
            if (authStatus == "ready" && available)
            {
                statusLabel.setText("[Ready]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::success);
            }
            else if (authStatus == "auth_required")
            {
                statusLabel.setText("[Sign In]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else if (authStatus == "not_installed")
            {
                statusLabel.setText("[Not Installed]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::error);
            }
            else if (authStatus == "error")
            {
                statusLabel.setText("[Error]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::error);
            }
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(2, 2);
            if (canRemove)
            {
                removeBtn.setBounds(r.removeFromRight(62));
                r.removeFromRight(4);
            }
            signInBtn.setBounds(r.removeFromRight(74));
            r.removeFromRight(4);
            testBtn.setBounds(r.removeFromRight(68));
            r.removeFromRight(6);
            statusLabel.setBounds(r.removeFromRight(88));
            r.removeFromRight(6);
            toggle.setBounds(r);
        }

    private:
        void applyStatusBadge(const juce::String& authStatus, bool enabled)
        {
            if (!enabled || authStatus == "disabled")
            {
                statusLabel.setText("[Disabled]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            }
            else if (authStatus == "ready")
            {
                statusLabel.setText("[Ready]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::success);
            }
            else if (authStatus == "auth_required")
            {
                statusLabel.setText("[Sign In]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::warning);
            }
            else if (authStatus == "not_installed")
            {
                statusLabel.setText("[Not Installed]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::error);
            }
            else
            {
                statusLabel.setText("[Setup]", juce::dontSendNotification);
                statusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            }
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;
        juce::String providerId;
        juce::String displayName;
        bool canRemove = false;
        bool isLegacyAcpHost = false;

        juce::ToggleButton toggle;
        juce::Label statusLabel;
        juce::TextButton testBtn { "Test" };
        juce::TextButton signInBtn { "Sign In" };
        juce::TextButton removeBtn { "Remove" };
    };

    class ModelStorageCard : public juce::Component
    {
    public:
        struct TierEntry
        {
            juce::String tierId;
            juce::String label;
            bool available = false;
        };

        struct DiscoveredModelEntry
        {
            juce::String filename;
            juce::String path;
            double sizeMb = 0.0;
            juce::String tier;
            bool active = false;
        };

        ModelStorageCard(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner)
            : tab(tabParent), owner(contentOwner)
        {
            tierLabel.setText("Active Tier:", juce::dontSendNotification);
            tierLabel.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
            tierLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(tierLabel);

            tierCombo.onChange = [this]() {
                updateRemoteFieldsVisibility(true);
            };
            addAndMakeVisible(tierCombo);

            modelsDirLabel.setText("Models Folder:", juce::dontSendNotification);
            modelsDirLabel.setFont(juce::Font(juce::FontOptions(12.0f)));
            modelsDirLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(modelsDirLabel);

            styleEditor(modelsDirInput, "External GGUF folder (e.g. D:\\ApolloModels)");
            addAndMakeVisible(modelsDirInput);

            styleButton(browseBtn, false);
            browseBtn.onClick = [this]() { browseForModelsDir(); };
            addAndMakeVisible(browseBtn);

            remoteLabel.setText("Remote 26B:", juce::dontSendNotification);
            remoteLabel.setFont(juce::Font(juce::FontOptions(12.0f)));
            remoteLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addChildComponent(remoteLabel);

            styleEditor(remoteEndpointInput, "Remote Endpoint URL (e.g. http://127.0.0.1:8080/v1)");
            addChildComponent(remoteEndpointInput);

            styleEditor(remoteModelIdInput, "Remote Model ID (e.g. gemma-4-26b-it)");
            addChildComponent(remoteModelIdInput);

            statusSummaryLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            statusSummaryLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            statusSummaryLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(statusSummaryLabel);

            styleButton(saveBtn, true);
            saveBtn.onClick = [this]() { saveModelStorage(); };
            addAndMakeVisible(saveBtn);

            discoveredModelsLabel.setFont(juce::Font(juce::FontOptions(11.0f)));
            discoveredModelsLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            discoveredModelsLabel.setJustificationType(juce::Justification::topLeft);
            discoveredModelsLabel.setMinimumHorizontalScale(0.95f);
            addAndMakeVisible(discoveredModelsLabel);

            populateDefaultTiers();
            refreshSummaryLabels();
            updateRemoteFieldsVisibility(false);
        }

        void updateFromJson(const juce::var& msVar)
        {
            auto* ms = msVar.getDynamicObject();
            if (!ms)
                return;

            auto getStr = [ms](const char* key) -> juce::String {
                if (!ms->hasProperty(key))
                    return {};
                const auto v = ms->getProperty(key);
                return (v.isVoid() || v.isUndefined()) ? juce::String() : v.toString();
            };

            const juce::String modelsDir = getStr("models_dir");
            const juce::String activeTier = getStr("active_tier").trim();
            const juce::String remoteEndpoint = getStr("remote_endpoint");
            const juce::String remoteModelId = getStr("remote_model_id");

            totalLocalModelsMb = ms->hasProperty("total_local_models_mb")
                ? (double)ms->getProperty("total_local_models_mb")
                : 0.0;
            vramHintMb = ms->hasProperty("vram_hint_mb")
                ? (int)ms->getProperty("vram_hint_mb")
                : 0;

            std::vector<TierEntry> incomingTiers;
            if (auto* arr = ms->getProperty("tiers").getArray())
            {
                for (const auto& item : *arr)
                {
                    if (auto* t = item.getDynamicObject())
                    {
                        const auto tid = t->getProperty("tier_id").toString().trim();
                        if (tid.isEmpty())
                            continue;
                        TierEntry entry;
                        entry.tierId = tid;
                        entry.label = t->getProperty("label").toString().trim();
                        if (entry.label.isEmpty())
                            entry.label = defaultLabelForTier(tid);
                        entry.available = (bool)t->getProperty("available");
                        incomingTiers.push_back(entry);
                    }
                }
            }

            if (!incomingTiers.empty())
                applyTierEntries(incomingTiers);
            else if (tierEntries.empty())
                populateDefaultTiers();

            selectTierById(activeTier.isNotEmpty() ? activeTier : juce::String("local_e4b"));

            modelsDirInput.setText(modelsDir, juce::dontSendNotification);
            remoteEndpointInput.setText(remoteEndpoint, juce::dontSendNotification);
            remoteModelIdInput.setText(remoteModelId, juce::dontSendNotification);

            discoveredModels.clear();
            if (auto* arr = ms->getProperty("discovered_models").getArray())
            {
                for (const auto& item : *arr)
                {
                    if (auto* m = item.getDynamicObject())
                    {
                        DiscoveredModelEntry entry;
                        entry.filename = m->getProperty("filename").toString().trim();
                        entry.path = m->getProperty("path").toString().trim();
                        if (entry.filename.isEmpty() && entry.path.isNotEmpty())
                            entry.filename = juce::File(entry.path).getFileName();
                        entry.sizeMb = m->hasProperty("size_mb") ? (double)m->getProperty("size_mb") : 0.0;
                        entry.tier = m->getProperty("tier").toString().trim();
                        entry.active = (bool)m->getProperty("active");
                        if (entry.filename.isNotEmpty())
                            discoveredModels.push_back(entry);
                    }
                }
            }

            refreshSummaryLabels();
            updateRemoteFieldsVisibility(false);
            resized();
        }

        void saveModelStorage()
        {
            const auto tierId = getActiveTierId();
            juce::DynamicObject::Ptr msObj = new juce::DynamicObject();
            msObj->setProperty("models_dir", modelsDirInput.getText().trim());
            msObj->setProperty("active_tier", tierId);
            msObj->setProperty("remote_endpoint", remoteEndpointInput.getText().trim());
            msObj->setProperty("remote_model_id", remoteModelIdInput.getText().trim());

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("update_model_storage", juce::var(msObj.get()));

            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));

            tab.setFeedbackMessage("Saved model storage settings (tier: " + tierId + ").", AppColours::success);
        }

        void setInputsForTesting(const juce::String& modelsDir,
                                 const juce::String& activeTier,
                                 const juce::String& remoteEndpoint,
                                 const juce::String& remoteModelId)
        {
            modelsDirInput.setText(modelsDir, juce::dontSendNotification);
            remoteEndpointInput.setText(remoteEndpoint, juce::dontSendNotification);
            remoteModelIdInput.setText(remoteModelId, juce::dontSendNotification);
            selectTierById(activeTier);
            updateRemoteFieldsVisibility(true);
        }

        juce::String getModelsDir() const { return modelsDirInput.getText().trim(); }
        juce::String getRemoteEndpoint() const { return remoteEndpointInput.getText().trim(); }
        juce::String getRemoteModelId() const { return remoteModelIdInput.getText().trim(); }
        juce::String getStatusSummaryText() const { return statusSummaryLabel.getText(); }
        juce::String getDiscoveredSummaryText() const { return discoveredModelsLabel.getText(); }
        int getDiscoveredCount() const { return (int)discoveredModels.size(); }
        int getTierCount() const { return (int)tierEntries.size(); }

        bool isRemoteConfigVisible() const
        {
            return remoteEndpointInput.isVisible() && remoteEndpointInput.isEnabled()
                && remoteModelIdInput.isVisible() && remoteModelIdInput.isEnabled();
        }

        juce::String getActiveTierId() const
        {
            const int idx = tierCombo.getSelectedItemIndex();
            if (idx >= 0 && idx < (int)tierEntries.size())
                return tierEntries[(size_t)idx].tierId;
            return "local_e4b";
        }

        int getPreferredHeight() const
        {
            const bool isRemote = (getActiveTierId() == "remote_http");
            return isRemote ? 164 : 134;
        }

        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::border.withAlpha(0.7f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(8, 8);
            const int labelW = 96;

            // Row 1: Active Tier ComboBox
            auto tierRow = r.removeFromTop(24);
            tierLabel.setBounds(tierRow.removeFromLeft(labelW));
            tierRow.removeFromLeft(6);
            tierCombo.setBounds(tierRow);
            r.removeFromTop(6);

            // Row 2: External Models Folder + Browse...
            auto dirRow = r.removeFromTop(24);
            modelsDirLabel.setBounds(dirRow.removeFromLeft(labelW));
            dirRow.removeFromLeft(6);
            browseBtn.setBounds(dirRow.removeFromRight(78));
            dirRow.removeFromRight(6);
            modelsDirInput.setBounds(dirRow);
            r.removeFromTop(6);

            // Row 3 (conditional): Remote 26B Endpoint & Model ID
            if (remoteEndpointInput.isVisible())
            {
                auto remoteRow = r.removeFromTop(24);
                remoteLabel.setBounds(remoteRow.removeFromLeft(labelW));
                remoteRow.removeFromLeft(6);
                const int endpointW = juce::jmax(140, remoteRow.getWidth() * 58 / 100);
                remoteEndpointInput.setBounds(remoteRow.removeFromLeft(endpointW));
                remoteRow.removeFromLeft(6);
                remoteModelIdInput.setBounds(remoteRow);
                r.removeFromTop(6);
            }

            // Row 4: Compact VRAM/Storage status + Save Model Storage button
            auto actionRow = r.removeFromTop(24);
            saveBtn.setBounds(actionRow.removeFromRight(138));
            actionRow.removeFromRight(8);
            statusSummaryLabel.setBounds(actionRow);
            r.removeFromTop(4);

            // Row 5: Discovered .gguf files summary
            discoveredModelsLabel.setBounds(r);
        }

    private:
        static juce::String defaultLabelForTier(const juce::String& tierId)
        {
            if (tierId == "local_e4b")
                return "Local Standard (E4B ~5 GB)";
            if (tierId == "local_26b")
                return "Local Pro (26B ~17 GB, 24GB+ VRAM)";
            if (tierId == "remote_http")
                return "Remote 26B HTTP (0 GB local)";
            return tierId;
        }

        static juce::String formatSizeMb(double sizeMb)
        {
            if (sizeMb >= 1024.0)
                return juce::String(sizeMb / 1024.0, 1) + " GB";
            return juce::String(sizeMb, 0) + " MB";
        }

        void populateDefaultTiers()
        {
            std::vector<TierEntry> defaults;
            defaults.push_back({ "local_e4b", defaultLabelForTier("local_e4b"), true });
            defaults.push_back({ "local_26b", defaultLabelForTier("local_26b"), false });
            defaults.push_back({ "remote_http", defaultLabelForTier("remote_http"), true });
            applyTierEntries(defaults);
            selectTierById("local_e4b");
        }

        void applyTierEntries(const std::vector<TierEntry>& entries)
        {
            tierEntries = entries;
            tierCombo.clear(juce::dontSendNotification);
            int id = 1;
            for (const auto& e : tierEntries)
                tierCombo.addItem(e.label, id++);
        }

        void selectTierById(const juce::String& tierId)
        {
            for (size_t i = 0; i < tierEntries.size(); ++i)
            {
                if (tierEntries[i].tierId == tierId)
                {
                    tierCombo.setSelectedId((int)i + 1, juce::dontSendNotification);
                    return;
                }
            }
            if (!tierEntries.empty())
                tierCombo.setSelectedId(1, juce::dontSendNotification);
        }

        void updateRemoteFieldsVisibility(bool notifyParentLayout)
        {
            const bool isRemote = (getActiveTierId() == "remote_http");
            remoteLabel.setVisible(isRemote);
            remoteEndpointInput.setVisible(isRemote);
            remoteEndpointInput.setEnabled(isRemote);
            remoteModelIdInput.setVisible(isRemote);
            remoteModelIdInput.setEnabled(isRemote);
            resized();
            if (notifyParentLayout)
                tab.resized();
        }

        void refreshSummaryLabels()
        {
            juce::String status;
            if (vramHintMb > 0)
                status << "GPU VRAM: " << juce::String((double)vramHintMb / 1024.0, 1) << " GB";
            else
                status << "GPU VRAM: Unknown";
            status << " | Local GGUFs: " << juce::String(totalLocalModelsMb / 1024.0, 1) << " GB";
            statusSummaryLabel.setText(status, juce::dontSendNotification);

            if (discoveredModels.empty())
            {
                discoveredModelsLabel.setText("Discovered GGUFs: None in folder", juce::dontSendNotification);
            }
            else
            {
                juce::StringArray parts;
                for (const auto& m : discoveredModels)
                {
                    juce::String item = m.filename + " (" + formatSizeMb(m.sizeMb);
                    if (m.active)
                        item += ", active";
                    item += ")";
                    parts.add(item);
                }
                discoveredModelsLabel.setText("Discovered GGUFs: " + parts.joinIntoString(" | "),
                                              juce::dontSendNotification);
            }
        }

        void browseForModelsDir()
        {
            juce::File initialDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
            const auto currentPath = modelsDirInput.getText().trim();
            if (currentPath.isNotEmpty())
            {
                juce::File candidate(currentPath);
                if (candidate.isDirectory())
                    initialDir = candidate;
            }

            auto chooser = std::make_shared<juce::FileChooser>(
                "Select External GGUF Models Folder",
                initialDir,
                "",
                true);

            juce::Component::SafePointer<ModelStorageCard> safeThis(this);
            chooser->launchAsync(
                juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                [safeThis, chooser](const juce::FileChooser& fc)
                {
                    if (safeThis == nullptr)
                        return;
                    auto folder = fc.getResult();
                    if (folder.isDirectory())
                    {
                        safeThis->modelsDirInput.setText(folder.getFullPathName(), juce::dontSendNotification);
                        safeThis->tab.setFeedbackMessage(
                            "Selected external models folder: " + folder.getFullPathName(),
                            AppColours::textSecondary);
                    }
                });
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;
        std::vector<TierEntry> tierEntries;
        std::vector<DiscoveredModelEntry> discoveredModels;
        double totalLocalModelsMb = 0.0;
        int vramHintMb = 0;

        juce::Label tierLabel;
        juce::ComboBox tierCombo;
        juce::Label modelsDirLabel;
        juce::TextEditor modelsDirInput;
        juce::TextButton browseBtn { "Browse..." };
        juce::Label remoteLabel;
        juce::TextEditor remoteEndpointInput;
        juce::TextEditor remoteModelIdInput;
        juce::Label statusSummaryLabel;
        juce::TextButton saveBtn { "Save Model Storage" };
        juce::Label discoveredModelsLabel;
    };

    class RsiLocalModelsCard : public juce::Component
    {
    public:
        RsiLocalModelsCard(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner)
            : tab(tabParent), owner(contentOwner)
        {
            bestOfNLabel.setText("Local Best-of-N:", juce::dontSendNotification);
            bestOfNLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            bestOfNLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(bestOfNLabel);

            bestOfNCombo.addItem("1", 1);
            bestOfNCombo.addItem("2 (Default)", 2);
            bestOfNCombo.addItem("3", 3);
            bestOfNCombo.addItem("4", 4);
            bestOfNCombo.setSelectedId(2, juce::dontSendNotification);
            addAndMakeVisible(bestOfNCombo);

            hardGateOnlyToggle.setButtonText("Frontier Hard-Gate Repair Only");
            hardGateOnlyToggle.setToggleState(true, juce::dontSendNotification);
            hardGateOnlyToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            addAndMakeVisible(hardGateOnlyToggle);

            usdCapLabel.setText("Daily USD Cap ($):", juce::dontSendNotification);
            usdCapLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            usdCapLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(usdCapLabel);

            styleEditor(usdCapInput, "2.00");
            usdCapInput.setText("2.00", juce::dontSendNotification);
            addAndMakeVisible(usdCapInput);

            tokenCapLabel.setText("Daily Token Cap:", juce::dontSendNotification);
            tokenCapLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            tokenCapLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(tokenCapLabel);

            styleEditor(tokenCapInput, "250000");
            tokenCapInput.setText("250000", juce::dontSendNotification);
            addAndMakeVisible(tokenCapInput);

            styleButton(saveRsiBtn, true);
            saveRsiBtn.onClick = [this]() { saveRsiSettings(); };
            addAndMakeVisible(saveRsiBtn);

            // Strictly opt-in frontier distillation toggle (OFF by default, local-only)
            distillOptInToggle.setButtonText(
                "Opt-In Frontier Distillation (OFF by default - local-only unless enabled)");
            distillOptInToggle.setToggleState(false, juce::dontSendNotification);
            distillOptInToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            distillOptInToggle.onClick = [this]() { dispatchDistillOptInChange(); };
            addAndMakeVisible(distillOptInToggle);

            allowlistHeaderLabel.setText("Per-Provider ToS Allowlist (all OFF by default):", juce::dontSendNotification);
            allowlistHeaderLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            allowlistHeaderLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            addAndMakeVisible(allowlistHeaderLabel);

            const char* kProviders[] = {
                "claude_acp",
                "codex_acp",
                "gemini_acp",
                "antigravity_acp",
                "anthropic_api",
                "openai_api",
                "gemini_api"
            };
            for (const char* pid : kProviders)
            {
                auto* tb = allowlistToggles.add(new juce::ToggleButton(pid));
                tb->setToggleState(false, juce::dontSendNotification);
                tb->setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
                tb->onClick = [this]() { dispatchDistillOptInChange(); };
                addAndMakeVisible(tb);
                allowlistProviderIds.add(pid);
            }

            registryStatusLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            registryStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            registryStatusLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(registryStatusLabel);

            styleButton(refreshStatusBtn, false);
            refreshStatusBtn.onClick = [this]() { triggerRefreshModelStatus(); };
            addAndMakeVisible(refreshStatusBtn);

            styleButton(rollbackBtn, false);
            rollbackBtn.onClick = [this]() { triggerRollback("manual"); };
            addAndMakeVisible(rollbackBtn);

            styleButton(exportBundleBtn, false);
            exportBundleBtn.onClick = [this]() { triggerExportBundle({}); };
            addAndMakeVisible(exportBundleBtn);

            refreshRegistryStatusLabel();
        }

        void updateFromRsiSettingsJson(const juce::var& rsiVar)
        {
            auto* obj = rsiVar.getDynamicObject();
            if (!obj)
                return;

            if (obj->hasProperty("rsi_fast_local_best_of_n"))
            {
                const int n = juce::jlimit(1, 4, (int)obj->getProperty("rsi_fast_local_best_of_n"));
                bestOfNCombo.setSelectedId(n, juce::dontSendNotification);
            }
            if (obj->hasProperty("rsi_fast_frontier_hard_gate_only"))
            {
                hardGateOnlyToggle.setToggleState(
                    (bool)obj->getProperty("rsi_fast_frontier_hard_gate_only"),
                    juce::dontSendNotification);
            }
            if (obj->hasProperty("rsi_daily_usd_cap"))
            {
                const double usd = juce::jlimit(0.0, 1000.0, (double)obj->getProperty("rsi_daily_usd_cap"));
                usdCapInput.setText(juce::String(usd, 2), juce::dontSendNotification);
            }
            if (obj->hasProperty("rsi_daily_token_cap"))
            {
                const int tok = juce::jlimit(0, 100000000, (int)obj->getProperty("rsi_daily_token_cap"));
                tokenCapInput.setText(juce::String(tok), juce::dontSendNotification);
            }
            if (obj->hasProperty("rsi_frontier_distill_opt_in"))
            {
                distillOptInToggle.setToggleState(
                    (bool)obj->getProperty("rsi_frontier_distill_opt_in"),
                    juce::dontSendNotification);
            }
            if (auto* allowObj = obj->getProperty("rsi_distill_provider_allowlist").getDynamicObject())
            {
                for (int i = 0; i < allowlistProviderIds.size(); ++i)
                {
                    const auto pid = allowlistProviderIds[i];
                    const bool allowed = allowObj->hasProperty(pid) ? (bool)allowObj->getProperty(pid) : false;
                    allowlistToggles[i]->setToggleState(allowed, juce::dontSendNotification);
                }
            }
        }

        void updateModelStatusFromVar(const juce::var& statusVar)
        {
            juce::var target = statusVar;
            if (auto* env = statusVar.getDynamicObject())
            {
                if (env->hasProperty("result") && env->getProperty("result").isObject())
                    target = env->getProperty("result");
            }

            auto* obj = target.getDynamicObject();
            if (!obj)
                return;

            auto readStr = [obj](const char* key, const juce::String& fallback) -> juce::String {
                if (!obj->hasProperty(key))
                    return fallback;
                const auto v = obj->getProperty(key);
                if (v.isVoid() || v.isUndefined())
                    return fallback;
                const auto s = v.toString().trim();
                return s.isNotEmpty() ? s : fallback;
            };

            if (obj->hasProperty("active_version"))
                activeVersion = readStr("active_version", "none");
            if (obj->hasProperty("previous_stable_version"))
                previousStableVersion = readStr("previous_stable_version", "none");

            if (obj->hasProperty("rolling_failure_rate"))
                rollingFailureRate = juce::jlimit(0.0, 1.0, (double)obj->getProperty("rolling_failure_rate"));

            if (auto* wd = obj->getProperty("watchdog").getDynamicObject())
            {
                if (wd->hasProperty("rolling_failure_rate"))
                    rollingFailureRate = juce::jlimit(0.0, 1.0, (double)wd->getProperty("rolling_failure_rate"));
                if (wd->hasProperty("turns_recorded"))
                    turnsRecorded = juce::jmax(0, (int)wd->getProperty("turns_recorded"));
                if (wd->hasProperty("window_size"))
                    windowSize = juce::jmax(1, (int)wd->getProperty("window_size"));
                if (wd->hasProperty("failures_in_window"))
                    failuresInWindow = juce::jmax(0, (int)wd->getProperty("failures_in_window"));
            }

            refreshRegistryStatusLabel();
        }

        juce::var buildProviderAllowlistVar() const
        {
            juce::DynamicObject::Ptr allowObj = new juce::DynamicObject();
            for (int i = 0; i < allowlistProviderIds.size(); ++i)
                allowObj->setProperty(allowlistProviderIds[i], allowlistToggles[i]->getToggleState());
            return juce::var(allowObj.get());
        }

        void saveRsiSettings()
        {
            juce::DynamicObject::Ptr rsiObj = new juce::DynamicObject();
            rsiObj->setProperty("rsi_fast_local_best_of_n", getBestOfN());
            rsiObj->setProperty("rsi_fast_frontier_hard_gate_only", getHardGateOnly());
            rsiObj->setProperty("rsi_daily_usd_cap", getDailyUsdCap());
            rsiObj->setProperty("rsi_daily_token_cap", getDailyTokenCap());
            rsiObj->setProperty("rsi_frontier_distill_opt_in", getDistillOptIn());
            rsiObj->setProperty("rsi_distill_provider_allowlist", buildProviderAllowlistVar());

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("rsi", juce::var(rsiObj.get()));

            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));

            dispatchDistillOptInChange();
            tab.setFeedbackMessage("Saved RSI fast-loop & distillation settings.", AppColours::success);
        }

        void dispatchDistillOptInChange()
        {
            const bool optIn = getDistillOptIn();
            const juce::var allowlist = buildProviderAllowlistVar();

            if (owner.onSetRsiDistillOptIn)
                owner.onSetRsiDistillOptIn(optIn, allowlist);

            if (auto* client = owner.getAgentBridgeClient())
            {
                juce::Component::SafePointer<RsiLocalModelsCard> safeThis(this);
                client->setRsiDistillOptIn(optIn, allowlist, false,
                    [safeThis](const AgentBridgeClient::RpcResponse& resp)
                    {
                        if (safeThis == nullptr)
                            return;
                        if (resp.ok)
                        {
                            safeThis->tab.setFeedbackMessage(
                                safeThis->getDistillOptIn()
                                    ? "Frontier distillation opt-in enabled (per-provider ToS allowlist applied)."
                                    : "Frontier distillation disabled (local-only mode).",
                                AppColours::success);
                        }
                        else
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Distillation opt-in RPC error: " + resp.errorMessage,
                                AppColours::warning);
                        }
                    });
            }
        }

        void triggerRefreshModelStatus()
        {
            if (owner.onRefreshRsiModelStatus)
                owner.onRefreshRsiModelStatus();

            if (auto* client = owner.getAgentBridgeClient())
            {
                juce::Component::SafePointer<RsiLocalModelsCard> safeThis(this);
                client->getRsiModelStatus({},
                    [safeThis](const AgentBridgeClient::RpcResponse& resp)
                    {
                        if (safeThis == nullptr)
                            return;
                        if (resp.ok)
                        {
                            safeThis->updateModelStatusFromVar(resp.result);
                            safeThis->tab.setFeedbackMessage(
                                "Refreshed local GGUF model registry status.",
                                AppColours::success);
                        }
                        else
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Model registry status error: " + resp.errorMessage,
                                AppColours::warning);
                        }
                    });
            }
        }

        void triggerRollback(const juce::String& reason)
        {
            const auto effectiveReason = reason.isNotEmpty() ? reason : juce::String("manual");
            if (owner.onRollbackRsiCheckpoint)
                owner.onRollbackRsiCheckpoint(effectiveReason);

            if (auto* client = owner.getAgentBridgeClient())
            {
                juce::Component::SafePointer<RsiLocalModelsCard> safeThis(this);
                client->rollbackRsiCheckpoint(effectiveReason, {},
                    [safeThis](const AgentBridgeClient::RpcResponse& resp)
                    {
                        if (safeThis == nullptr)
                            return;
                        if (resp.ok)
                        {
                            safeThis->updateModelStatusFromVar(resp.result);
                            safeThis->tab.setFeedbackMessage(
                                "Rolled back local GGUF model checkpoint.",
                                AppColours::success);
                        }
                        else
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Model rollback error: " + resp.errorMessage,
                                AppColours::warning);
                        }
                    });
            }
        }

        void triggerExportBundle(const juce::String& outputDir)
        {
            if (owner.onExportRsiDistillBundle)
                owner.onExportRsiDistillBundle(outputDir);

            if (auto* client = owner.getAgentBridgeClient())
            {
                juce::Component::SafePointer<RsiLocalModelsCard> safeThis(this);
                client->exportRsiDistillBundle(outputDir, "filter", {},
                    [safeThis](const AgentBridgeClient::RpcResponse& resp)
                    {
                        if (safeThis == nullptr)
                            return;
                        if (resp.ok)
                        {
                            juce::String outPath;
                            if (auto* resObj = resp.result.getDynamicObject())
                                outPath = resObj->getProperty("output_dir").toString();
                            safeThis->tab.setFeedbackMessage(
                                outPath.isNotEmpty()
                                    ? ("Exported distillation bundle -> " + outPath)
                                    : "Exported distillation bundle.",
                                AppColours::success);
                        }
                        else
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Bundle export error: " + resp.errorMessage,
                                AppColours::warning);
                        }
                    });
            }
        }

        int getBestOfN() const { return juce::jlimit(1, 4, bestOfNCombo.getSelectedId()); }
        bool getHardGateOnly() const { return hardGateOnlyToggle.getToggleState(); }

        double getDailyUsdCap() const
        {
            const double val = usdCapInput.getText().trim().getDoubleValue();
            return juce::jlimit(0.0, 1000.0, val);
        }

        int getDailyTokenCap() const
        {
            const int val = tokenCapInput.getText().trim().getIntValue();
            return juce::jlimit(0, 100000000, val);
        }

        bool getDistillOptIn() const { return distillOptInToggle.getToggleState(); }

        bool isProviderAllowed(const juce::String& providerId) const
        {
            const int idx = allowlistProviderIds.indexOf(providerId);
            if (idx >= 0 && idx < allowlistToggles.size())
                return allowlistToggles[idx]->getToggleState();
            return false;
        }

        juce::StringArray getProviderIds() const { return allowlistProviderIds; }
        juce::String getActiveVersion() const { return activeVersion; }
        juce::String getPreviousStableVersion() const { return previousStableVersion; }
        double getRollingFailureRate() const { return rollingFailureRate; }
        juce::String getRegistryStatusText() const { return registryStatusLabel.getText(); }

        void setDistillOptInForTesting(bool optIn)
        {
            distillOptInToggle.setToggleState(optIn, juce::dontSendNotification);
            dispatchDistillOptInChange();
        }

        bool setProviderAllowedForTesting(const juce::String& providerId, bool allowed)
        {
            const int idx = allowlistProviderIds.indexOf(providerId);
            if (idx < 0 || idx >= allowlistToggles.size())
                return false;
            allowlistToggles[idx]->setToggleState(allowed, juce::dontSendNotification);
            dispatchDistillOptInChange();
            return true;
        }

        void setFastLoopInputsForTesting(int bestOfN, bool hardGateOnly, double dailyUsdCap, int dailyTokenCap)
        {
            bestOfNCombo.setSelectedId(juce::jlimit(1, 4, bestOfN), juce::dontSendNotification);
            hardGateOnlyToggle.setToggleState(hardGateOnly, juce::dontSendNotification);
            usdCapInput.setText(juce::String(juce::jlimit(0.0, 1000.0, dailyUsdCap), 2), juce::dontSendNotification);
            tokenCapInput.setText(juce::String(juce::jlimit(0, 100000000, dailyTokenCap)), juce::dontSendNotification);
        }

        int getPreferredHeight() const { return 238; }

        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::border.withAlpha(0.7f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(8, 8);

            // Row 1: Local Best-of-N + Hard-Gate Only toggle
            auto row1 = r.removeFromTop(24);
            bestOfNLabel.setBounds(row1.removeFromLeft(102));
            row1.removeFromLeft(4);
            bestOfNCombo.setBounds(row1.removeFromLeft(100));
            row1.removeFromLeft(12);
            hardGateOnlyToggle.setBounds(row1);
            r.removeFromTop(6);

            // Row 2: Daily USD Cap + Daily Token Cap + Save RSI Settings
            auto row2 = r.removeFromTop(24);
            usdCapLabel.setBounds(row2.removeFromLeft(110));
            row2.removeFromLeft(4);
            usdCapInput.setBounds(row2.removeFromLeft(72));
            row2.removeFromLeft(10);
            tokenCapLabel.setBounds(row2.removeFromLeft(98));
            row2.removeFromLeft(4);
            saveRsiBtn.setBounds(row2.removeFromRight(124));
            row2.removeFromRight(8);
            tokenCapInput.setBounds(row2);
            r.removeFromTop(8);

            // Row 3: Strictly Opt-In Frontier Distillation toggle
            distillOptInToggle.setBounds(r.removeFromTop(24));
            r.removeFromTop(4);

            // Row 4: Per-Provider ToS Allowlist header + 2 compact rows of checkboxes
            allowlistHeaderLabel.setBounds(r.removeFromTop(16));
            r.removeFromTop(2);

            auto allowRow1 = r.removeFromTop(22);
            const int colW1 = juce::jmax(90, allowRow1.getWidth() / 4);
            for (int i = 0; i < 4 && i < allowlistToggles.size(); ++i)
                allowlistToggles[i]->setBounds(allowRow1.removeFromLeft(colW1));

            auto allowRow2 = r.removeFromTop(22);
            const int colW2 = juce::jmax(90, allowRow2.getWidth() / 4);
            for (int i = 4; i < allowlistToggles.size(); ++i)
                allowlistToggles[i]->setBounds(allowRow2.removeFromLeft(colW2));
            r.removeFromTop(8);

            // Row 5: Local GGUF Model Registry Status readout
            registryStatusLabel.setBounds(r.removeFromTop(20));
            r.removeFromTop(6);

            // Row 6: Registry actions (Refresh Status, 1-Click Rollback, Export Distillation Bundle)
            auto btnRow = r.removeFromTop(24);
            refreshStatusBtn.setBounds(btnRow.removeFromLeft(104));
            btnRow.removeFromLeft(8);
            rollbackBtn.setBounds(btnRow.removeFromLeft(126));
            btnRow.removeFromLeft(8);
            exportBundleBtn.setBounds(btnRow.removeFromLeft(176));
        }

    private:
        void refreshRegistryStatusLabel()
        {
            const juce::String failPct = juce::String(rollingFailureRate * 100.0, 1);
            juce::String txt = "Model Registry | Active: " + activeVersion
                             + " | Prev Stable: " + previousStableVersion
                             + " | Rolling " + juce::String(windowSize) + "-Turn Fail: " + failPct + "%";
            if (turnsRecorded > 0)
                txt << " (" << failuresInWindow << "/" << turnsRecorded << ")";
            registryStatusLabel.setText(txt, juce::dontSendNotification);
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;

        juce::Label bestOfNLabel;
        juce::ComboBox bestOfNCombo;
        juce::ToggleButton hardGateOnlyToggle;
        juce::Label usdCapLabel;
        juce::TextEditor usdCapInput;
        juce::Label tokenCapLabel;
        juce::TextEditor tokenCapInput;
        juce::TextButton saveRsiBtn { "Save RSI Settings" };

        juce::ToggleButton distillOptInToggle;
        juce::Label allowlistHeaderLabel;
        juce::StringArray allowlistProviderIds;
        juce::OwnedArray<juce::ToggleButton> allowlistToggles;

        juce::String activeVersion = "none";
        juce::String previousStableVersion = "none";
        double rollingFailureRate = 0.0;
        int turnsRecorded = 0;
        int failuresInWindow = 0;
        int windowSize = 25;

        juce::Label registryStatusLabel;
        juce::TextButton refreshStatusBtn { "Refresh Status" };
        juce::TextButton rollbackBtn { "1-Click Rollback" };
        juce::TextButton exportBundleBtn { "Export Distillation Bundle" };
    };

    class NeuralStemsCard : public juce::Component,
                            private juce::Timer
    {
    public:
        static constexpr int kStatusPollIntervalMs = 1500;
        static constexpr int kMaxStatusPollTicks = 120;

        NeuralStemsCard(ProvidersAuthTab& tabParent, AgentSettingsContent& contentOwner)
            : tab(tabParent), owner(contentOwner)
        {
            backendLabel.setText("Backend:", juce::dontSendNotification);
            backendLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            backendLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(backendLabel);

            backendCombo.addItem("Disabled", 1);
            backendCombo.addItem("Local GPU (ACE-Step)", 2);
            backendCombo.addItem("Colab Tunnel (ACE-Step)", 3);
            backendCombo.addItem("BYOK Cloud Audio API", 4);
            backendCombo.setSelectedId(1, juce::dontSendNotification);
            backendCombo.onChange = [this]() {
                userEditedInputs = true;
                updateEnableStartBannerVisibility();
            };
            addAndMakeVisible(backendCombo);

            endpointLabel.setText("Endpoint URL:", juce::dontSendNotification);
            endpointLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            endpointLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(endpointLabel);

            styleEditor(endpointInput, "http://127.0.0.1:8790 or https://<tunnel>");
            endpointInput.onTextChange = [this]() { userEditedInputs = true; };
            addAndMakeVisible(endpointInput);

            apiKeyLabel.setText("API Key (optional):", juce::dontSendNotification);
            apiKeyLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            apiKeyLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(apiKeyLabel);

            apiKeyInput.setPasswordCharacter('*');
            styleEditor(apiKeyInput, "Optional Bearer API key (stored locally)");
            apiKeyInput.onTextChange = [this]() { userEditedInputs = true; };
            addAndMakeVisible(apiKeyInput);

            modelIdLabel.setText("Model ID:", juce::dontSendNotification);
            modelIdLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
            modelIdLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(modelIdLabel);

            styleEditor(modelIdInput, "ace-step-v1");
            modelIdInput.setText("ace-step-v1", juce::dontSendNotification);
            modelIdInput.onTextChange = [this]() { userEditedInputs = true; };
            addAndMakeVisible(modelIdInput);

            licenseNoteLabel.setText("Apache-2.0 open weights or BYOK", juce::dontSendNotification);
            licenseNoteLabel.setFont(juce::Font(juce::FontOptions(10.5f)));
            licenseNoteLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            licenseNoteLabel.setJustificationType(juce::Justification::centredRight);
            addAndMakeVisible(licenseNoteLabel);

            styleButton(testBtn, false);
            testBtn.setTooltip("Probe configured Neural Stems server via JSON-RPC stems/probe");
            testBtn.onClick = [this]() { triggerProbe(true); };
            addAndMakeVisible(testBtn);

            styleButton(saveBtn, true);
            saveBtn.setTooltip("Save Neural Stems configuration via JSON-RPC stems/configure");
            saveBtn.onClick = [this]() { triggerSave(); };
            addAndMakeVisible(saveBtn);

            statusBadgeLabel.setText("Unavailable: Neural Stems disabled", juce::dontSendNotification);
            statusBadgeLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            statusBadgeLabel.setColour(juce::Label::textColourId, AppColours::warning);
            statusBadgeLabel.setJustificationType(juce::Justification::centredLeft);
            addAndMakeVisible(statusBadgeLabel);

            // Slice 16A: Local GPU Server lifecycle & VRAM idle policy controls
            localGpuHeaderLabel.setText("Local GPU Server:", juce::dontSendNotification);
            localGpuHeaderLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            localGpuHeaderLabel.setColour(juce::Label::textColourId, AppColours::mpcAccent);
            addAndMakeVisible(localGpuHeaderLabel);

            localGpuStatusLabel.setText("Stopped", juce::dontSendNotification);
            localGpuStatusLabel.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
            localGpuStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            localGpuStatusLabel.setJustificationType(juce::Justification::centredLeft);
            localGpuStatusLabel.setTooltip("Live local GPU stem server state, allocated VRAM, and idle offload countdown.");
            addAndMakeVisible(localGpuStatusLabel);

            styleButton(startGpuBtn, false);
            startGpuBtn.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.22f));
            startGpuBtn.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
            startGpuBtn.setTooltip("Start local ACE-Step GPU server and warm weights via stems/start_local");
            startGpuBtn.onClick = [this]() { triggerStartLocal(); };
            addAndMakeVisible(startGpuBtn);

            styleButton(freeVramBtn, false);
            freeVramBtn.setTooltip("Immediately offload ACE-Step weights from GPU VRAM (server stays ready) via stems/offload_vram");
            freeVramBtn.onClick = [this]() { triggerOffloadVram(); };
            addAndMakeVisible(freeVramBtn);

            styleButton(stopGpuBtn, false);
            stopGpuBtn.setTooltip("Stop Apollo-managed local GPU stem server cleanly via stems/stop_local");
            stopGpuBtn.onClick = [this]() { triggerStopLocal(); };
            addAndMakeVisible(stopGpuBtn);

            styleButton(openStatusPageBtn, false);
            openStatusPageBtn.setTooltip("Open local GPU stem server HTML status page in your browser");
            openStatusPageBtn.onClick = [this]() {
                juce::String targetUrl = getEndpointUrl();
                if (!targetUrl.startsWithIgnoreCase("http://") && !targetUrl.startsWithIgnoreCase("https://"))
                    targetUrl = "http://127.0.0.1:8790";
                juce::URL(targetUrl).launchInDefaultBrowser();
            };
            addAndMakeVisible(openStatusPageBtn);

            idleOffloadLabel.setText("VRAM Idle Offload:", juce::dontSendNotification);
            idleOffloadLabel.setFont(juce::Font(juce::FontOptions(11.0f)));
            idleOffloadLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(idleOffloadLabel);

            idleOffloadCombo.addItem("7 min (Default)", 1);
            idleOffloadCombo.addItem("15 min", 2);
            idleOffloadCombo.addItem("30 min", 3);
            idleOffloadCombo.addItem("Never", 4);
            idleOffloadCombo.setSelectedId(1, juce::dontSendNotification);
            idleOffloadCombo.setTooltip("Automatically offload GPU VRAM after this idle period to save GPU memory.");
            idleOffloadCombo.onChange = [this]() {
                if (syncingIdleCombo)
                    return;
                setIdleOffloadPolicy(comboIdToIdleSeconds(idleOffloadCombo.getSelectedId()));
            };
            addAndMakeVisible(idleOffloadCombo);

            styleButton(extendIdleBtn, false);
            extendIdleBtn.setTooltip("Extend GPU VRAM warmth by +10 minutes without restarting the server");
            extendIdleBtn.onClick = [this]() { triggerExtendIdle(600); };
            addAndMakeVisible(extendIdleBtn);

            styleButton(enableStartLocalGpuBtn, true);
            enableStartLocalGpuBtn.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.32f));
            enableStartLocalGpuBtn.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
            enableStartLocalGpuBtn.setTooltip("Local GPU ACE-Step install detected: 1-click configure Local GPU and start server");
            enableStartLocalGpuBtn.onClick = [this]() { triggerEnableAndStartLocalGpu(); };
            addChildComponent(enableStartLocalGpuBtn);

            hintLabel.setText(
                "Tip: Local GPU auto-starts on demand, offloads VRAM after idle timeout, or run Colab Pro tunnel.",
                juce::dontSendNotification);
            hintLabel.setFont(juce::Font(juce::FontOptions(10.5f)));
            hintLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            addAndMakeVisible(hintLabel);
        }

        ~NeuralStemsCard() override
        {
            stopStatusPolling();
        }

        void visibilityChanged() override
        {
            if (!isVisible())
                stopStatusPolling();
        }

        bool isStatusPolling() const
        {
            return statusPollActive && isTimerRunning();
        }

        void startStatusPolling(bool resetTicks = false)
        {
            if (!statusPollActive || resetTicks)
                statusPollTicks = 0;
            statusPollActive = true;
            if (!isTimerRunning())
                startTimer(kStatusPollIntervalMs);
        }

        void stopStatusPolling()
        {
            statusPollActive = false;
            statusPollInFlight = false;
            statusPollTicks = 0;
            ++statusPollGeneration;
            stopTimer();
        }

        void performStatusPollTick()
        {
            if (!statusPollActive || statusPollInFlight)
                return;

            if (!isShowing() && !owner.onStemRpcDispatch)
            {
                stopStatusPolling();
                return;
            }

            if (statusPollTicks >= kMaxStatusPollTicks)
            {
                stopStatusPolling();
                return;
            }

            ++statusPollTicks;
            statusPollInFlight = true;
            const int pollGen = statusPollGeneration;

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/server_status", juce::var(params.get()),
                [safeThis, pollGen](bool ok, const juce::var& result, const juce::String& /*errorMessage*/)
                {
                    if (safeThis == nullptr)
                        return;
                    if (pollGen != safeThis->statusPollGeneration)
                        return;

                    safeThis->statusPollInFlight = false;
                    if (ok && result.isObject())
                        safeThis->applyServerStatusPayload(result);

                    if (safeThis->statusPollActive && safeThis->statusPollTicks >= kMaxStatusPollTicks)
                        safeThis->stopStatusPolling();
                });
        }

        int getPreferredHeight() const
        {
            return enableStartLocalGpuBtn.isVisible() ? 314 : 282;
        }

        juce::String getBackendId() const
        {
            switch (backendCombo.getSelectedId())
            {
                case 2:  return "local_gpu_http";
                case 3:  return "colab_tunnel";
                case 4:  return "byok_cloud_api";
                case 1:
                default: return "disabled";
            }
        }

        juce::String getEndpointUrl() const { return endpointInput.getText().trim(); }

        juce::String getModelId() const
        {
            const auto trimmed = modelIdInput.getText().trim();
            return trimmed.isNotEmpty() ? trimmed : juce::String("ace-step-v1");
        }

        juce::String getStatusText() const { return statusBadgeLabel.getText(); }
        juce::String getLocalGpuStatusText() const { return localGpuStatusLabel.getText(); }
        int getIdleOffloadSeconds() const { return currentIdleOffloadSeconds; }
        bool isEnableAndStartLocalGpuVisible() const { return enableStartLocalGpuBtn.isVisible(); }
        bool isAvailable() const { return available; }

        void setInputsForTesting(const juce::String& backend,
                                 const juce::String& endpointUrl,
                                 const juce::String& apiKey,
                                 const juce::String& modelId)
        {
            selectBackendId(backend);
            endpointInput.setText(endpointUrl, juce::dontSendNotification);
            apiKeyInput.setText(apiKey, juce::dontSendNotification);
            modelIdInput.setText(modelId.isNotEmpty() ? modelId : juce::String("ace-step-v1"),
                                 juce::dontSendNotification);
            userEditedInputs = true;
            updateEnableStartBannerVisibility();
        }

        void applyServerStatusPayload(const juce::var& payload)
        {
            (void)applyServerStatusPayloadInternal(payload);
        }

        bool applyServerStatusPayloadInternal(const juce::var& payload)
        {
            const juce::var targetVar = unwrapStatusPayloadVar(payload);
            auto* obj = targetVar.getDynamicObject();
            if (obj == nullptr)
                return false;

            juce::DynamicObject* healthObj = nullptr;
            if (obj->hasProperty("health") && obj->getProperty("health").isObject())
                healthObj = obj->getProperty("health").getDynamicObject();

            auto readStr = [](juce::DynamicObject* a, juce::DynamicObject* b, const char* key) -> juce::String {
                if (a != nullptr && a->hasProperty(key))
                {
                    const auto v = a->getProperty(key);
                    if (!v.isVoid() && !v.isUndefined())
                        return v.toString().trim();
                }
                if (b != nullptr && b->hasProperty(key))
                {
                    const auto v = b->getProperty(key);
                    if (!v.isVoid() && !v.isUndefined())
                        return v.toString().trim();
                }
                return {};
            };

            auto hasAny = [](juce::DynamicObject* a, juce::DynamicObject* b, const char* key) -> bool {
                return (a != nullptr && a->hasProperty(key)) || (b != nullptr && b->hasProperty(key));
            };

            auto readBool = [](juce::DynamicObject* a, juce::DynamicObject* b, const char* key, bool fallback) -> bool {
                if (a != nullptr && a->hasProperty(key))
                    return (bool)a->getProperty(key);
                if (b != nullptr && b->hasProperty(key))
                    return (bool)b->getProperty(key);
                return fallback;
            };

            auto readDouble = [](juce::DynamicObject* a, juce::DynamicObject* b, const char* key, double fallback) -> double {
                if (a != nullptr && a->hasProperty(key))
                {
                    const auto v = a->getProperty(key);
                    if (!v.isVoid() && !v.isUndefined())
                        return (double)v;
                }
                if (b != nullptr && b->hasProperty(key))
                {
                    const auto v = b->getProperty(key);
                    if (!v.isVoid() && !v.isUndefined())
                        return (double)v;
                }
                return fallback;
            };

            if (hasAny(obj, healthObj, "local_install_detected"))
                localInstallDetected = readBool(obj, healthObj, "local_install_detected", localInstallDetected);

            if (hasAny(obj, healthObj, "idle_offload_seconds"))
            {
                const int sec = juce::jmax(0, static_cast<int>(std::round(readDouble(obj, healthObj, "idle_offload_seconds", 420.0))));
                currentIdleOffloadSeconds = sec;
                syncIdleComboToSeconds(sec);
            }

            const juce::String stateRaw = readStr(obj, healthObj, "state").toLowerCase();
            const bool warm = readBool(obj, healthObj, "warm", false);
            const bool running = readBool(obj, healthObj, "running",
                                          stateRaw.isNotEmpty() && stateRaw != "stopped" && stateRaw != "error");
            double vramMb = readDouble(obj, healthObj, "vram_mb", -1.0);
            if (vramMb < 0.0)
                vramMb = readDouble(obj, healthObj, "vram_allocated_mb", 0.0);
            const double idleRemSec = readDouble(obj, healthObj, "idle_remaining_seconds", -1.0);
            juce::String stageDetail = readStr(obj, healthObj, "stage_detail");
            if (stageDetail.isEmpty())
                stageDetail = readStr(obj, healthObj, "detail");
            const double progress = readDouble(obj, healthObj, "progress", -1.0);

            // Only update local GPU status text when payload actually carries lifecycle fields
            const bool hasLifecycleFields = stateRaw.isNotEmpty()
                || hasAny(obj, healthObj, "warm")
                || hasAny(obj, healthObj, "running")
                || hasAny(obj, healthObj, "vram_mb")
                || hasAny(obj, healthObj, "vram_allocated_mb")
                || hasAny(obj, healthObj, "idle_remaining_seconds")
                || hasAny(obj, healthObj, "local_install_detected");

            const bool hasLifecycleStateFields = stateRaw.isNotEmpty()
                || hasAny(obj, healthObj, "running")
                || hasAny(obj, healthObj, "warm");

            if (hasLifecycleFields)
            {
                juce::String badge;
                juce::Colour colour = AppColours::textSecondary;

                if (stateRaw == "starting" || stateRaw == "loading_weights")
                {
                    badge = "Starting...";
                    if (progress > 0.0 && progress <= 1.0)
                        badge << " (" << juce::String(static_cast<int>(std::round(progress * 100.0))) << "%)";
                    if (stageDetail.isNotEmpty())
                        badge << " - " << stageDetail;
                    colour = AppColours::warning;
                }
                else if (stateRaw == "error")
                {
                    const juce::String errMsg = readStr(obj, healthObj, "error").isNotEmpty()
                        ? readStr(obj, healthObj, "error")
                        : stageDetail;
                    badge = errMsg.isNotEmpty() ? ("Error: " + errMsg) : juce::String("Error");
                    colour = AppColours::warning;
                }
                else if (stateRaw == "offloaded")
                {
                    badge = "Offloaded (0 MB VRAM)";
                    colour = AppColours::mpcAccent;
                }
                else if (stateRaw == "ready" || stateRaw == "generating" || (running && warm))
                {
                    badge = (stateRaw == "generating") ? "Warm (Generating)" : "Warm";
                    if (vramMb > 0.5)
                        badge << " | " << juce::String(static_cast<int>(std::round(vramMb))) << " MB VRAM";
                    if (currentIdleOffloadSeconds > 0 && idleRemSec >= 0.0)
                        badge << " | offload in " << formatIdleCountdown(idleRemSec);
                    else if (currentIdleOffloadSeconds == 0)
                        badge << " | offload Never";
                    colour = AppColours::success;
                }
                else if (stateRaw == "idle_cold" || stateRaw == "cold" || running)
                {
                    badge = "Cold";
                    if (vramMb > 0.5)
                        badge << " | " << juce::String(static_cast<int>(std::round(vramMb))) << " MB VRAM";
                    else
                        badge << " (0 MB VRAM)";
                    colour = AppColours::info;
                }
                else
                {
                    badge = localInstallDetected ? "Stopped (Local GPU detected)" : "Stopped";
                    colour = AppColours::textSecondary;
                }

                setLocalGpuStatusBadge(badge, colour);
            }

            bool shouldProbeOnReady = false;
            if (hasLifecycleStateFields)
            {
                const bool isStartingOrLoading = (stateRaw == "starting" || stateRaw == "loading_weights");
                const bool isSettledState = (stateRaw == "ready"
                                             || stateRaw == "generating"
                                             || stateRaw == "offloaded"
                                             || stateRaw == "idle_cold"
                                             || stateRaw == "cold"
                                             || stateRaw == "stopped"
                                             || stateRaw == "error"
                                             || (!running && !isStartingOrLoading));
                const bool prevWasStarting = wasStartingOrLoading;
                const bool transitionedToReady = prevWasStarting
                    && (stateRaw == "ready" || (stateRaw.isEmpty() && running && warm));

                if (isStartingOrLoading)
                {
                    wasStartingOrLoading = true;
                    if (statusPollTicks < kMaxStatusPollTicks)
                        startStatusPolling();
                    else
                        stopStatusPolling();
                }
                else if (isSettledState)
                {
                    wasStartingOrLoading = false;
                    stopStatusPolling();
                    if (transitionedToReady)
                    {
                        shouldProbeOnReady = true;
                        tab.setFeedbackMessage(
                            "Local GPU Stem Server: " + localGpuStatusLabel.getText(),
                            AppColours::success);
                    }
                }
            }

            updateEnableStartBannerVisibility();
            tab.refreshScrollPinAfterAsyncUpdate();

            if (shouldProbeOnReady)
                triggerProbe(false);

            return shouldProbeOnReady;
        }

        void applyProbePayload(const juce::var& payload, bool hydrateFields)
        {
            juce::var probeVar = payload;
            juce::var configVar;

            if (auto* top = payload.getDynamicObject())
            {
                if (top->hasProperty("result") && top->getProperty("result").isObject())
                {
                    probeVar = top->getProperty("result");
                    top = probeVar.getDynamicObject();
                }
                if (top != nullptr)
                {
                    if (top->hasProperty("config") && top->getProperty("config").isObject())
                        configVar = top->getProperty("config");
                    if (top->hasProperty("probe") && top->getProperty("probe").isObject())
                        probeVar = top->getProperty("probe");
                }
            }

            auto* obj = probeVar.getDynamicObject();
            if (obj == nullptr)
                return;

            auto readStr = [](juce::DynamicObject* src, const char* key) -> juce::String {
                if (src == nullptr || !src->hasProperty(key))
                    return {};
                const auto v = src->getProperty(key);
                return (v.isVoid() || v.isUndefined()) ? juce::String() : v.toString().trim();
            };

            auto* cfgObj = configVar.getDynamicObject();
            const juce::String backend = readStr(obj, "backend").isNotEmpty()
                ? readStr(obj, "backend")
                : readStr(cfgObj, "backend");
            const juce::String endpoint = readStr(obj, "endpoint_url").isNotEmpty()
                ? readStr(obj, "endpoint_url")
                : readStr(cfgObj, "endpoint_url");
            const juce::String modelId = readStr(obj, "model_id").isNotEmpty()
                ? readStr(obj, "model_id")
                : readStr(cfgObj, "model_id");
            const juce::String licenseId = readStr(obj, "license_id");
            const juce::String reason = readStr(obj, "reason");
            const bool apiKeySet = (bool)obj->getProperty("api_key_set")
                || (cfgObj != nullptr && (bool)cfgObj->getProperty("api_key_set"));
            available = (bool)obj->getProperty("available");

            if (hydrateFields && !userEditedInputs)
            {
                if (backend.isNotEmpty())
                    selectBackendId(backend);
                if (endpoint.isNotEmpty() || backend == "disabled")
                    endpointInput.setText(endpoint, juce::dontSendNotification);
                if (modelId.isNotEmpty())
                    modelIdInput.setText(modelId, juce::dontSendNotification);
            }

            apiKeyInput.setTextToShowWhenEmpty(
                apiKeySet ? "API key saved (enter new to replace)"
                          : "Optional Bearer API key (stored locally)",
                AppColours::textSecondary.withAlpha(0.75f));

            if (available)
            {
                juce::String badge = "Connected: " + (modelId.isNotEmpty() ? modelId : getModelId());
                if (licenseId.isNotEmpty())
                    badge << " (" << licenseId << ")";
                setStatusBadge(badge, AppColours::success);
            }
            else
            {
                juce::String detail = reason;
                if (detail.isEmpty())
                    detail = (backend == "disabled" || backend.isEmpty())
                        ? "Neural Stems disabled"
                        : "Backend unreachable";
                setStatusBadge("Unavailable: " + detail, AppColours::warning);
            }

            // Hydrate additive local GPU lifecycle fields if present in payload
            applyServerStatusPayload(payload);
            if (probeVar != payload)
                applyServerStatusPayload(probeVar);

            if (owner.onNeuralStemProbeUpdated)
                owner.onNeuralStemProbeUpdated(toJsonString(probeVar));
        }

        void triggerProbe(bool userInitiated)
        {
            setStatusBadge("Probing Neural Stems...", AppColours::textSecondary);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/probe", juce::var(params.get()),
                [safeThis, userInitiated](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->applyProbePayload(result, !userInitiated);
                        if (userInitiated)
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Neural Stems probe: " + safeThis->getStatusText(),
                                safeThis->available ? AppColours::success : AppColours::warning);
                        }
                    }
                    else
                    {
                        safeThis->available = false;
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Probe failed");
                        safeThis->setStatusBadge("Unavailable: " + err, AppColours::warning);
                        if (userInitiated)
                            safeThis->tab.setFeedbackMessage("Neural Stems probe error: " + err, AppColours::warning);
                    }
                });
        }

        void triggerServerStatus(bool userInitiated)
        {
            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/server_status", juce::var(params.get()),
                [safeThis, userInitiated](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->applyServerStatusPayload(result);
                    }
                    else if (userInitiated && errorMessage.trim().isNotEmpty())
                    {
                        safeThis->tab.setFeedbackMessage("Local GPU status error: " + errorMessage.trim(),
                                                         AppColours::warning);
                    }
                });
        }

        void triggerStartLocal()
        {
            setLocalGpuStatusBadge("Starting...", AppColours::warning);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);
            params->setProperty("preload", true);

            const int startStopSeq = stopSequence;
            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/start_local", juce::var(params.get()),
                [safeThis, startStopSeq](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (startStopSeq != safeThis->stopSequence)
                        return;

                    if (ok && result.isObject())
                    {
                        const juce::var unwrapped = unwrapStatusPayloadVar(result);
                        auto* obj = unwrapped.getDynamicObject();
                        const bool callOk = (obj == nullptr || !obj->hasProperty("ok")) ? true : (bool)obj->getProperty("ok");
                        juce::String errText = readTrimmedProp(obj, "error");
                        if (errText.isEmpty())
                            errText = readTrimmedProp(obj, "detail");

                        if (!callOk)
                        {
                            safeThis->wasStartingOrLoading = false;
                            safeThis->stopStatusPolling();
                            const juce::String msg = errText.isNotEmpty()
                                ? errText
                                : juce::String("Unable to start local GPU server");
                            safeThis->setLocalGpuStatusBadge("Stopped (" + msg + ")", AppColours::warning);
                            safeThis->tab.setFeedbackMessage("Start GPU error: " + msg, AppColours::warning);
                            return;
                        }

                        const bool alreadyProbed = safeThis->applyServerStatusPayloadInternal(result);
                        const juce::String stateRaw = extractStateRaw(result);
                        const bool explicitNotRunning = (obj != nullptr && obj->hasProperty("running") && !(bool)obj->getProperty("running"));
                        const bool isNonTerminalStartup = stateRaw == "starting"
                            || stateRaw == "loading_weights"
                            || (stateRaw.isEmpty() && !explicitNotRunning);

                        if (isNonTerminalStartup)
                        {
                            safeThis->wasStartingOrLoading = true;
                            safeThis->startStatusPolling(true);
                            safeThis->tab.setFeedbackMessage(
                                "Local GPU Stem Server: " + safeThis->getLocalGpuStatusText(),
                                AppColours::warning);
                        }
                        else if (stateRaw == "error")
                        {
                            safeThis->wasStartingOrLoading = false;
                            safeThis->stopStatusPolling();
                            const juce::String msg = errText.isNotEmpty()
                                ? errText
                                : safeThis->getLocalGpuStatusText();
                            safeThis->tab.setFeedbackMessage("Start GPU error: " + msg, AppColours::warning);
                        }
                        else
                        {
                            safeThis->tab.setFeedbackMessage(
                                "Local GPU Stem Server: " + safeThis->getLocalGpuStatusText(),
                                AppColours::success);
                            if (!alreadyProbed)
                                safeThis->triggerProbe(false);
                        }
                    }
                    else
                    {
                        safeThis->wasStartingOrLoading = false;
                        safeThis->stopStatusPolling();
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Unable to start local GPU server");
                        safeThis->setLocalGpuStatusBadge("Stopped (" + err + ")", AppColours::warning);
                        safeThis->tab.setFeedbackMessage("Start GPU error: " + err, AppColours::warning);
                    }
                });
        }

        void triggerOffloadVram()
        {
            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/offload_vram", juce::var(params.get()),
                [safeThis](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        const juce::var unwrapped = unwrapStatusPayloadVar(result);
                        auto* obj = unwrapped.getDynamicObject();
                        juce::DynamicObject* healthObj = (obj != nullptr && obj->hasProperty("health") && obj->getProperty("health").isObject())
                            ? obj->getProperty("health").getDynamicObject()
                            : nullptr;

                        const bool callOk = (obj == nullptr || !obj->hasProperty("ok"))
                            ? true
                            : (bool)obj->getProperty("ok");
                        const bool busy = (obj != nullptr && obj->hasProperty("busy"))
                            ? (bool)obj->getProperty("busy")
                            : (healthObj != nullptr && healthObj->hasProperty("busy") && (bool)healthObj->getProperty("busy"));
                        const bool offloaded = (obj == nullptr || !obj->hasProperty("offloaded"))
                            ? (!busy && callOk)
                            : (bool)obj->getProperty("offloaded");

                        safeThis->applyServerStatusPayload(result);

                        if (callOk && offloaded && !busy)
                        {
                            safeThis->tab.setFeedbackMessage("GPU VRAM offloaded (0 MB VRAM).", AppColours::mpcAccent);
                        }
                        else
                        {
                            juce::String detailText = readTrimmedProp(obj, "error");
                            if (detailText.isEmpty())
                                detailText = readTrimmedProp(obj, "detail");
                            if (detailText.isEmpty())
                                detailText = readTrimmedProp(healthObj, "error");
                            if (detailText.isEmpty())
                                detailText = readTrimmedProp(healthObj, "detail");

                            if (busy)
                            {
                                if (detailText.isEmpty())
                                    detailText = "GPU server is currently busy (loading weights or generating); wait or click Stop.";
                                else if (!detailText.containsIgnoreCase("busy"))
                                    detailText = "GPU server is currently busy (" + detailText + ").";
                            }
                            else if (detailText.isEmpty())
                            {
                                detailText = "GPU VRAM was not offloaded.";
                            }

                            safeThis->tab.setFeedbackMessage("Free VRAM warning: " + detailText, AppColours::warning);
                        }
                    }
                    else
                    {
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Offload failed");
                        safeThis->tab.setFeedbackMessage("Free VRAM error: " + err, AppColours::warning);
                    }
                });
        }

        void triggerStopLocal()
        {
            wasStartingOrLoading = false;
            ++stopSequence;
            stopStatusPolling();
            setLocalGpuStatusBadge("Stopping...", AppColours::warning);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/stop_local", juce::var(params.get()),
                [safeThis](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        const juce::var unwrapped = unwrapStatusPayloadVar(result);
                        auto* obj = unwrapped.getDynamicObject();
                        const bool callOk = (obj == nullptr || !obj->hasProperty("ok"))
                            ? true
                            : (bool)obj->getProperty("ok");
                        const bool stopped = (obj == nullptr || !obj->hasProperty("stopped"))
                            ? callOk
                            : (bool)obj->getProperty("stopped");
                        juce::String errText = readTrimmedProp(obj, "error");
                        if (errText.isEmpty())
                            errText = readTrimmedProp(obj, "detail");

                        safeThis->applyServerStatusPayload(result);

                        if (callOk && stopped)
                        {
                            if (safeThis->getLocalGpuStatusText() == "Stopping...")
                            {
                                safeThis->setLocalGpuStatusBadge(
                                    safeThis->localInstallDetected ? "Stopped (Local GPU detected)" : "Stopped",
                                    AppColours::textSecondary);
                            }
                            safeThis->tab.setFeedbackMessage("Local GPU Stem Server stopped.", AppColours::textSecondary);
                        }
                        else
                        {
                            const juce::String msg = errText.isNotEmpty()
                                ? errText
                                : juce::String("Local GPU Stem Server did not stop cleanly.");
                            if (safeThis->getLocalGpuStatusText() == "Stopping...")
                                safeThis->setLocalGpuStatusBadge("Stop warning: " + msg, AppColours::warning);
                            safeThis->tab.setFeedbackMessage("Stop GPU warning: " + msg, AppColours::warning);
                        }
                    }
                    else
                    {
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Stop failed");
                        if (safeThis->getLocalGpuStatusText() == "Stopping...")
                            safeThis->setLocalGpuStatusBadge("Stop error: " + err, AppColours::warning);
                        safeThis->tab.setFeedbackMessage("Stop GPU error: " + err, AppColours::warning);
                    }
                });
        }

        void setIdleOffloadPolicy(int idleSeconds)
        {
            const int clamped = juce::jmax(0, idleSeconds);
            currentIdleOffloadSeconds = clamped;
            syncIdleComboToSeconds(clamped);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);
            params->setProperty("idle_offload_seconds", clamped);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/set_idle_policy", juce::var(params.get()),
                [safeThis, clamped](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->applyServerStatusPayload(result);
                        const juce::String desc = (clamped == 0)
                            ? "Never"
                            : (juce::String(clamped / 60) + " min");
                        safeThis->tab.setFeedbackMessage("VRAM idle offload set to " + desc + ".",
                                                         AppColours::success);
                    }
                    else if (errorMessage.trim().isNotEmpty())
                    {
                        safeThis->tab.setFeedbackMessage("Idle policy error: " + errorMessage.trim(),
                                                         AppColours::warning);
                    }
                });
        }

        void triggerExtendIdle(int extendSeconds = 600)
        {
            const int delta = juce::jmax(60, extendSeconds);
            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);
            params->setProperty("extend_seconds", delta);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/set_idle_policy", juce::var(params.get()),
                [safeThis, delta](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->applyServerStatusPayload(result);
                        safeThis->tab.setFeedbackMessage(
                            "Extended GPU VRAM warmth by +" + juce::String(delta / 60) + " min.",
                            AppColours::success);
                    }
                    else if (errorMessage.trim().isNotEmpty())
                    {
                        safeThis->tab.setFeedbackMessage("Extend idle error: " + errorMessage.trim(),
                                                         AppColours::warning);
                    }
                });
        }

        void triggerEnableAndStartLocalGpu()
        {
            selectBackendId("local_gpu_http");
            if (getEndpointUrl().isEmpty())
                endpointInput.setText("http://127.0.0.1:8790", juce::dontSendNotification);
            if (modelIdInput.getText().trim().isEmpty())
                modelIdInput.setText("ace-step-v1", juce::dontSendNotification);
            userEditedInputs = false;
            updateEnableStartBannerVisibility();

            const juce::String backend = getBackendId();
            const juce::String endpoint = getEndpointUrl();
            const juce::String modelId = getModelId();

            setStatusBadge("Enabling Local GPU...", AppColours::textSecondary);
            setLocalGpuStatusBadge("Starting...", AppColours::warning);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);
            params->setProperty("backend", backend);
            params->setProperty("endpoint_url", endpoint);
            params->setProperty("model_id", modelId);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/configure", juce::var(params.get()),
                [safeThis, backend, endpoint, modelId](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->applyProbePayload(result, false);
                        if (safeThis->owner.onNeuralStemConfigSaved)
                            safeThis->owner.onNeuralStemConfigSaved(backend, endpoint, modelId);
                        safeThis->triggerStartLocal();
                    }
                    else
                    {
                        safeThis->wasStartingOrLoading = false;
                        safeThis->stopStatusPolling();
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Enable failed");
                        safeThis->setStatusBadge("Unavailable: " + err, AppColours::warning);
                        safeThis->setLocalGpuStatusBadge("Stopped (" + err + ")", AppColours::warning);
                        safeThis->tab.setFeedbackMessage("Enable Local GPU error: " + err, AppColours::warning);
                    }
                });
        }

        void triggerSave()
        {
            const juce::String backend = getBackendId();
            const juce::String endpoint = getEndpointUrl();
            const juce::String apiKey = apiKeyInput.getText().trim();
            const juce::String modelId = getModelId();

            setStatusBadge("Saving Neural Stems config...", AppColours::textSecondary);

            juce::DynamicObject::Ptr params = new juce::DynamicObject();
            params->setProperty("schema_version", SCHEMA_VERSION);
            params->setProperty("backend", backend);
            params->setProperty("endpoint_url", endpoint);
            params->setProperty("model_id", modelId);
            if (apiKey.isNotEmpty())
                params->setProperty("api_key", apiKey);

            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);
            dispatchStemRpc("stems/configure", juce::var(params.get()),
                [safeThis, backend, endpoint, modelId](bool ok, const juce::var& result, const juce::String& errorMessage)
                {
                    if (safeThis == nullptr)
                        return;
                    if (ok && result.isObject())
                    {
                        safeThis->apiKeyInput.clear();
                        safeThis->userEditedInputs = false;
                        safeThis->applyProbePayload(result, false);
                        safeThis->tab.setFeedbackMessage(
                            "Saved Neural Stems config (" + backend + "): " + safeThis->getStatusText(),
                            safeThis->available ? AppColours::success : AppColours::warning);
                        if (safeThis->owner.onNeuralStemConfigSaved)
                            safeThis->owner.onNeuralStemConfigSaved(backend, endpoint, modelId);
                    }
                    else
                    {
                        safeThis->available = false;
                        const juce::String err = errorMessage.trim().isNotEmpty()
                            ? errorMessage.trim()
                            : juce::String("Save failed");
                        safeThis->setStatusBadge("Unavailable: " + err, AppColours::warning);
                        safeThis->tab.setFeedbackMessage("Neural Stems save error: " + err, AppColours::warning);
                    }
                });
        }

        void paint(juce::Graphics& g) override
        {
            auto bounds = getLocalBounds().toFloat();
            g.setColour(AppColours::surface.brighter(0.04f));
            g.fillRoundedRectangle(bounds, 5.0f);
            g.setColour(AppColours::mpcAccent.withAlpha(0.35f));
            g.drawRoundedRectangle(bounds.reduced(0.5f), 5.0f, 1.0f);

            if (localGpuDividerY > 0)
            {
                g.setColour(AppColours::borderSubtle);
                g.drawHorizontalLine(localGpuDividerY, 10.0f, bounds.getWidth() - 10.0f);
            }
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(8, 8);
            const int labelW = 112;

            // Row 1: Backend ComboBox
            auto row1 = r.removeFromTop(24);
            backendLabel.setBounds(row1.removeFromLeft(labelW));
            row1.removeFromLeft(6);
            backendCombo.setBounds(row1);
            r.removeFromTop(6);

            // Row 2: Endpoint URL
            auto row2 = r.removeFromTop(24);
            endpointLabel.setBounds(row2.removeFromLeft(labelW));
            row2.removeFromLeft(6);
            endpointInput.setBounds(row2);
            r.removeFromTop(6);

            // Row 3: API Key (masked)
            auto row3 = r.removeFromTop(24);
            apiKeyLabel.setBounds(row3.removeFromLeft(labelW));
            row3.removeFromLeft(6);
            apiKeyInput.setBounds(row3);
            r.removeFromTop(6);

            // Row 4: Model ID + license note
            auto row4 = r.removeFromTop(24);
            modelIdLabel.setBounds(row4.removeFromLeft(labelW));
            row4.removeFromLeft(6);
            const int noteW = juce::jmin(200, row4.getWidth() / 2);
            licenseNoteLabel.setBounds(row4.removeFromRight(noteW));
            row4.removeFromRight(6);
            modelIdInput.setBounds(row4);
            r.removeFromTop(8);

            // Row 5: Test Connection + Save Stem Config + live status badge
            auto row5 = r.removeFromTop(24);
            testBtn.setBounds(row5.removeFromLeft(116));
            row5.removeFromLeft(6);
            saveBtn.setBounds(row5.removeFromLeft(126));
            row5.removeFromLeft(10);
            statusBadgeLabel.setBounds(row5);
            r.removeFromTop(6);

            localGpuDividerY = r.getY();
            r.removeFromTop(6);

            // Row 6: Local GPU Server live status badge + VRAM & idle countdown
            auto row6 = r.removeFromTop(22);
            localGpuHeaderLabel.setBounds(row6.removeFromLeft(labelW));
            row6.removeFromLeft(6);
            localGpuStatusLabel.setBounds(row6);
            r.removeFromTop(6);

            // Row 7: Compact local GPU lifecycle buttons
            auto row7 = r.removeFromTop(24);
            const int btnGap = 6;
            const int startW = juce::jmin(92, row7.getWidth() / 4);
            const int offloadW = juce::jmin(92, row7.getWidth() / 4);
            const int stopW = juce::jmin(68, row7.getWidth() / 5);
            startGpuBtn.setBounds(row7.removeFromLeft(startW));
            row7.removeFromLeft(btnGap);
            freeVramBtn.setBounds(row7.removeFromLeft(offloadW));
            row7.removeFromLeft(btnGap);
            stopGpuBtn.setBounds(row7.removeFromLeft(stopW));
            row7.removeFromLeft(btnGap);
            openStatusPageBtn.setBounds(row7.removeFromLeft(juce::jmin(138, row7.getWidth())));
            r.removeFromTop(6);

            // Row 8: VRAM Idle Offload selector + "+10m Extend" button
            auto row8 = r.removeFromTop(24);
            idleOffloadLabel.setBounds(row8.removeFromLeft(labelW));
            row8.removeFromLeft(6);
            extendIdleBtn.setBounds(row8.removeFromRight(juce::jmin(104, row8.getWidth() / 3)));
            row8.removeFromRight(6);
            idleOffloadCombo.setBounds(row8);
            r.removeFromTop(6);

            // Optional Row 9: 1-click "Enable & Start Local GPU" when local install detected & disabled
            if (enableStartLocalGpuBtn.isVisible())
            {
                auto row9 = r.removeFromTop(26);
                enableStartLocalGpuBtn.setBounds(row9);
                r.removeFromTop(6);
            }

            // Bottom Row: Compact Colab / GPU server tip
            hintLabel.setBounds(r.removeFromTop(18));
        }

    private:
        void timerCallback() override
        {
            performStatusPollTick();
        }

        static juce::var unwrapStatusPayloadVar(const juce::var& payload)
        {
            juce::var targetVar = payload;
            if (auto* top = payload.getDynamicObject())
            {
                if (top->hasProperty("result") && top->getProperty("result").isObject())
                {
                    targetVar = top->getProperty("result");
                    top = targetVar.getDynamicObject();
                }
                if (top != nullptr && top->hasProperty("server_status") && top->getProperty("server_status").isObject())
                    targetVar = top->getProperty("server_status");
            }
            return targetVar;
        }

        static juce::String readTrimmedProp(juce::DynamicObject* obj, const char* key)
        {
            if (obj == nullptr || !obj->hasProperty(key))
                return {};
            const auto v = obj->getProperty(key);
            if (v.isVoid() || v.isUndefined())
                return {};
            return v.toString().trim();
        }

        static juce::String extractStateRaw(const juce::var& payload)
        {
            const juce::var targetVar = unwrapStatusPayloadVar(payload);
            auto* obj = targetVar.getDynamicObject();
            if (obj == nullptr)
                return {};
            juce::String s = readTrimmedProp(obj, "state").toLowerCase();
            if (s.isEmpty() && obj->hasProperty("health") && obj->getProperty("health").isObject())
                s = readTrimmedProp(obj->getProperty("health").getDynamicObject(), "state").toLowerCase();
            return s;
        }

        static int comboIdToIdleSeconds(int id) noexcept
        {
            switch (id)
            {
                case 2:  return 900;
                case 3:  return 1800;
                case 4:  return 0;
                case 1:
                default: return 420;
            }
        }

        void syncIdleComboToSeconds(int seconds)
        {
            int targetId = 1;
            if (seconds == 0)
                targetId = 4;
            else if (seconds >= 1500)
                targetId = 3;
            else if (seconds >= 700)
                targetId = 2;
            else
                targetId = 1;

            syncingIdleCombo = true;
            idleOffloadCombo.setSelectedId(targetId, juce::dontSendNotification);
            syncingIdleCombo = false;
        }

        static juce::String formatIdleCountdown(double seconds)
        {
            const int totalSec = juce::jmax(0, static_cast<int>(std::round(seconds)));
            const int mins = totalSec / 60;
            const int rem = totalSec % 60;
            if (mins > 0)
                return juce::String(mins) + "m " + juce::String(rem).paddedLeft('0', 2) + "s";
            return juce::String(rem) + "s";
        }

        void updateEnableStartBannerVisibility()
        {
            const bool shouldShow = localInstallDetected && (getBackendId() == "disabled");
            if (enableStartLocalGpuBtn.isVisible() != shouldShow)
            {
                enableStartLocalGpuBtn.setVisible(shouldShow);
                resized();
                tab.resized();
            }
        }

        void selectBackendId(const juce::String& backendId)
        {
            const auto norm = backendId.trim().toLowerCase();
            int id = 1;
            if (norm == "local_gpu_http")
                id = 2;
            else if (norm == "colab_tunnel")
                id = 3;
            else if (norm == "byok_cloud_api")
                id = 4;
            backendCombo.setSelectedId(id, juce::dontSendNotification);
        }

        void setStatusBadge(const juce::String& text, juce::Colour colour)
        {
            statusBadgeLabel.setText(text, juce::dontSendNotification);
            statusBadgeLabel.setColour(juce::Label::textColourId, colour);
            statusBadgeLabel.repaint();
        }

        void setLocalGpuStatusBadge(const juce::String& text, juce::Colour colour)
        {
            localGpuStatusLabel.setText(text, juce::dontSendNotification);
            localGpuStatusLabel.setColour(juce::Label::textColourId, colour);
            localGpuStatusLabel.repaint();
        }

        void dispatchStemRpc(const juce::String& method,
                             const juce::var& params,
                             AgentSettingsContent::StemRpcResponseCallback onResponse)
        {
            const juce::String reqId = "stem_rpc_" + juce::String(++rpcSeq);
            const juce::var envelope = AgentBridgeClient::buildJsonRpcEnvelope(method, params, reqId);

            if (owner.onStemRpcDispatch)
            {
                owner.onStemRpcDispatch(method, envelope, std::move(onResponse));
                return;
            }

            auto* client = owner.getAgentBridgeClient();
            if (client == nullptr || !client->isNetworkEnabled() || client->getEndpointUrl().isEmpty())
            {
                if (onResponse)
                    onResponse(false, {}, "JSON-RPC bridge offline");
                return;
            }

            const juce::String urlCopy = client->getEndpointUrl();
            const juce::String payloadJson = juce::JSON::toString(envelope, true);
            juce::Component::SafePointer<NeuralStemsCard> safeThis(this);

            std::thread([safeThis, urlCopy, payloadJson, method, reqId, cb = std::move(onResponse)]() mutable {
                AgentBridgeClient::RpcResponse resp;
                resp.method = method;
                resp.requestId = reqId;

                juce::URL url(urlCopy);
                url = url.withPOSTData(payloadJson);

                const int timeoutMs = (method == "stems/start_local")
                    ? 20000
                    : ((method == "stems/stop_local" || method == "stems/offload_vram") ? 10000 : 3500);
                int statusCode = 0;
                auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                                   .withExtraHeaders("Content-Type: application/json\r\n")
                                   .withConnectionTimeoutMs(timeoutMs)
                                   .withStatusCode(&statusCode);

                if (auto stream = url.createInputStream(options))
                {
                    const juce::String body = stream->readEntireStreamAsString();
                    resp = AgentBridgeClient::RpcResponse::fromJsonString(method, reqId, body);
                    if (statusCode >= 400 && resp.ok)
                    {
                        resp.ok = false;
                        resp.errorCode = statusCode;
                        resp.errorMessage = "HTTP status " + juce::String(statusCode);
                    }
                }
                else
                {
                    resp.ok = false;
                    resp.errorCode = -32001;
                    resp.errorMessage = "Unable to connect to JSON-RPC bridge";
                }

                if (!cb)
                    return;

                auto deliver = [safeThis, cb = std::move(cb), resp]() mutable {
                    if (safeThis != nullptr && cb)
                        cb(resp.ok, resp.result, resp.errorMessage);
                };

                if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
                    juce::MessageManager::callAsync(std::move(deliver));
                else
                    deliver();
            }).detach();
        }

        ProvidersAuthTab& tab;
        AgentSettingsContent& owner;
        bool available = false;
        bool userEditedInputs = false;
        bool localInstallDetected = false;
        bool syncingIdleCombo = false;
        bool statusPollInFlight = false;
        bool statusPollActive = false;
        bool wasStartingOrLoading = false;
        int statusPollTicks = 0;
        int statusPollGeneration = 0;
        int stopSequence = 0;
        int currentIdleOffloadSeconds = 420;
        int localGpuDividerY = 0;
        int rpcSeq = 0;

        juce::Label backendLabel;
        juce::ComboBox backendCombo;
        juce::Label endpointLabel;
        juce::TextEditor endpointInput;
        juce::Label apiKeyLabel;
        juce::TextEditor apiKeyInput;
        juce::Label modelIdLabel;
        juce::TextEditor modelIdInput;
        juce::Label licenseNoteLabel;
        juce::TextButton testBtn { "Test Connection" };
        juce::TextButton saveBtn { "Save Stem Config" };
        juce::Label statusBadgeLabel;

        // Slice 16A: Local GPU server management controls
        juce::Label localGpuHeaderLabel;
        juce::Label localGpuStatusLabel;
        juce::TextButton startGpuBtn { "Start GPU" };
        juce::TextButton freeVramBtn { "Free VRAM" };
        juce::TextButton stopGpuBtn { "Stop" };
        juce::TextButton openStatusPageBtn { "Open Status Page" };
        juce::Label idleOffloadLabel;
        juce::ComboBox idleOffloadCombo;
        juce::TextButton extendIdleBtn { "+10m Extend" };
        juce::TextButton enableStartLocalGpuBtn { "Enable & Start Local GPU" };

        juce::Label hintLabel;
    };

    juce::String getSelectedByokPresetKey() const
    {
        switch (byokPresetCombo.getSelectedId())
        {
            case 2:  return "anthropic_api";
            case 3:  return "openai_api";
            case 4:  return "openai_compatible";
            case 1:
            default: return "gemini_api";
        }
    }

    void applyByokPresetDefaults()
    {
        const auto preset = getSelectedByokPresetKey();
        if (preset == "gemini_api")
        {
            byokBaseUrlInput.setTextToShowWhenEmpty("Base URL (default: https://generativelanguage.googleapis.com/v1beta)", AppColours::textSecondary.withAlpha(0.75f));
            byokModelInput.setTextToShowWhenEmpty("Model ID (default: gemini-2.5-flash)", AppColours::textSecondary.withAlpha(0.75f));
        }
        else if (preset == "anthropic_api")
        {
            byokBaseUrlInput.setTextToShowWhenEmpty("Base URL (default: https://api.anthropic.com/v1)", AppColours::textSecondary.withAlpha(0.75f));
            byokModelInput.setTextToShowWhenEmpty("Model ID (default: claude-sonnet-4-20250514)", AppColours::textSecondary.withAlpha(0.75f));
        }
        else if (preset == "openai_api")
        {
            byokBaseUrlInput.setTextToShowWhenEmpty("Base URL (default: https://api.openai.com/v1)", AppColours::textSecondary.withAlpha(0.75f));
            byokModelInput.setTextToShowWhenEmpty("Model ID (default: gpt-4o-mini)", AppColours::textSecondary.withAlpha(0.75f));
        }
        else
        {
            byokBaseUrlInput.setTextToShowWhenEmpty("Base URL (e.g. http://127.0.0.1:8080/v1)", AppColours::textSecondary.withAlpha(0.75f));
            byokModelInput.setTextToShowWhenEmpty("Model ID (e.g. gemma-4-26b-it)", AppColours::textSecondary.withAlpha(0.75f));
        }
    }

    void handleAddByokInstance()
    {
        const auto name = byokNameInput.getText().trim();
        if (name.isEmpty())
            return;

        const auto preset = getSelectedByokPresetKey();
        juce::String baseUrl = byokBaseUrlInput.getText().trim();
        juce::String modelId = byokModelInput.getText().trim();

        if (baseUrl.isEmpty())
        {
            if (preset == "gemini_api")         baseUrl = "https://generativelanguage.googleapis.com/v1beta";
            else if (preset == "anthropic_api") baseUrl = "https://api.anthropic.com/v1";
            else if (preset == "openai_api")    baseUrl = "https://api.openai.com/v1";
            else                                baseUrl = "http://127.0.0.1:8080/v1";
        }
        if (modelId.isEmpty())
        {
            if (preset == "gemini_api")         modelId = "gemini-2.5-flash";
            else if (preset == "anthropic_api") modelId = "claude-sonnet-4-20250514";
            else if (preset == "openai_api")    modelId = "gpt-4o-mini";
            else                                modelId = "gemma-4-26b-it";
        }

        const bool localCompat = (preset == "openai_compatible")
            && (baseUrl.startsWithIgnoreCase("http://127.0.0.1") || baseUrl.startsWithIgnoreCase("http://localhost"));

        juce::DynamicObject::Ptr instObj = new juce::DynamicObject();
        instObj->setProperty("provider_id", makeSlugId(name, "byok"));
        instObj->setProperty("display_name", name);
        instObj->setProperty("driver_kind", "byok_http");
        instObj->setProperty("provider_preset", preset);
        instObj->setProperty("base_url", baseUrl);
        instObj->setProperty("model_id", modelId);
        instObj->setProperty("requires_api_key", !localCompat);
        instObj->setProperty("enabled", true);
        instObj->setProperty("custom", true);

        juce::DynamicObject::Ptr patch = new juce::DynamicObject();
        patch->setProperty("upsert_provider_instance", juce::var(instObj.get()));
        if (owner.onUpdateSettings)
            owner.onUpdateSettings(toJsonString(juce::var(patch.get())));

        setFeedbackMessage("Added BYOK provider instance: " + name, AppColours::success);
        byokNameInput.clear();
        byokModelInput.clear();
        byokBaseUrlInput.clear();
    }

    void handleAddFromRegistry()
    {
        const int idx = registryCombo.getSelectedItemIndex();
        if (idx < 0 || idx >= (int)registryEntries.size())
            return;

        const auto& entry = registryEntries[(size_t)idx];
        juce::DynamicObject::Ptr instObj = new juce::DynamicObject();
        instObj->setProperty("provider_id", entry.registryId);
        instObj->setProperty("display_name", entry.displayName);
        instObj->setProperty("driver_kind", entry.driverKind);
        instObj->setProperty("provider_preset", entry.providerPreset);
        instObj->setProperty("command", entry.command);
        juce::Array<juce::var> argsArr;
        for (const auto& a : entry.args)
            argsArr.add(a);
        instObj->setProperty("args", argsArr);
        instObj->setProperty("base_url", entry.baseUrl);
        instObj->setProperty("model_id", entry.defaultModel);
        instObj->setProperty("requires_api_key", entry.driverKind == "byok_http" && entry.providerPreset != "openai_compatible");
        instObj->setProperty("enabled", true);
        instObj->setProperty("custom", true);

        juce::DynamicObject::Ptr patch = new juce::DynamicObject();
        patch->setProperty("upsert_provider_instance", juce::var(instObj.get()));
        if (owner.onUpdateSettings)
            owner.onUpdateSettings(toJsonString(juce::var(patch.get())));

        setFeedbackMessage("Added from Registry: " + entry.displayName, AppColours::success);
    }

    void handleAddCustomAcp()
    {
        const auto name = acpNameInput.getText().trim();
        const auto rawCmd = acpCmdInput.getText().trim();
        if (name.isEmpty() || rawCmd.isEmpty())
            return;

        auto tokens = juce::StringArray::fromTokens(rawCmd, " ", "\"");
        if (tokens.isEmpty())
            return;

        const juce::String exe = tokens[0].unquoted();
        juce::Array<juce::var> argsArr;
        for (int i = 1; i < tokens.size(); ++i)
            argsArr.add(tokens[i].unquoted());

        juce::DynamicObject::Ptr instObj = new juce::DynamicObject();
        instObj->setProperty("provider_id", makeSlugId(name, "acp"));
        instObj->setProperty("display_name", name);
        instObj->setProperty("driver_kind", "acp_stdio");
        instObj->setProperty("command", exe);
        instObj->setProperty("args", argsArr);
        const auto rawEnv = acpEnvInput.getText().trim();
        if (rawEnv.isNotEmpty())
            instObj->setProperty("env_overrides", parseEnvOverrides(rawEnv));
        instObj->setProperty("enabled", true);
        instObj->setProperty("custom", true);

        juce::DynamicObject::Ptr patch = new juce::DynamicObject();
        patch->setProperty("upsert_provider_instance", juce::var(instObj.get()));
        if (owner.onUpdateSettings)
            owner.onUpdateSettings(toJsonString(juce::var(patch.get())));

        setFeedbackMessage("Added custom ACP host: " + name, AppColours::success);
        acpNameInput.clear();
        acpCmdInput.clear();
        acpEnvInput.clear();
    }

    void timerCallback() override
    {
        const int64_t nowMs = juce::Time::currentTimeMillis();
        for (auto it = inFlightProbeUntilMs.begin(); it != inFlightProbeUntilMs.end(); )
        {
            if (nowMs >= it->second)
            {
                const std::string pid = it->first;
                it = inFlightProbeUntilMs.erase(it);
                if (auto rowIt = byokRowLookup.find(pid); rowIt != byokRowLookup.end() && rowIt->second != nullptr)
                    rowIt->second->setTestInFlight(false);
                if (auto rowIt = acpRowLookup.find(pid); rowIt != acpRowLookup.end() && rowIt->second != nullptr)
                    rowIt->second->setTestInFlight(false);
            }
            else
            {
                ++it;
            }
        }

        for (auto it = inFlightLoginUntilMs.begin(); it != inFlightLoginUntilMs.end(); )
        {
            if (nowMs >= it->second)
            {
                const std::string pid = it->first;
                it = inFlightLoginUntilMs.erase(it);
                if (auto rowIt = acpRowLookup.find(pid); rowIt != acpRowLookup.end() && rowIt->second != nullptr)
                    rowIt->second->setLoginInFlight(false);
            }
            else
            {
                ++it;
            }
        }

        if (inFlightProbeUntilMs.empty() && inFlightLoginUntilMs.empty())
            stopTimer();
    }

    AgentSettingsContent& owner;
    ScrollDetectingViewport viewport;
    juce::Component listContainer;
    bool pendingFocusNeuralStems = false;
    int64_t pendingFocusUntilMs = 0;
    juce::Label commercialPlanHeader;
    CommercialPlanCard commercialPlanCard;
    juce::OwnedArray<juce::Component> rows;
    std::vector<int> rowHeights;
    juce::Label modelStorageHeader;
    ModelStorageCard modelStorageCard;
    juce::Label rsiLocalModelsHeader;
    RsiLocalModelsCard rsiLocalModelsCard;
    juce::Label neuralStemsHeader;
    NeuralStemsCard neuralStemsCard;
    std::unordered_map<std::string, ByokProviderRow*> byokRowLookup;
    std::unordered_map<std::string, AcpProviderRow*> acpRowLookup;
    std::unordered_map<std::string, juce::String> cachedAuthMethodIds;
    std::unordered_map<std::string, int64_t> inFlightProbeUntilMs;
    std::unordered_map<std::string, int64_t> inFlightLoginUntilMs;
    std::vector<RegistryEntry> registryEntries;
    int byokRowCount = 0;
    int acpRowCount = 0;

    // BYOK form (scrollable inside listContainer)
    juce::Label addByokLabel;
    CardPanelFrame addByokCard;
    juce::TextEditor byokNameInput;
    juce::ComboBox byokPresetCombo;
    juce::TextEditor byokModelInput;
    juce::TextEditor byokBaseUrlInput;
    juce::TextButton addByokBtn { "Add BYOK" };

    // Registry + custom ACP form (scrollable inside listContainer)
    juce::Label addAcpLabel;
    CardPanelFrame addAcpCard;
    juce::ComboBox registryCombo;
    juce::TextButton addRegistryBtn { "Add from Registry" };
    juce::TextEditor acpNameInput;
    juce::TextEditor acpCmdInput;
    juce::TextEditor acpEnvInput;
    juce::TextButton addAcpBtn { "Add ACP" };

    // Compact live feedback / OS Credential Manager footer banner
    juce::Label feedbackLabel;
};

//==============================================================================
// Tab 2: Skills & Knowledgebases
//==============================================================================
class AgentSettingsContent::SkillsKbTab : public juce::Component
{
public:
    explicit SkillsKbTab(AgentSettingsContent& p) : owner(p)
    {
        viewport.setViewedComponent(&listContainer, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);

        addSectionLabel.setText("Add Custom Skill", juce::dontSendNotification);
        addSectionLabel.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        addSectionLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        addAndMakeVisible(addSectionLabel);

        styleEditor(skillNameInput, "Skill name (e.g. Vocal Stack Coach)");
        styleEditor(skillInstrInput, "Instruction (e.g. Leave 1-3 kHz pocket for vocals)");
        addAndMakeVisible(skillNameInput);
        addAndMakeVisible(skillInstrInput);

        styleButton(addSkillBtn, true);
        addSkillBtn.onClick = [this]() {
            const auto name = skillNameInput.getText().trim();
            const auto instr = skillInstrInput.getText().trim();
            if (name.isEmpty() || instr.isEmpty())
                return;
            juce::String sid = name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_ ");
            sid = sid.replaceCharacter(' ', '_');
            if (sid.isEmpty())
                sid = "skill_" + juce::Uuid().toString().substring(0, 6);

            juce::DynamicObject::Ptr sObj = new juce::DynamicObject();
            sObj->setProperty("skill_id", sid);
            sObj->setProperty("name", name);
            sObj->setProperty("description", "Custom user skill");
            sObj->setProperty("enabled", true);
            sObj->setProperty("prompt_instructions", instr);

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("upsert_skill", juce::var(sObj.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            skillNameInput.clear();
            skillInstrInput.clear();
        };
        addAndMakeVisible(addSkillBtn);

        addKbLabel.setText("Add Local Markdown Knowledgebase", juce::dontSendNotification);
        addKbLabel.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        addKbLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        addAndMakeVisible(addKbLabel);

        styleEditor(kbNameInput, "KB name (e.g. Studio Mix Notes)");
        styleEditor(kbPathInput, "Path to .md file or folder");
        addAndMakeVisible(kbNameInput);
        addAndMakeVisible(kbPathInput);

        styleButton(addKbBtn, false);
        addKbBtn.onClick = [this]() {
            const auto name = kbNameInput.getText().trim();
            const auto path = kbPathInput.getText().trim();
            if (name.isEmpty() || path.isEmpty())
                return;
            juce::String kid = name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_ ").replaceCharacter(' ', '_');
            if (kid.isEmpty())
                kid = "kb_" + juce::Uuid().toString().substring(0, 6);

            juce::DynamicObject::Ptr kObj = new juce::DynamicObject();
            kObj->setProperty("kb_id", kid);
            kObj->setProperty("name", name);
            kObj->setProperty("description", "User-added local knowledgebase");
            kObj->setProperty("enabled", true);
            kObj->setProperty("kind", path.endsWithIgnoreCase(".md") ? "markdown_file" : "local_folder");
            kObj->setProperty("path_or_uri", path);

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("upsert_kb", juce::var(kObj.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            kbNameInput.clear();
            kbPathInput.clear();
        };
        addAndMakeVisible(addKbBtn);
    }

    void updateFromJson(const juce::var& parsed)
    {
        rows.clear();
        listContainer.removeAllChildren();

        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        auto addHeader = [this](const juce::String& title) {
            auto* lbl = new juce::Label({}, title);
            lbl->setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
            lbl->setColour(juce::Label::textColourId, AppColours::accent);
            rows.add(lbl);
            listContainer.addAndMakeVisible(lbl);
        };

        addHeader("Skills");
        if (auto* arr = obj->getProperty("skills").getArray())
        {
            for (const auto& item : *arr)
            {
                if (auto* s = item.getDynamicObject())
                {
                    const auto sid = s->getProperty("skill_id").toString();
                    const auto name = s->getProperty("name").toString();
                    const auto desc = s->getProperty("description").toString();
                    const bool enabled = (bool)s->getProperty("enabled");
                    const bool isBuiltin = (bool)s->getProperty("builtin");

                    auto* row = new RemovableToggleRow(
                        name + (desc.isNotEmpty() ? (" - " + desc) : ""),
                        enabled,
                        !isBuiltin,
                        [this, sid](bool isNowEnabled) {
                            juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
                            tObj->setProperty("skill_id", sid);
                            tObj->setProperty("enabled", isNowEnabled);
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("toggle_skill", juce::var(tObj.get()));
                            if (owner.onUpdateSettings)
                                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                        },
                        [this, sid]() {
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("remove_skill", sid);
                            if (owner.onUpdateSettings)
                                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                        });
                    rows.add(row);
                    listContainer.addAndMakeVisible(row);
                }
            }
        }

        addHeader("Knowledgebases");
        if (auto* arr = obj->getProperty("knowledgebases").getArray())
        {
            for (const auto& item : *arr)
            {
                if (auto* kb = item.getDynamicObject())
                {
                    const auto kid = kb->getProperty("kb_id").toString();
                    const auto name = kb->getProperty("name").toString();
                    const auto desc = kb->getProperty("description").toString();
                    const bool enabled = (bool)kb->getProperty("enabled");
                    const bool isBuiltin = (bool)kb->getProperty("builtin");

                    auto* row = new RemovableToggleRow(
                        name + (desc.isNotEmpty() ? (" - " + desc) : ""),
                        enabled,
                        !isBuiltin,
                        [this, kid](bool isNowEnabled) {
                            juce::DynamicObject::Ptr kObj = new juce::DynamicObject();
                            kObj->setProperty("kb_id", kid);
                            kObj->setProperty("enabled", isNowEnabled);
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("toggle_kb", juce::var(kObj.get()));
                            if (owner.onUpdateSettings)
                                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                        },
                        [this, kid]() {
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("remove_kb", kid);
                            if (owner.onUpdateSettings)
                                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                        });
                    rows.add(row);
                    listContainer.addAndMakeVisible(row);
                }
            }
        }

        resized();
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(10);

        auto kbForm = b.removeFromBottom(52);
        addKbLabel.setBounds(kbForm.removeFromTop(18));
        kbForm.removeFromTop(4);
        addKbBtn.setBounds(kbForm.removeFromRight(76));
        kbForm.removeFromRight(6);
        const int halfKb = (kbForm.getWidth() - 6) / 2;
        kbNameInput.setBounds(kbForm.removeFromLeft(halfKb));
        kbForm.removeFromLeft(6);
        kbPathInput.setBounds(kbForm);

        b.removeFromBottom(8);

        auto skillForm = b.removeFromBottom(52);
        addSectionLabel.setBounds(skillForm.removeFromTop(18));
        skillForm.removeFromTop(4);
        addSkillBtn.setBounds(skillForm.removeFromRight(76));
        skillForm.removeFromRight(6);
        const int halfSk = (skillForm.getWidth() - 6) / 2;
        skillNameInput.setBounds(skillForm.removeFromLeft(halfSk));
        skillForm.removeFromLeft(6);
        skillInstrInput.setBounds(skillForm);

        b.removeFromBottom(8);
        viewport.setBounds(b);

        const int rowW = juce::jmax(200, viewport.getWidth() - 18);
        int y = 4;
        for (auto* c : rows)
        {
            const int h = dynamic_cast<juce::Label*>(c) != nullptr ? 22 : 26;
            c->setBounds(4, y, rowW - 8, h);
            y += h + 3;
        }
        listContainer.setBounds(0, 0, rowW, juce::jmax(viewport.getHeight(), y + 6));
    }

private:
    AgentSettingsContent& owner;
    juce::Viewport viewport;
    juce::Component listContainer;
    juce::OwnedArray<juce::Component> rows;

    juce::Label addSectionLabel;
    juce::TextEditor skillNameInput;
    juce::TextEditor skillInstrInput;
    juce::TextButton addSkillBtn { "Add Skill" };

    juce::Label addKbLabel;
    juce::TextEditor kbNameInput;
    juce::TextEditor kbPathInput;
    juce::TextButton addKbBtn { "Add KB" };
};

//==============================================================================
// Tab 3: Tools & Permission Policies
//==============================================================================
class AgentSettingsContent::ToolsTab : public juce::Component
{
public:
    explicit ToolsTab(AgentSettingsContent& p) : owner(p)
    {
        viewport.setViewedComponent(&listContainer, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);
    }

    void updateFromJson(const juce::var& parsed)
    {
        rows.clear();
        listContainer.removeAllChildren();
        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        auto* lbl = new juce::Label({}, "Tools & Permission Policies");
        lbl->setFont(juce::Font(juce::FontOptions(12.5f, juce::Font::bold)));
        lbl->setColour(juce::Label::textColourId, AppColours::accent);
        rows.add(lbl);
        listContainer.addAndMakeVisible(lbl);

        if (auto* arr = obj->getProperty("tools").getArray())
        {
            for (const auto& item : *arr)
            {
                if (auto* t = item.getDynamicObject())
                {
                    const auto tid = t->getProperty("tool_id").toString();
                    const auto name = t->getProperty("name").toString();
                    const bool enabled = (bool)t->getProperty("enabled");
                    const auto pol = t->getProperty("permission_policy").toString();

                    auto* row = new ToolRowComponent(owner, tid, name, enabled, pol);
                    rows.add(row);
                    listContainer.addAndMakeVisible(row);
                }
            }
        }

        resized();
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(10);
        viewport.setBounds(b);

        const int rowW = juce::jmax(200, viewport.getWidth() - 18);
        int y = 4;
        for (auto* c : rows)
        {
            const int h = dynamic_cast<juce::Label*>(c) != nullptr ? 22 : 28;
            c->setBounds(4, y, rowW - 8, h);
            y += h + 3;
        }
        listContainer.setBounds(0, 0, rowW, juce::jmax(viewport.getHeight(), y + 6));
    }

private:
    class ToolRowComponent : public juce::Component
    {
    public:
        ToolRowComponent(AgentSettingsContent& p, const juce::String& id, const juce::String& name,
                         bool enabled, const juce::String& policy)
            : owner(p), toolId(id)
        {
            toggle.setButtonText(name);
            toggle.setToggleState(enabled, juce::dontSendNotification);
            toggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            toggle.onClick = [this]() { pushUpdate(); };
            addAndMakeVisible(toggle);

            policyBox.addItem("Allow", 1);
            policyBox.addItem("Ask", 2);
            policyBox.addItem("Deny", 3);
            const int sel = policy == "allow" ? 1 : (policy == "deny" ? 3 : 2);
            policyBox.setSelectedId(sel, juce::dontSendNotification);
            policyBox.onChange = [this]() { pushUpdate(); };
            addAndMakeVisible(policyBox);
        }

        void resized() override
        {
            auto r = getLocalBounds();
            policyBox.setBounds(r.removeFromRight(84).reduced(0, 2));
            r.removeFromRight(6);
            toggle.setBounds(r);
        }

    private:
        void pushUpdate()
        {
            const int id = policyBox.getSelectedId();
            const juce::String pol = (id == 1) ? "allow" : (id == 3 ? "deny" : "ask");
            juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
            tObj->setProperty("tool_id", toolId);
            tObj->setProperty("enabled", toggle.getToggleState());
            tObj->setProperty("permission_policy", pol);
            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("update_tool", juce::var(tObj.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
        }

        AgentSettingsContent& owner;
        juce::String toolId;
        juce::ToggleButton toggle;
        juce::ComboBox policyBox;
    };

    AgentSettingsContent& owner;
    juce::Viewport viewport;
    juce::Component listContainer;
    juce::OwnedArray<juce::Component> rows;
};

//==============================================================================
// Tab 4: Per-ACP-Host Token Usage & Privacy-First Telemetry Opt-In
//==============================================================================
class AgentSettingsContent::UsagePrivacyTab : public juce::Component
{
public:
    explicit UsagePrivacyTab(AgentSettingsContent& p) : owner(p)
    {
        privacyBanner.setText(
            "Privacy Guarantee: Usage tracking stores strictly numeric per-ACP-host counters locally. "
            "No prompts, replies, project names, or file paths are ever stored or exported.",
            juce::dontSendNotification);
        privacyBanner.setFont(juce::Font(juce::FontOptions(11.5f)));
        privacyBanner.setColour(juce::Label::textColourId, AppColours::success);
        addAndMakeVisible(privacyBanner);

        localTrackToggle.setButtonText("Track local per-ACP-host token usage on this device");
        localTrackToggle.setToggleState(true, juce::dontSendNotification);
        localTrackToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
        localTrackToggle.onClick = [this]() { pushTelemetryPatch(); };
        addAndMakeVisible(localTrackToggle);

        telemetryOptInToggle.setButtonText("Opt-in to anonymized numeric telemetry export (OFF by default; zero user data)");
        telemetryOptInToggle.setToggleState(false, juce::dontSendNotification);
        telemetryOptInToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
        telemetryOptInToggle.onClick = [this]() { pushTelemetryPatch(); };
        addAndMakeVisible(telemetryOptInToggle);

        breakdownView.setMultiLine(true);
        breakdownView.setReadOnly(true);
        breakdownView.setScrollbarsShown(true);
        breakdownView.setFont(juce::Font(juce::FontOptions(juce::Font::getDefaultMonospacedFontName(), 12.0f, juce::Font::plain)));
        breakdownView.setColour(juce::TextEditor::backgroundColourId, AppColours::surface.darker(0.18f));
        breakdownView.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
        breakdownView.setText("No usage recorded yet. Send a message in the Producer Agent Rail to inspect per-ACP-host token breakdown.");
        addAndMakeVisible(breakdownView);

        styleButton(refreshBtn, false);
        refreshBtn.onClick = [this]() { if (owner.onRefreshRequested) owner.onRefreshRequested(); };
        addAndMakeVisible(refreshBtn);

        styleButton(resetBtn, false);
        resetBtn.onClick = [this]() { if (owner.onResetUsage) owner.onResetUsage({}); };
        addAndMakeVisible(resetBtn);
    }

    void updateSettingsFromJson(const juce::var& parsed)
    {
        if (auto* obj = parsed.getDynamicObject())
        {
            if (auto* tel = obj->getProperty("telemetry").getDynamicObject())
            {
                localTrackToggle.setToggleState((bool)tel->getProperty("usage_tracking_local_enabled"), juce::dontSendNotification);
                telemetryOptInToggle.setToggleState((bool)tel->getProperty("external_telemetry_opt_in"), juce::dontSendNotification);
            }
        }
    }

    bool hasCommercialPlanControlsForTest() const
    {
        std::function<bool(const juce::Component&)> scan = [&](const juce::Component& comp) -> bool {
            for (int i = 0; i < comp.getNumChildComponents(); ++i)
            {
                const auto* child = comp.getChildComponent(i);
                if (child == nullptr)
                    continue;
                if (dynamic_cast<const juce::ComboBox*>(child) != nullptr)
                    return true;
                if (const auto* lbl = dynamic_cast<const juce::Label*>(child))
                {
                    const auto txt = lbl->getText();
                    if (txt.containsIgnoreCase("Apollo Plan")
                        || txt.containsIgnoreCase("Plan Tier")
                        || txt.containsIgnoreCase("Sponsor Feed")
                        || txt.containsIgnoreCase("API Credits"))
                        return true;
                }
                if (scan(*child))
                    return true;
            }
            return false;
        };
        return scan(*this);
    }

    void updateUsageFromJson(const juce::var& parsed)
    {
        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        juce::String text;
        if (auto* totals = obj->getProperty("totals").getDynamicObject())
        {
            text << "TOTALS  |  Turns: " << (int)totals->getProperty("turn_count")
                 << "  |  Tokens: " << (int)totals->getProperty("total_tokens")
                 << " (" << (int)totals->getProperty("input_tokens") << " in / "
                 << (int)totals->getProperty("output_tokens") << " out / "
                 << (int)totals->getProperty("cached_tokens") << " cached)"
                 << "  |  Est. Cost: $" << juce::String((double)totals->getProperty("estimated_cost_usd"), 4)
                 << "\n----------------------------------------------------------------------\n";
        }

        if (auto* hosts = obj->getProperty("hosts").getArray())
        {
            if (hosts->isEmpty())
            {
                text << "No per-ACP-host turns recorded yet.\n";
            }
            else
            {
                for (const auto& h : *hosts)
                {
                    if (auto* ho = h.getDynamicObject())
                    {
                        text << ho->getProperty("acp_host_id").toString().paddedRight(' ', 18)
                             << " | turns=" << juce::String((int)ho->getProperty("turn_count")).paddedRight(' ', 4)
                             << " | total=" << juce::String((int)ho->getProperty("total_tokens")).paddedRight(' ', 7)
                             << " | in=" << juce::String((int)ho->getProperty("input_tokens")).paddedRight(' ', 6)
                             << " | out=" << juce::String((int)ho->getProperty("output_tokens")).paddedRight(' ', 6)
                             << " | tools=" << (int)ho->getProperty("tool_call_count")
                             << " | avg=" << (int)ho->getProperty("avg_latency_ms") << "ms\n";
                        if (auto* modelsObj = ho->getProperty("models").getDynamicObject())
                        {
                            for (const auto& prop : modelsObj->getProperties())
                            {
                                if (auto* mo = prop.value.getDynamicObject())
                                {
                                    text << "    - " << prop.name.toString().paddedRight(' ', 24)
                                         << " turns=" << (int)mo->getProperty("turns")
                                         << " total=" << (int)mo->getProperty("total_tokens")
                                         << " (in=" << (int)mo->getProperty("input_tokens")
                                         << " / out=" << (int)mo->getProperty("output_tokens") << ")\n";
                                }
                            }
                        }
                    }
                }
            }
        }

        const bool optIn = (bool)obj->getProperty("external_telemetry_opt_in");
        text << "\nExternal Telemetry Export: " << (optIn ? "OPTED IN (strictly numeric, zero user data)" : "DISABLED (local-only)");
        breakdownView.setText(text, false);
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(10);
        privacyBanner.setBounds(b.removeFromTop(36));
        b.removeFromTop(4);
        localTrackToggle.setBounds(b.removeFromTop(24));
        telemetryOptInToggle.setBounds(b.removeFromTop(24));
        b.removeFromTop(8);

        auto bottom = b.removeFromBottom(28);
        refreshBtn.setBounds(bottom.removeFromLeft(90));
        bottom.removeFromLeft(8);
        resetBtn.setBounds(bottom.removeFromLeft(110));

        b.removeFromBottom(6);
        breakdownView.setBounds(b);
    }

private:
    void pushTelemetryPatch()
    {
        juce::DynamicObject::Ptr tel = new juce::DynamicObject();
        tel->setProperty("usage_tracking_local_enabled", localTrackToggle.getToggleState());
        tel->setProperty("external_telemetry_opt_in", telemetryOptInToggle.getToggleState());
        tel->setProperty("include_prompt_content", false);
        juce::DynamicObject::Ptr patch = new juce::DynamicObject();
        patch->setProperty("telemetry", juce::var(tel.get()));
        if (owner.onUpdateSettings)
            owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
    }

    AgentSettingsContent& owner;
    juce::Label privacyBanner;
    juce::ToggleButton localTrackToggle;
    juce::ToggleButton telemetryOptInToggle;
    juce::TextEditor breakdownView;
    juce::TextButton refreshBtn { "Refresh" };
    juce::TextButton resetBtn { "Reset Local Stats" };
};

//==============================================================================
// Tab 5: Persistent & Progressive Memory
//==============================================================================
class AgentSettingsContent::MemoryTab : public juce::Component
{
public:
    explicit MemoryTab(AgentSettingsContent& p) : owner(p)
    {
        learningToggle.setButtonText("Enable progressive studio learning (learns recurring genres, instruments, exclusions)");
        learningToggle.setToggleState(true, juce::dontSendNotification);
        learningToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
        learningToggle.onClick = [this]() {
            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("progressive_learning_enabled", learningToggle.getToggleState());
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
        };
        addAndMakeVisible(learningToggle);

        viewport.setViewedComponent(&listContainer, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);

        styleEditor(rememberInput, "Remember explicit studio rule (e.g. Always leave -6 dB headroom)");
        addAndMakeVisible(rememberInput);

        styleButton(rememberBtn, true);
        rememberBtn.onClick = [this]() {
            const auto val = rememberInput.getText().trim();
            if (val.isEmpty())
                return;
            juce::DynamicObject::Ptr fb = new juce::DynamicObject();
            fb->setProperty("action", "remember");
            fb->setProperty("value", val);
            fb->setProperty("category", "workflow_rule");
            if (owner.onMemoryFeedback)
                owner.onMemoryFeedback(toJsonString(juce::var(fb.get())));
            rememberInput.clear();
        };
        addAndMakeVisible(rememberBtn);

        styleButton(clearAllBtn, false);
        clearAllBtn.onClick = [this]() {
            juce::DynamicObject::Ptr fb = new juce::DynamicObject();
            fb->setProperty("action", "clear");
            if (owner.onMemoryFeedback)
                owner.onMemoryFeedback(toJsonString(juce::var(fb.get())));
        };
        addAndMakeVisible(clearAllBtn);
    }

    void updateSettingsFromJson(const juce::var& parsed)
    {
        if (auto* obj = parsed.getDynamicObject())
            learningToggle.setToggleState((bool)obj->getProperty("progressive_learning_enabled"), juce::dontSendNotification);
    }

    void updateMemoryFromJson(const juce::var& parsed)
    {
        rows.clear();
        listContainer.removeAllChildren();
        auto* obj = parsed.getDynamicObject();
        if (!obj)
            return;

        if (auto* arr = obj->getProperty("memories").getArray())
        {
            if (arr->isEmpty())
            {
                auto* emptyLbl = rows.add(new juce::Label({}, "No memories stored yet. Apollo learns progressively as you produce, or add a rule below."));
                emptyLbl->setColour(juce::Label::textColourId, AppColours::textSecondary);
                listContainer.addAndMakeVisible(emptyLbl);
            }
            else
            {
                for (const auto& item : *arr)
                {
                    if (auto* m = item.getDynamicObject())
                    {
                        const auto mid = m->getProperty("memory_id").toString();
                        const auto val = m->getProperty("value").toString();
                        const auto src = m->getProperty("source").toString();
                        const int confPct = (int)std::round((double)m->getProperty("confidence") * 100.0);

                        auto* row = new MemoryRowComponent(owner, mid, val + "  [" + src + " | " + juce::String(confPct) + "%]");
                        rows.add(row);
                        listContainer.addAndMakeVisible(row);
                    }
                }
            }
        }
        resized();
    }

    void resized() override
    {
        auto b = getLocalBounds().reduced(10);
        learningToggle.setBounds(b.removeFromTop(26));
        b.removeFromTop(6);

        auto bottom = b.removeFromBottom(28);
        clearAllBtn.setBounds(bottom.removeFromRight(80));
        bottom.removeFromRight(6);
        rememberBtn.setBounds(bottom.removeFromRight(86));
        bottom.removeFromRight(6);
        rememberInput.setBounds(bottom);

        b.removeFromBottom(8);
        viewport.setBounds(b);

        const int rowW = juce::jmax(200, viewport.getWidth() - 18);
        int y = 4;
        for (auto* c : rows)
        {
            c->setBounds(4, y, rowW - 8, 26);
            y += 29;
        }
        listContainer.setBounds(0, 0, rowW, juce::jmax(viewport.getHeight(), y + 6));
    }

private:
    class MemoryRowComponent : public juce::Component
    {
    public:
        MemoryRowComponent(AgentSettingsContent& p, const juce::String& id, const juce::String& text)
            : owner(p), memoryId(id)
        {
            label.setText(text, juce::dontSendNotification);
            label.setFont(juce::Font(juce::FontOptions(12.0f)));
            label.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(label);

            styleButton(forgetBtn, false);
            forgetBtn.onClick = [this]() {
                juce::DynamicObject::Ptr fb = new juce::DynamicObject();
                fb->setProperty("action", "forget");
                fb->setProperty("memory_id", memoryId);
                if (owner.onMemoryFeedback)
                    owner.onMemoryFeedback(toJsonString(juce::var(fb.get())));
            };
            addAndMakeVisible(forgetBtn);
        }

        void resized() override
        {
            auto r = getLocalBounds();
            forgetBtn.setBounds(r.removeFromRight(64).reduced(0, 1));
            r.removeFromRight(6);
            label.setBounds(r);
        }

    private:
        AgentSettingsContent& owner;
        juce::String memoryId;
        juce::Label label;
        juce::TextButton forgetBtn { "Forget" };
    };

    AgentSettingsContent& owner;
    juce::ToggleButton learningToggle;
    juce::Viewport viewport;
    juce::Component listContainer;
    juce::OwnedArray<juce::Component> rows;
    juce::TextEditor rememberInput;
    juce::TextButton rememberBtn { "Remember" };
    juce::TextButton clearAllBtn { "Clear All" };
};

//==============================================================================
AgentSettingsContent::AgentSettingsContent()
{
    providersAuthTab = new ProvidersAuthTab(*this);
    skillsKbTab = new SkillsKbTab(*this);
    toolsTab = new ToolsTab(*this);
    usagePrivacyTab = new UsagePrivacyTab(*this);
    memoryTab = new MemoryTab(*this);

    tabs.addTab("Providers & Auth", AppColours::surface, providersAuthTab, true);
    tabs.addTab("Skills & KB", AppColours::surface, skillsKbTab, true);
    tabs.addTab("Tools", AppColours::surface, toolsTab, true);
    tabs.addTab("Usage & Privacy", AppColours::surface, usagePrivacyTab, true);
    tabs.addTab("Memory", AppColours::surface, memoryTab, true);
    addAndMakeVisible(tabs);

    setSize(680, 560);
}

void AgentSettingsContent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);
}

void AgentSettingsContent::resized()
{
    tabs.setBounds(getLocalBounds().reduced(6));
}

void AgentSettingsContent::visibilityChanged()
{
    if (!isVisible())
    {
        if (providersAuthTab != nullptr)
            providersAuthTab->stopNeuralStemStatusPolling();
        return;
    }

    if (!autoStemProbeTriggered)
    {
        if (onStemRpcDispatch != nullptr
            || (bridgeClient != nullptr && bridgeClient->isNetworkEnabled() && bridgeClient->getEndpointUrl().isNotEmpty()))
        {
            probeNeuralStems();
            refreshNeuralStemServerStatus();
        }
    }
}

void AgentSettingsContent::selectProvidersTab()
{
    tabs.setCurrentTabIndex(0);
}

void AgentSettingsContent::selectUsagePrivacyTab()
{
    tabs.setCurrentTabIndex(3);
}

void AgentSettingsContent::setCommercialPlanState(ApolloMonetization::PlanTier tier,
                                                  const juce::String& sponsorFeedUrl,
                                                  int64_t creditsBalanceMicroUsd)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setCommercialPlanState(tier, sponsorFeedUrl, creditsBalanceMicroUsd);
}

ApolloMonetization::PlanTier AgentSettingsContent::getSelectedPlanTier() const
{
    return providersAuthTab != nullptr
        ? providersAuthTab->getSelectedPlanTier()
        : ApolloMonetization::PlanTier::Free;
}

juce::String AgentSettingsContent::getSponsorFeedUrlInput() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getSponsorFeedUrlInput() : juce::String();
}

juce::String AgentSettingsContent::getGatewayCreditsSummaryText() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getGatewayCreditsSummaryText() : juce::String();
}

void AgentSettingsContent::setPlanTierForTesting(ApolloMonetization::PlanTier tier)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setPlanTierForTesting(tier);
}

void AgentSettingsContent::setSponsorFeedUrlForTesting(const juce::String& url)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setSponsorFeedUrlForTesting(url);
}

void AgentSettingsContent::triggerSaveCommercialPlanForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerSaveCommercialPlanForTesting();
}

void AgentSettingsContent::setLicenseState(const ApolloMonetization::LicenseState& state)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setLicenseState(state);
}

juce::String AgentSettingsContent::getLicenseKeyInput() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getLicenseKeyInput() : juce::String();
}

juce::String AgentSettingsContent::getLicenseStatusTextForTest() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getLicenseStatusTextForTest() : juce::String();
}

void AgentSettingsContent::setLicenseKeyInputForTesting(const juce::String& key)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setLicenseKeyInputForTesting(key);
}

void AgentSettingsContent::triggerActivateLicenseForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerActivateLicenseForTesting();
}

void AgentSettingsContent::triggerDeactivateLicenseForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerDeactivateLicenseForTesting();
}

void AgentSettingsContent::setUpdateStatus(const juce::String& statusText,
                                           bool updateAvailable,
                                           const juce::String& latestVersion)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setUpdateStatus(statusText, updateAvailable, latestVersion);
}

void AgentSettingsContent::setFeedbackStatus(const juce::String& message, bool isError)
{
    if (providersAuthTab != nullptr)
    {
        const juce::Colour colour = isError
            ? AppColours::error
            : (message.trimEnd().endsWith("...") ? AppColours::textSecondary : AppColours::success);
        providersAuthTab->setFeedbackMessage(message, colour);
    }
}

juce::String AgentSettingsContent::getUpdateStatusTextForTest() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getUpdateStatusTextForTest() : juce::String();
}

bool AgentSettingsContent::isInstallUpdateEnabledForTest() const
{
    return providersAuthTab != nullptr && providersAuthTab->isInstallUpdateEnabledForTest();
}

void AgentSettingsContent::triggerCheckForUpdatesForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerCheckForUpdatesForTesting();
}

void AgentSettingsContent::triggerInstallUpdateForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerInstallUpdateForTesting();
}

void AgentSettingsContent::focusNeuralStemsSection()
{
    selectProvidersTab();
    if (providersAuthTab != nullptr)
        providersAuthTab->focusNeuralStemsSection();
}

int AgentSettingsContent::getProvidersScrollYForTest() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getScrollYForTest() : 0;
}

int AgentSettingsContent::getNeuralStemsHeaderYForTest() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemsHeaderYForTest() : 0;
}

void AgentSettingsContent::triggerProvidersAsyncRelayoutForTest()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerAsyncRelayoutForTest();
}

int AgentSettingsContent::getProvidersViewportHeightForTest() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getViewportHeightForTest() : 0;
}

bool AgentSettingsContent::isAddByokInsideScrollContentForTest() const
{
    return providersAuthTab != nullptr && providersAuthTab->isAddByokInsideScrollContentForTest();
}

bool AgentSettingsContent::isAddAcpInsideScrollContentForTest() const
{
    return providersAuthTab != nullptr && providersAuthTab->isAddAcpInsideScrollContentForTest();
}

bool AgentSettingsContent::isCommercialPlanInProvidersTabForTest() const
{
    return providersAuthTab != nullptr && providersAuthTab->isCommercialPlanInProvidersTabForTest();
}

bool AgentSettingsContent::isCommercialPlanInUsageTabForTest() const
{
    return usagePrivacyTab != nullptr && usagePrivacyTab->hasCommercialPlanControlsForTest();
}

void AgentSettingsContent::probeNeuralStems()
{
    autoStemProbeTriggered = true;
    if (providersAuthTab != nullptr)
        providersAuthTab->probeNeuralStems();
}

void AgentSettingsContent::saveNeuralStemConfig()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->saveNeuralStemConfig();
}

void AgentSettingsContent::updateNeuralStemProbeJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab != nullptr)
        providersAuthTab->updateNeuralStemProbeFromVar(parsed);
}

juce::String AgentSettingsContent::getNeuralStemBackend() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemBackend() : juce::String("disabled");
}

juce::String AgentSettingsContent::getNeuralStemEndpointUrl() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemEndpointUrl() : juce::String();
}

juce::String AgentSettingsContent::getNeuralStemModelId() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemModelId() : juce::String("ace-step-v1");
}

juce::String AgentSettingsContent::getNeuralStemStatusText() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemStatusText() : juce::String();
}

bool AgentSettingsContent::isNeuralStemAvailable() const
{
    return providersAuthTab != nullptr && providersAuthTab->isNeuralStemAvailable();
}

void AgentSettingsContent::setNeuralStemInputsForTesting(const juce::String& backend,
                                                         const juce::String& endpointUrl,
                                                         const juce::String& apiKey,
                                                         const juce::String& modelId)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setNeuralStemInputsForTesting(backend, endpointUrl, apiKey, modelId);
}

void AgentSettingsContent::triggerNeuralStemProbeForTesting()
{
    probeNeuralStems();
}

void AgentSettingsContent::triggerSaveNeuralStemConfigForTesting()
{
    saveNeuralStemConfig();
}

void AgentSettingsContent::refreshNeuralStemServerStatus()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->refreshNeuralStemServerStatus();
}

void AgentSettingsContent::updateNeuralStemServerStatusJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab != nullptr)
        providersAuthTab->updateNeuralStemServerStatusFromVar(parsed);
}

juce::String AgentSettingsContent::getNeuralStemLocalServerStatusText() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemLocalServerStatusText() : juce::String();
}

int AgentSettingsContent::getNeuralStemIdleOffloadSeconds() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getNeuralStemIdleOffloadSeconds() : 420;
}

bool AgentSettingsContent::isEnableAndStartLocalGpuVisible() const
{
    return providersAuthTab != nullptr && providersAuthTab->isEnableAndStartLocalGpuVisible();
}

void AgentSettingsContent::triggerStartLocalStemServerForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerStartLocalStemServerForTesting();
}

void AgentSettingsContent::triggerOffloadStemVramForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerOffloadStemVramForTesting();
}

void AgentSettingsContent::triggerStopLocalStemServerForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerStopLocalStemServerForTesting();
}

void AgentSettingsContent::triggerExtendStemIdleForTesting(int extendSeconds)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerExtendStemIdleForTesting(extendSeconds);
}

void AgentSettingsContent::setStemIdleOffloadSecondsForTesting(int seconds)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setStemIdleOffloadSecondsForTesting(seconds);
}

void AgentSettingsContent::triggerEnableAndStartLocalGpuForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerEnableAndStartLocalGpuForTesting();
}

bool AgentSettingsContent::isNeuralStemStatusPollingForTest() const
{
    return providersAuthTab != nullptr && providersAuthTab->isNeuralStemStatusPollingForTest();
}

void AgentSettingsContent::triggerNeuralStemPollTickForTest()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerNeuralStemPollTickForTest();
}

int AgentSettingsContent::getByokRowCount() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getByokCount() : 0;
}

int AgentSettingsContent::getAcpRowCount() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getAcpCount() : 0;
}

int AgentSettingsContent::getRegistryEntryCount() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRegistryCount() : 0;
}

juce::String AgentSettingsContent::getFeedbackBannerText() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getFeedbackText() : juce::String();
}

bool AgentSettingsContent::triggerProviderLoginForTesting(const juce::String& providerId)
{
    return providersAuthTab != nullptr && providersAuthTab->triggerProviderLoginForTesting(providerId);
}

bool AgentSettingsContent::triggerProviderProbeForTesting(const juce::String& providerId)
{
    return providersAuthTab != nullptr && providersAuthTab->triggerProviderProbeForTesting(providerId);
}

bool AgentSettingsContent::isProviderLoginInFlight(const juce::String& providerId) const
{
    return providersAuthTab != nullptr && providersAuthTab->isLoginInFlight(providerId);
}

bool AgentSettingsContent::isProviderProbeInFlight(const juce::String& providerId) const
{
    return providersAuthTab != nullptr && providersAuthTab->isProbeInFlight(providerId);
}

juce::String AgentSettingsContent::getProviderLoginButtonLabel(const juce::String& providerId) const
{
    return providersAuthTab != nullptr ? providersAuthTab->getProviderLoginButtonLabel(providerId) : juce::String();
}

juce::String AgentSettingsContent::getProviderTestButtonLabel(const juce::String& providerId) const
{
    return providersAuthTab != nullptr ? providersAuthTab->getProviderTestButtonLabel(providerId) : juce::String();
}

juce::String AgentSettingsContent::getModelStorageDir() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageDir() : juce::String();
}

juce::String AgentSettingsContent::getModelStorageActiveTier() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageActiveTier() : juce::String();
}

juce::String AgentSettingsContent::getModelStorageRemoteEndpoint() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageRemoteEndpoint() : juce::String();
}

juce::String AgentSettingsContent::getModelStorageRemoteModelId() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageRemoteModelId() : juce::String();
}

juce::String AgentSettingsContent::getModelStorageStatusSummary() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageStatusSummary() : juce::String();
}

juce::String AgentSettingsContent::getModelStorageDiscoveredSummary() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageDiscoveredSummary() : juce::String();
}

int AgentSettingsContent::getModelStorageDiscoveredCount() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageDiscoveredCount() : 0;
}

int AgentSettingsContent::getModelStorageTierCount() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getModelStorageTierCount() : 0;
}

bool AgentSettingsContent::isModelStorageRemoteConfigVisible() const
{
    return providersAuthTab != nullptr && providersAuthTab->isModelStorageRemoteConfigVisible();
}

void AgentSettingsContent::setModelStorageInputsForTesting(const juce::String& modelsDir,
                                                           const juce::String& activeTier,
                                                           const juce::String& remoteEndpoint,
                                                           const juce::String& remoteModelId)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setModelStorageInputsForTesting(modelsDir, activeTier, remoteEndpoint, remoteModelId);
}

void AgentSettingsContent::triggerSaveModelStorageForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerSaveModelStorageForTesting();
}

int AgentSettingsContent::getRsiFastLocalBestOfN() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiFastLocalBestOfN() : 2;
}

bool AgentSettingsContent::getRsiFastFrontierHardGateOnly() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiFastFrontierHardGateOnly() : true;
}

double AgentSettingsContent::getRsiDailyUsdCap() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiDailyUsdCap() : 2.0;
}

int AgentSettingsContent::getRsiDailyTokenCap() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiDailyTokenCap() : 250000;
}

bool AgentSettingsContent::getRsiFrontierDistillOptIn() const
{
    return providersAuthTab != nullptr && providersAuthTab->getRsiFrontierDistillOptIn();
}

bool AgentSettingsContent::isRsiDistillProviderAllowed(const juce::String& providerId) const
{
    return providersAuthTab != nullptr && providersAuthTab->isRsiDistillProviderAllowed(providerId);
}

juce::StringArray AgentSettingsContent::getRsiDistillProviderIds() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiDistillProviderIds() : juce::StringArray{};
}

juce::String AgentSettingsContent::getRsiModelRegistryActiveVersion() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiModelRegistryActiveVersion() : juce::String("none");
}

juce::String AgentSettingsContent::getRsiModelRegistryPreviousVersion() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiModelRegistryPreviousVersion() : juce::String("none");
}

double AgentSettingsContent::getRsiModelRegistryRollingFailureRate() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiModelRegistryRollingFailureRate() : 0.0;
}

juce::String AgentSettingsContent::getRsiModelRegistryStatusText() const
{
    return providersAuthTab != nullptr ? providersAuthTab->getRsiModelRegistryStatusText() : juce::String();
}

void AgentSettingsContent::setRsiDistillOptInForTesting(bool optIn)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setRsiDistillOptInForTesting(optIn);
}

bool AgentSettingsContent::setRsiDistillProviderAllowedForTesting(const juce::String& providerId, bool allowed)
{
    return providersAuthTab != nullptr && providersAuthTab->setRsiDistillProviderAllowedForTesting(providerId, allowed);
}

void AgentSettingsContent::setRsiFastLoopInputsForTesting(int bestOfN,
                                                           bool hardGateOnly,
                                                           double dailyUsdCap,
                                                           int dailyTokenCap)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->setRsiFastLoopInputsForTesting(bestOfN, hardGateOnly, dailyUsdCap, dailyTokenCap);
}

void AgentSettingsContent::triggerSaveRsiSettingsForTesting()
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerSaveRsiSettingsForTesting();
}

void AgentSettingsContent::triggerRsiRollbackForTesting(const juce::String& reason)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerRsiRollbackForTesting(reason);
}

void AgentSettingsContent::triggerRsiExportDistillBundleForTesting(const juce::String& outputDir)
{
    if (providersAuthTab != nullptr)
        providersAuthTab->triggerRsiExportDistillBundleForTesting(outputDir);
}

void AgentSettingsContent::updateRsiModelStatusJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab != nullptr)
        providersAuthTab->updateRsiModelStatusFromVar(parsed);
}

void AgentSettingsContent::updateSettingsJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (!parsed.isObject())
        return;
    if (providersAuthTab) providersAuthTab->updateSettingsFromJson(parsed);
    if (skillsKbTab) skillsKbTab->updateFromJson(parsed);
    if (toolsTab) toolsTab->updateFromJson(parsed);
    if (usagePrivacyTab) usagePrivacyTab->updateSettingsFromJson(parsed);
    if (memoryTab) memoryTab->updateSettingsFromJson(parsed);
}

void AgentSettingsContent::updateUsageJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && usagePrivacyTab)
        usagePrivacyTab->updateUsageFromJson(parsed);
}

void AgentSettingsContent::updateMemoryJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && memoryTab)
        memoryTab->updateMemoryFromJson(parsed);
}

void AgentSettingsContent::updateRegistryJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab)
        providersAuthTab->updateRegistryFromJson(parsed);
}

void AgentSettingsContent::updateProbeResultJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab)
        providersAuthTab->updateProbeResultFromJson(parsed);
}

void AgentSettingsContent::updateLoginResultJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (parsed.isObject() && providersAuthTab)
        providersAuthTab->updateLoginResultFromJson(parsed);
}

//==============================================================================
AgentSettingsDialogWindow::AgentSettingsDialogWindow()
    : juce::DialogWindow("Apollo Producer Agent Settings", AppColours::background, true, true)
{
    content = new AgentSettingsContent();
    setContentOwned(content, true);
    setResizable(true, true);
    centreWithSize(680, 560);
}

void AgentSettingsDialogWindow::closeButtonPressed()
{
    setVisible(false);
    if (onClosed)
        onClosed();
}
