"""Slice 22.1 unit tests: commercial tiers, entitlements, sponsor feed config, and C++ header invariants."""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from multimodal_gen.agent_runtime.settings import (
    AgentSettingsStore,
    AgentUserSettings,
    DEFAULT_GATEWAY_PROVIDERS,
    EntitlementConfig,
    MAX_SPONSOR_ROTATION_SECONDS,
    MAX_SPONSOR_VIEW_MS,
    MIN_SPONSOR_ROTATION_SECONDS,
    MIN_SPONSOR_VIEW_MS,
    SponsorFeedConfig,
    is_safe_https_url,
)

REPO_ROOT = Path(__file__).resolve().parents[1]


class TestSafeHttpsUrl:
    @pytest.mark.parametrize(
        "url",
        [
            "https://apollo.audio/feed/sponsor_v1.json",
            "https://www.pluginboutique.com/?utm_source=apollo_desktop&utm_medium=sponsor_card",
            "https://cdn.example.com:8443/v1/slots.json#active",
            "HTTPS://SPLICE.COM/sounds",
        ],
    )
    def test_accepts_safe_https_urls(self, url: str) -> None:
        assert is_safe_https_url(url) is True

    @pytest.mark.parametrize(
        "url",
        [
            "",
            "http://example.com/feed.json",
            "javascript:alert(1)",
            "file:///C:/Windows/System32/cmd.exe",
            "data:text/html,<script>alert(1)</script>",
            "https://",
            "https:///path-only",
            "https://localhost/feed.json",
            "https://user:pass@example.com/feed.json",
            "https://example.com/has space",
            "https://example.com/ctrl\nchar",
            "https://example.com/nonascii-\u00e9",
            "https://example..com/bad",
            "https://example.com:99999/badport",
        ],
    )
    def test_rejects_unsafe_urls(self, url: str) -> None:
        assert is_safe_https_url(url) is False


class TestEntitlementConfig:
    def test_defaults(self) -> None:
        ent = EntitlementConfig()
        assert ent.plan_tier == "free"
        assert ent.sponsors_enabled is True
        assert ent.should_show_sponsors() is True
        assert ent.credits_balance_microusd == 0
        assert ent.monthly_grant_microusd == 0
        assert ent.gateway_providers == list(DEFAULT_GATEWAY_PROVIDERS)
        assert ent.gateway_providers == ["openai", "anthropic", "xai", "google"]
        assert ent.allow_byok_override is True

    @pytest.mark.parametrize("paid_tier", ["pro", "studio", "PRO", "Studio"])
    def test_paid_tiers_force_sponsors_disabled(self, paid_tier: str) -> None:
        ent = EntitlementConfig(plan_tier=paid_tier, sponsors_enabled=True)
        assert ent.plan_tier == paid_tier.lower()
        assert ent.sponsors_enabled is False
        assert ent.should_show_sponsors() is False

    def test_invalid_tier_falls_back_to_free_and_clamps_credits(self) -> None:
        ent = EntitlementConfig(
            plan_tier="enterprise_unknown",
            credits_balance_microusd=-500,
            monthly_grant_microusd=-10,
            gateway_providers=[],
        )
        assert ent.plan_tier == "free"
        assert ent.credits_balance_microusd == 0
        assert ent.monthly_grant_microusd == 0
        assert ent.gateway_providers == ["openai", "anthropic", "xai", "google"]


class TestSponsorFeedConfig:
    def test_defaults_and_floors(self) -> None:
        sf = SponsorFeedConfig()
        assert sf.feed_url == ""
        assert sf.rotation_seconds_floor == MIN_SPONSOR_ROTATION_SECONDS == 30
        assert sf.min_view_ms == MIN_SPONSOR_VIEW_MS == 1000
        assert sf.allow_webview_creatives is False

    def test_clamps_rotation_and_viewability_and_rejects_bad_url(self) -> None:
        sf_low = SponsorFeedConfig(
            feed_url="javascript:alert(1)",
            rotation_seconds_floor=5,
            min_view_ms=250,
            allow_webview_creatives=True,
        )
        assert sf_low.feed_url == ""
        assert sf_low.rotation_seconds_floor == MIN_SPONSOR_ROTATION_SECONDS
        assert sf_low.min_view_ms == MIN_SPONSOR_VIEW_MS
        assert sf_low.allow_webview_creatives is True

        sf_high = SponsorFeedConfig(
            feed_url="https://apollo.audio/sponsors/v1.json",
            rotation_seconds_floor=9999,
            min_view_ms=999999,
        )
        assert sf_high.feed_url == "https://apollo.audio/sponsors/v1.json"
        assert sf_high.rotation_seconds_floor == MAX_SPONSOR_ROTATION_SECONDS
        assert sf_high.min_view_ms == MAX_SPONSOR_VIEW_MS


class TestAgentSettingsStoreCommercialPersistence:
    def test_legacy_settings_file_loads_with_zero_migration_errors(self, tmp_path: Path) -> None:
        settings_path = tmp_path / "agent_settings.json"
        legacy_payload = {
            "schema_version": 1,
            "default_provider_id": "apollo_local",
            "default_agency_mode": "one_click",
            "attach_session_context_by_default": True,
            "progressive_learning_enabled": True,
            "telemetry": {
                "usage_tracking_local_enabled": True,
                "external_telemetry_opt_in": False,
                "include_model_names": True,
                "include_prompt_content": False,
                "retention_days": 90,
            },
        }
        settings_path.write_text(json.dumps(legacy_payload), encoding="utf-8")

        store = AgentSettingsStore(storage_path=settings_path)
        loaded = store.get()
        assert loaded.default_provider_id == "apollo_local"
        assert loaded.entitlement.plan_tier == "free"
        assert loaded.entitlement.sponsors_enabled is True
        assert loaded.entitlement.gateway_providers == ["openai", "anthropic", "xai", "google"]
        assert loaded.entitlement.allow_byok_override is True
        assert loaded.sponsor_feed.feed_url == ""
        assert loaded.sponsor_feed.rotation_seconds_floor == 30
        assert loaded.sponsor_feed.min_view_ms == 1000
        assert loaded.sponsor_feed.allow_webview_creatives is False

    def test_plan_tier_and_sponsor_feed_round_trip(self, tmp_path: Path) -> None:
        settings_path = tmp_path / "agent_settings.json"
        store = AgentSettingsStore(storage_path=settings_path)

        # Free -> Pro disables sponsors
        ent_pro = store.set_plan_tier("pro")
        assert ent_pro.plan_tier == "pro"
        assert ent_pro.sponsors_enabled is False
        assert ent_pro.should_show_sponsors() is False

        # Attempting to enable sponsors on Studio must stay False
        ent_studio = store.update_entitlement(
            {
                "plan_tier": "studio",
                "sponsors_enabled": True,
                "credits_balance_microusd": 15_000_000,
                "monthly_grant_microusd": 20_000_000,
            }
        )
        assert ent_studio.plan_tier == "studio"
        assert ent_studio.sponsors_enabled is False
        assert ent_studio.credits_balance_microusd == 15_000_000
        assert ent_studio.monthly_grant_microusd == 20_000_000

        # Valid HTTPS feed URL persists; unsafe URL is ignored without clobbering
        valid_url = "https://feeds.apollo.audio/sponsor_feed_v1.json"
        sf = store.set_sponsor_feed_url(valid_url)
        assert sf.feed_url == valid_url

        sf_after_bad = store.set_sponsor_feed_url("http://insecure.example.com/feed.json")
        assert sf_after_bad.feed_url == valid_url

        # Reload fresh store from disk to verify atomic persistence
        reloaded = AgentSettingsStore(storage_path=settings_path)
        assert reloaded.get_entitlement().plan_tier == "studio"
        assert reloaded.get_entitlement().sponsors_enabled is False
        assert reloaded.get_entitlement().credits_balance_microusd == 15_000_000
        assert reloaded.get_sponsor_feed().feed_url == valid_url

        # Switching back to Free re-enables sponsors cleanly
        ent_free = reloaded.set_plan_tier("free")
        assert ent_free.plan_tier == "free"
        assert ent_free.sponsors_enabled is True
        assert ent_free.should_show_sponsors() is True

        # Clearing sponsor feed URL reverts to built-in house cards
        sf_cleared = reloaded.set_sponsor_feed_url("")
        assert sf_cleared.feed_url == ""

    def test_to_dict_from_dict_preserves_entitlement_and_sponsor_feed(self) -> None:
        settings = AgentUserSettings()
        settings.entitlement = EntitlementConfig(
            plan_tier="studio",
            credits_balance_microusd=2_500_000,
            monthly_grant_microusd=10_000_000,
            allow_byok_override=True,
        )
        settings.sponsor_feed = SponsorFeedConfig(
            feed_url="https://apollo.audio/feed.json",
            rotation_seconds_floor=45,
            min_view_ms=1500,
            allow_webview_creatives=False,
        )
        restored = AgentUserSettings.from_dict(settings.to_dict())
        assert restored.entitlement.to_dict() == settings.entitlement.to_dict()
        assert restored.sponsor_feed.to_dict() == settings.sponsor_feed.to_dict()


class TestCppOwnedFilesPureAsciiAndContracts:
    @pytest.mark.parametrize(
        "rel_path",
        [
            "juce/Source/Application/SponsorFeedTypes.h",
            "juce/Source/Application/AppState.h",
            "juce/Source/Application/AppState.cpp",
            "juce/Source/UI/Agent/AgentSettingsDialog.h",
            "juce/Source/UI/Agent/AgentSettingsDialog.cpp",
        ],
    )
    def test_owned_cpp_files_are_pure_ascii(self, rel_path: str) -> None:
        raw = (REPO_ROOT / rel_path).read_bytes()
        non_ascii = [b for b in raw if b >= 0x80]
        assert non_ascii == [], f"{rel_path} contains {len(non_ascii)} non-ASCII bytes"

    def test_sponsor_feed_header_exports_required_symbols(self) -> None:
        text = (REPO_ROOT / "juce/Source/Application/SponsorFeedTypes.h").read_text(encoding="ascii")
        for symbol in (
            "namespace ApolloMonetization",
            "enum class PlanTier",
            "struct EntitlementState",
            "struct SponsorSlot",
            "isSafeHttpsUrl",
            "ensureCompliantDisclosureLabel",
            "clampRotationSeconds",
            "clampMinViewMs",
            "parseSponsorFeedJson",
            "buildDefaultHouseSponsorSlots",
            "shouldShowSponsors()",
        ):
            assert symbol in text, f"Missing expected symbol: {symbol}"
