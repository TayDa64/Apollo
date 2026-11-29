/*
  ==============================================================================

    AgentSettingsDialog.cpp

    Implementation of the 4-tab native JUCE Agent Settings / Usage / Memory dialog.

  ==============================================================================
*/

#include "AgentSettingsDialog.h"
#include "../Theme/ColourScheme.h"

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
        ed.setFont(juce::Font(juce::FontOptions(12.5f)));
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
// Tab 1: Skills & Knowledgebases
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
// Tab 2: Tools & Universal ACP Hosts
//==============================================================================
class AgentSettingsContent::ToolsAcpTab : public juce::Component
{
public:
    explicit ToolsAcpTab(AgentSettingsContent& p) : owner(p)
    {
        viewport.setViewedComponent(&listContainer, false);
        viewport.setScrollBarsShown(true, false);
        addAndMakeVisible(viewport);

        addHostLabel.setText("Add Custom ACP Stdio CLI Host", juce::dontSendNotification);
        addHostLabel.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        addHostLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        addAndMakeVisible(addHostLabel);

        styleEditor(hostNameInput, "Display name (e.g. Local Claude ACP)");
        styleEditor(hostCmdInput, "CLI command (e.g. gemini --experimental-acp)");
        addAndMakeVisible(hostNameInput);
        addAndMakeVisible(hostCmdInput);

        styleButton(addHostBtn, true);
        addHostBtn.onClick = [this]() {
            const auto name = hostNameInput.getText().trim();
            const auto rawCmd = hostCmdInput.getText().trim();
            if (name.isEmpty() || rawCmd.isEmpty())
                return;

            auto tokens = juce::StringArray::fromTokens(rawCmd, " ", "\"");
            if (tokens.isEmpty())
                return;
            const juce::String exe = tokens[0].unquoted();
            juce::Array<juce::var> argsArr;
            for (int i = 1; i < tokens.size(); ++i)
                argsArr.add(tokens[i].unquoted());

            juce::String hid = name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_ ").replaceCharacter(' ', '_');
            if (hid.isEmpty())
                hid = "acp_" + juce::Uuid().toString().substring(0, 6);

            juce::DynamicObject::Ptr hObj = new juce::DynamicObject();
            hObj->setProperty("host_id", hid);
            hObj->setProperty("display_name", name);
            hObj->setProperty("command", exe);
            hObj->setProperty("args", argsArr);
            hObj->setProperty("enabled", true);
            hObj->setProperty("custom", true);

            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
            patch->setProperty("upsert_acp_host", juce::var(hObj.get()));
            if (owner.onUpdateSettings)
                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
            hostNameInput.clear();
            hostCmdInput.clear();
        };
        addAndMakeVisible(addHostBtn);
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

        addHeader("Tools & Permission Policies");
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

        addHeader("Universal ACP Stdio Hosts (Reuses Subscription CLI Login)");
        if (auto* arr = obj->getProperty("acp_hosts").getArray())
        {
            for (const auto& item : *arr)
            {
                if (auto* h = item.getDynamicObject())
                {
                    const auto name = h->getProperty("display_name").toString();
                    const auto cmd = h->getProperty("command").toString();
                    const bool enabled = (bool)h->getProperty("enabled");
                    const bool isCustom = (bool)h->getProperty("custom");
                    const auto hid = h->getProperty("host_id").toString();

                    auto* row = new RemovableToggleRow(
                        name + "  [" + cmd + "]",
                        enabled,
                        isCustom,
                        [this, hid](bool isNowEnabled) {
                            juce::DynamicObject::Ptr hObj = new juce::DynamicObject();
                            hObj->setProperty("host_id", hid);
                            hObj->setProperty("enabled", isNowEnabled);
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("toggle_acp_host", juce::var(hObj.get()));
                            if (owner.onUpdateSettings)
                                owner.onUpdateSettings(toJsonString(juce::var(patch.get())));
                        },
                        [this, hid]() {
                            juce::DynamicObject::Ptr patch = new juce::DynamicObject();
                            patch->setProperty("remove_acp_host", hid);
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
        auto form = b.removeFromBottom(52);
        addHostLabel.setBounds(form.removeFromTop(18));
        form.removeFromTop(4);
        addHostBtn.setBounds(form.removeFromRight(84));
        form.removeFromRight(6);
        const int halfW = (form.getWidth() - 6) / 2;
        hostNameInput.setBounds(form.removeFromLeft(halfW));
        form.removeFromLeft(6);
        hostCmdInput.setBounds(form);

        b.removeFromBottom(8);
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

    juce::Label addHostLabel;
    juce::TextEditor hostNameInput;
    juce::TextEditor hostCmdInput;
    juce::TextButton addHostBtn { "Add Host" };
};

//==============================================================================
// Tab 3: Per-ACP-Host Token Usage & Privacy-First Telemetry Opt-In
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
        b.removeFromTop(6);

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
// Tab 4: Persistent & Progressive Memory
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
    skillsKbTab = new SkillsKbTab(*this);
    toolsAcpTab = new ToolsAcpTab(*this);
    usagePrivacyTab = new UsagePrivacyTab(*this);
    memoryTab = new MemoryTab(*this);

    tabs.addTab("Skills & KB", AppColours::surface, skillsKbTab, true);
    tabs.addTab("Tools & ACP", AppColours::surface, toolsAcpTab, true);
    tabs.addTab("Usage & Privacy", AppColours::surface, usagePrivacyTab, true);
    tabs.addTab("Memory", AppColours::surface, memoryTab, true);
    addAndMakeVisible(tabs);

    setSize(620, 460);
}

void AgentSettingsContent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);
}

void AgentSettingsContent::resized()
{
    tabs.setBounds(getLocalBounds().reduced(6));
}

void AgentSettingsContent::updateSettingsJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    if (!parsed.isObject())
        return;
    if (skillsKbTab) skillsKbTab->updateFromJson(parsed);
    if (toolsAcpTab) toolsAcpTab->updateFromJson(parsed);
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

//==============================================================================
AgentSettingsDialogWindow::AgentSettingsDialogWindow()
    : juce::DialogWindow("Apollo Producer Agent Settings", AppColours::background, true, true)
{
    content = new AgentSettingsContent();
    setContentOwned(content, true);
    setResizable(true, true);
    centreWithSize(640, 480);
}

void AgentSettingsDialogWindow::closeButtonPressed()
{
    setVisible(false);
    if (onClosed)
        onClosed();
}
