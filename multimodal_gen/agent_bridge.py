"""
Provider-Agnostic Producer Agent Bridge for Apollo.

Provides a clean adapter interface so Apollo's desktop Chat|Builder Agent Rail
works immediately with Apollo's built-in local orchestrator (PromptParser +
Genre DNA + optional Gemma 4 neural planner) while exposing modular slots for
frontier provider Agent SDKs (Claude Agent SDK, OpenAI Codex SDK, Gemini CLI/SDK)
with user subscription authentication.
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass, field
import os
import re
import shutil
from typing import Any, Dict, List, Optional


@dataclass
class AgentTurnRequest:
    """Normalized request for a single producer-agent conversation turn."""

    request_id: str = ""
    message: str = ""
    provider_id: str = "apollo_local"
    mode: str = "chat"  # "chat" | "refine" | "plan"
    active_prompt: str = ""
    negative_prompt: str = ""
    genre: str = ""
    bpm: int = 0
    key: str = ""
    bars: int = 8
    num_takes: int = 1
    tracks: List[str] = field(default_factory=list)
    history: List[Dict[str, str]] = field(default_factory=list)

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "AgentTurnRequest":
        raw_tracks = data.get("tracks") or []
        tracks = [str(t) for t in raw_tracks if str(t).strip()]
        raw_history = data.get("history") or []
        history: List[Dict[str, str]] = []
        for item in raw_history[-8:]:
            if isinstance(item, dict):
                history.append({
                    "role": str(item.get("role", "user")),
                    "text": str(item.get("text", ""))[:400],
                })
        return cls(
            request_id=str(data.get("request_id", "")),
            message=str(data.get("message", "")).strip(),
            provider_id=str(data.get("provider_id", "apollo_local")).strip() or "apollo_local",
            mode=str(data.get("mode", "chat")).strip() or "chat",
            active_prompt=str(data.get("active_prompt", "")).strip(),
            negative_prompt=str(data.get("negative_prompt", "")).strip(),
            genre=str(data.get("genre", "")).strip(),
            bpm=int(data.get("bpm", 0) or 0),
            key=str(data.get("key", "")).strip(),
            bars=int(data.get("bars", 8) or 8),
            num_takes=int(data.get("num_takes", 1) or 1),
            tracks=tracks,
            history=history,
        )


@dataclass
class AgentTurnResponse:
    """Structured reply returned to the desktop Agent Rail."""

    request_id: str
    provider_id: str
    provider_name: str
    reply_text: str
    suggested_prompt: str = ""
    suggested_negative_prompt: str = ""
    suggested_action: str = "none"  # "none" | "generate" | "regenerate" | "analyze"
    suggested_genre: str = ""
    suggested_bpm: int = 0
    suggested_bars: int = 0
    tool_notes: List[str] = field(default_factory=list)
    status: str = "ok"  # "ok" | "auth_required" | "error"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "request_id": self.request_id,
            "provider_id": self.provider_id,
            "provider_name": self.provider_name,
            "reply_text": self.reply_text,
            "suggested_prompt": self.suggested_prompt,
            "suggested_negative_prompt": self.suggested_negative_prompt,
            "suggested_action": self.suggested_action,
            "suggested_genre": self.suggested_genre,
            "suggested_bpm": self.suggested_bpm,
            "suggested_bars": self.suggested_bars,
            "tool_notes": list(self.tool_notes),
            "status": self.status,
        }


@dataclass
class ProviderInfo:
    """Metadata describing an installed or pluggable Agent provider adapter."""

    provider_id: str
    display_name: str
    auth_mode: str  # "local" | "subscription_sdk" | "api_key"
    available: bool
    status_detail: str

    def to_dict(self) -> Dict[str, Any]:
        return {
            "provider_id": self.provider_id,
            "display_name": self.display_name,
            "auth_mode": self.auth_mode,
            "available": self.available,
            "status_detail": self.status_detail,
        }


class AgentProviderAdapter(ABC):
    """Base contract for pluggable Producer Agent providers."""

    provider_id: str = ""
    display_name: str = ""
    auth_mode: str = "local"

    @abstractmethod
    def is_available(self) -> bool:
        """Return True if this provider is authenticated/ready to handle turns."""

    @abstractmethod
    def status_detail(self) -> str:
        """Short human-readable status shown in the Provider selector."""

    @abstractmethod
    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        """Process one user turn and return a structured response."""

    def info(self) -> ProviderInfo:
        return ProviderInfo(
            provider_id=self.provider_id,
            display_name=self.display_name,
            auth_mode=self.auth_mode,
            available=self.is_available(),
            status_detail=self.status_detail(),
        )


# Curated music-production orchestration cues for fast, deterministic offline advice
_GENRE_ORCHESTRATION_KB: Dict[str, Dict[str, Any]] = {
    "ethiopian": {
        "bpm": 106,
        "instruments": ["krar", "masenqo", "washint flute", "kebero percussion", "warm upright bass"],
        "notes": "Use Tezeta or Bati pentatonic phrasing with call-and-response between washint and krar over a 6/8 or syncopated kebero pocket.",
    },
    "eskista": {
        "bpm": 124,
        "instruments": ["kebero drums", "krar", "masenqo", "washint", "punchy sub bass"],
        "notes": "Drive shoulder-dance energy with sharp kebero accents and rhythmic krar ostinatos leaving space in the midrange.",
    },
    "g_funk": {
        "bpm": 92,
        "instruments": ["Moog sine lead", "talkbox/rhodes chords", "deep analog synth bass", "laid-back boom kick & crisp clap"],
        "notes": "Keep a swung 90-96 BPM pocket with portamento high synth lead gliding over warm electric piano voicings.",
    },
    "trap": {
        "bpm": 140,
        "instruments": ["808 glide sub", "crisp trap hi-hats", "dark bell/pluck", "atmospheric pad"],
        "notes": "Anchor half-time snares on beat 3 with sparse dark chords so the 808 glides carry harmonic weight.",
    },
    "lofi": {
        "bpm": 82,
        "instruments": ["warm Rhodes", "dusty jazz drums", "muted upright bass", "vinyl crackle pad"],
        "notes": "Favor maj7/min9 extended chords with gentle swing and low-pass warmth.",
    },
    "boom_bap": {
        "bpm": 90,
        "instruments": ["chopped soul keys", "punchy acoustic kick & snare", "jazz bassline", "horn stabs"],
        "notes": "Lean into dusty swung drum breaks and short rhythmic chord chops.",
    },
    "rnb": {
        "bpm": 96,
        "instruments": ["lush electric piano", "warm sub bass", "finger-snap groove", "velvet vocal pad"],
        "notes": "Build lush 9th/11th chord voicings with clean low-end separation and expressive space.",
    },
    "jazz_hop": {
        "bpm": 88,
        "instruments": ["Rhodes piano", "walking upright bass", "brushed kit", "mellow muted trumpet"],
        "notes": "Pair ii-V-I jazz turnarounds with a steady head-nod hip-hop groove.",
    },
}

_REFINE_VERBS = (
    "make it", "make the", "add ", "remove ", "drop ", "raise ", "lower ",
    "more ", "less ", "warmer", "darker", "brighter", "faster", "slower",
    "change ", "swap ", "replace ", "keep ", "without ", "no ", "switch ",
)

_QUESTION_STARTERS = (
    "what ", "how ", "why ", "which ", "suggest ", "recommend ", "can you explain",
    "help me ", "ideas for", "tips for",
)


class ApolloLocalAdapter(AgentProviderAdapter):
    """Built-in local Apollo producer orchestrator (always available offline)."""

    provider_id = "apollo_local"
    display_name = "Apollo Local"
    auth_mode = "local"

    def is_available(self) -> bool:
        return True

    def status_detail(self) -> str:
        if os.getenv("APOLLO_NEURAL_MODEL") or os.getenv("APOLLO_NEURAL_ENDPOINT"):
            return "Ready (Local Orchestrator + Gemma 4)"
        return "Ready (Built-in Music Knowledge & Parser)"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        msg = request.message.strip()
        if not msg:
            return AgentTurnResponse(
                request_id=request.request_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                reply_text="Tell me what vibe, genre, instruments, or arrangement tweaks you want, and I'll craft a ready-to-render prompt or refine your current track.",
                status="ok",
            )

        lower = msg.lower()
        tool_notes: List[str] = ["Tool: Apollo PromptParser + Genre DNA KB"]

        # Extract explicit BPM / bars if user typed them
        extracted_bpm = self._extract_bpm(lower, fallback=request.bpm)
        extracted_bars = self._extract_bars(lower, fallback=request.bars)
        matched_genre = self._match_genre(lower, fallback=request.genre)

        # Optionally consult PromptParser for key/BPM/instrument cues
        parsed_summary = self._try_parse_prompt(msg)
        if parsed_summary:
            if not extracted_bpm and parsed_summary.get("bpm"):
                extracted_bpm = int(parsed_summary["bpm"])
            if not matched_genre and parsed_summary.get("genre"):
                matched_genre = str(parsed_summary["genre"])

        is_question = msg.endswith("?") or any(lower.startswith(q) for q in _QUESTION_STARTERS)
        is_refinement = bool(request.active_prompt) and (
            request.mode == "refine"
            or any(v in lower for v in _REFINE_VERBS)
        )

        # Handle exclusion phrasing ("no hi-hat rolls", "without brass")
        suggested_negative = request.negative_prompt
        neg_match = re.search(r"\b(?:without|exclude|no)\s+([a-z0-9\-\s]{3,36})", lower)
        if neg_match and is_refinement:
            neg_phrase = neg_match.group(1).strip(" .,!?")
            if neg_phrase and neg_phrase not in suggested_negative.lower():
                suggested_negative = (
                    f"{suggested_negative}, {neg_phrase}" if suggested_negative else neg_phrase
                )
                tool_notes.append(f"Negative prompt updated: {neg_phrase}")

        kb_entry = _GENRE_ORCHESTRATION_KB.get(matched_genre.lower().replace("-", "_").replace(" ", "_"))

        if is_question and not is_refinement:
            if kb_entry:
                inst_list = ", ".join(kb_entry["instruments"])
                target_bpm = extracted_bpm or kb_entry["bpm"]
                suggested_prompt = (
                    f"{matched_genre.replace('_', ' ')} arrangement at {target_bpm} BPM "
                    f"featuring {inst_list}, balanced stereo width and dynamic sections"
                )
                reply = (
                    f"For {matched_genre.replace('_', ' ')} (~{target_bpm} BPM), try pairing {inst_list}. "
                    f"{kb_entry['notes']} Click 'Generate This' below to audition a draft right away."
                )
            else:
                target_bpm = extracted_bpm or 96
                suggested_prompt = f"{msg.rstrip('?')} at {target_bpm} BPM with clear rhythm section, warm harmonic bed, and expressive lead"
                reply = (
                    "Here's a structured arrangement direction you can audition immediately: "
                    "keep bass and kick locked in mono below 120 Hz, separate your chord bed and lead in different octaves, "
                    "and leave space between phrases. Click 'Generate This' to render a draft."
                )

            return AgentTurnResponse(
                request_id=request.request_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                reply_text=reply,
                suggested_prompt=suggested_prompt,
                suggested_negative_prompt=suggested_negative,
                suggested_action="generate",
                suggested_genre=matched_genre,
                suggested_bpm=extracted_bpm or (kb_entry["bpm"] if kb_entry else 0),
                suggested_bars=extracted_bars,
                tool_notes=tool_notes,
                status="ok",
            )

        if is_refinement:
            base = request.active_prompt.strip().rstrip(".")
            merged = f"{base}, {msg}"
            if extracted_bpm and f"{extracted_bpm} bpm" not in merged.lower():
                merged = re.sub(r"\b\d{2,3}\s*bpm\b", f"{extracted_bpm} BPM", merged, flags=re.IGNORECASE)
                if f"{extracted_bpm} bpm" not in merged.lower():
                    merged = f"{merged}, {extracted_bpm} BPM"
            tool_notes.append("Action: Merged refinement onto active prompt")
            reply = (
                f"Refined your active prompt with: \"{msg}\"."
                + (f" Target tempo: {extracted_bpm} BPM." if extracted_bpm else "")
                + " Click 'Generate This' to render the updated version."
            )
            return AgentTurnResponse(
                request_id=request.request_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                reply_text=reply,
                suggested_prompt=merged,
                suggested_negative_prompt=suggested_negative,
                suggested_action="generate",
                suggested_genre=matched_genre,
                suggested_bpm=extracted_bpm,
                suggested_bars=extracted_bars,
                tool_notes=tool_notes,
                status="ok",
            )

        # Fresh music generation prompt: structure & polish while preserving user intent
        polished = msg
        if kb_entry and not any(inst.split()[0].lower() in lower for inst in kb_entry["instruments"]):
            polished = f"{msg} (with {', '.join(kb_entry['instruments'][:3])})"
        if extracted_bpm and "bpm" not in lower:
            polished = f"{polished}, {extracted_bpm} BPM"

        reply = (
            f"Prepared production prompt"
            + (f" [{matched_genre.replace('_', ' ')}]" if matched_genre else "")
            + (f" at {extracted_bpm} BPM" if extracted_bpm else "")
            + f" ({extracted_bars} bars)."
            + (f" Tip: {kb_entry['notes']}" if kb_entry else " Ready to generate or refine further.")
        )
        return AgentTurnResponse(
            request_id=request.request_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            reply_text=reply,
            suggested_prompt=polished,
            suggested_negative_prompt=suggested_negative,
            suggested_action="generate",
            suggested_genre=matched_genre,
            suggested_bpm=extracted_bpm,
            suggested_bars=extracted_bars,
            tool_notes=tool_notes,
            status="ok",
        )

    @staticmethod
    def _extract_bpm(text_lower: str, fallback: int = 0) -> int:
        m = re.search(r"\b(\d{2,3})\s*bpm\b", text_lower)
        if m:
            val = int(m.group(1))
            if 40 <= val <= 240:
                return val
        if "faster" in text_lower and fallback > 0:
            return min(220, fallback + 10)
        if "slower" in text_lower and fallback > 0:
            return max(50, fallback - 10)
        return fallback

    @staticmethod
    def _extract_bars(text_lower: str, fallback: int = 8) -> int:
        m = re.search(r"\b(4|8|12|16|24|32)\s*bars?\b", text_lower)
        if m:
            return int(m.group(1))
        return fallback

    @staticmethod
    def _match_genre(text_lower: str, fallback: str = "") -> str:
        aliases = {
            "eskista": ("eskista",),
            "ethiopian": ("ethiopian", "tizita", "tezeta", "bati", "ethio"),
            "g_funk": ("g-funk", "g funk", "gfunk", "west coast"),
            "trap": ("trap", "808"),
            "lofi": ("lo-fi", "lofi", "chillhop"),
            "boom_bap": ("boom bap", "boombap"),
            "rnb": ("r&b", "rnb", "neo soul"),
            "jazz_hop": ("jazz hop", "jazzhop", "jazz"),
        }
        for genre_id, words in aliases.items():
            if any(w in text_lower for w in words):
                return genre_id
        return fallback

    @staticmethod
    def _try_parse_prompt(prompt: str) -> Dict[str, Any]:
        try:
            from multimodal_gen.prompt_parser import PromptParser

            parsed = PromptParser().parse(prompt)
            return {
                "bpm": getattr(parsed, "bpm", 0) or 0,
                "genre": getattr(parsed, "genre", "") or "",
                "key": getattr(parsed, "key", "") or "",
            }
        except Exception:
            return {}


class FrontierSDKStubAdapter(AgentProviderAdapter):
    """
    Modular placeholder adapter for frontier subscription Agent SDKs
    (Claude Agent SDK, OpenAI Codex SDK, Gemini CLI/SDK).

    Detects local CLI/env availability and returns clear sign-in guidance
    until the dedicated provider SDK integration phase is connected.
    """

    def __init__(
        self,
        provider_id: str,
        display_name: str,
        cli_binary: str,
        env_var: str,
        auth_hint: str,
    ):
        self.provider_id = provider_id
        self.display_name = display_name
        self.auth_mode = "subscription_sdk"
        self._cli_binary = cli_binary
        self._env_var = env_var
        self._auth_hint = auth_hint

    def is_available(self) -> bool:
        return bool(os.getenv(self._env_var) or shutil.which(self._cli_binary))

    def status_detail(self) -> str:
        if self.is_available():
            return f"CLI/Key detected - SDK adapter ready to connect ({self._auth_hint})"
        return f"Not connected - {self._auth_hint}"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        # Delegate prompt preparation to ApolloLocal so the user still gets an actionable
        # draft immediately, while clearly flagging that subscription SDK sign-in is pending.
        local_fallback = ApolloLocalAdapter().run_turn(request)
        return AgentTurnResponse(
            request_id=request.request_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            reply_text=(
                f"{self.display_name} subscription bridge is not signed in yet ({self._auth_hint}). "
                f"Prepared a local Apollo draft in the meantime:\n\n{local_fallback.reply_text}"
            ),
            suggested_prompt=local_fallback.suggested_prompt,
            suggested_negative_prompt=local_fallback.suggested_negative_prompt,
            suggested_action=local_fallback.suggested_action,
            suggested_genre=local_fallback.suggested_genre,
            suggested_bpm=local_fallback.suggested_bpm,
            suggested_bars=local_fallback.suggested_bars,
            tool_notes=[f"Provider: {self.display_name} (pending SDK sign-in)", *local_fallback.tool_notes],
            status="auth_required",
        )


class AgentBridgeRegistry:
    """Registry managing active and pluggable Producer Agent providers."""

    def __init__(self) -> None:
        self._adapters: Dict[str, AgentProviderAdapter] = {}
        self.register(ApolloLocalAdapter())
        self.register(
            FrontierSDKStubAdapter(
                provider_id="claude_sdk",
                display_name="Claude Agent SDK",
                cli_binary="claude",
                env_var="ANTHROPIC_API_KEY",
                auth_hint="connect Claude subscription / Agent SDK",
            )
        )
        self.register(
            FrontierSDKStubAdapter(
                provider_id="openai_codex",
                display_name="OpenAI Codex SDK",
                cli_binary="codex",
                env_var="OPENAI_API_KEY",
                auth_hint="connect ChatGPT/Codex subscription SDK",
            )
        )
        self.register(
            FrontierSDKStubAdapter(
                provider_id="gemini_cli",
                display_name="Gemini SDK / CLI",
                cli_binary="gemini",
                env_var="GEMINI_API_KEY",
                auth_hint="connect Gemini subscription / CLI",
            )
        )

    def register(self, adapter: AgentProviderAdapter) -> None:
        self._adapters[adapter.provider_id] = adapter

    def list_providers(self) -> List[Dict[str, Any]]:
        return [adapter.info().to_dict() for adapter in self._adapters.values()]

    def get(self, provider_id: str) -> AgentProviderAdapter:
        return self._adapters.get(provider_id) or self._adapters["apollo_local"]

    def handle_turn(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        req = AgentTurnRequest.from_dict(payload)
        adapter = self.get(req.provider_id)
        resp = adapter.run_turn(req)
        return resp.to_dict()


_DEFAULT_REGISTRY: Optional[AgentBridgeRegistry] = None


def get_agent_bridge() -> AgentBridgeRegistry:
    """Return the singleton provider-agnostic AgentBridgeRegistry."""
    global _DEFAULT_REGISTRY
    if _DEFAULT_REGISTRY is None:
        _DEFAULT_REGISTRY = AgentBridgeRegistry()
    return _DEFAULT_REGISTRY
