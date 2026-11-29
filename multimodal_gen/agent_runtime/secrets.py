"""
Zero-dependency OS Credential Store for Apollo Producer Agent BYOK providers.

Security invariants:
- Raw API keys are stored ONLY in the OS Credential Manager (Windows CredMan
  via Win32 `advapi32.dll` `CredWriteW` / `CredReadW` / `CredDeleteW` / `CredFree`)
  or process-local environment variables — NEVER written to `agent_settings.json`,
  `agent_usage.json`, `agent_memory.json`, OSC responses, or log files.
- Unit tests use an injectable `InMemorySecretStore` (and `PYTEST_CURRENT_TEST`
  defaults to in-memory isolation unless `WindowsCredentialStore` is instantiated
  explicitly).
"""

from __future__ import annotations

from abc import ABC, abstractmethod
import ctypes
from ctypes import wintypes
import os
import re
import threading
from typing import Any, Dict, Iterable, Optional, Tuple


CRED_TYPE_GENERIC = 1
CRED_PERSIST_SESSION = 1
CRED_PERSIST_LOCAL_MACHINE = 2
CRED_PERSIST_ENTERPRISE = 3
ERROR_NOT_FOUND = 1168

SECRET_TARGET_PREFIX = "Apollo/AgentProvider/"

PRESET_ENV_VARS: Dict[str, Tuple[str, ...]] = {
    "gemini_api": ("GEMINI_API_KEY", "GOOGLE_API_KEY"),
    "anthropic_api": ("ANTHROPIC_API_KEY",),
    "openai_api": ("OPENAI_API_KEY",),
    "openai_compatible": (),
}

_FORBIDDEN_SECRET_KEYS = frozenset({
    "api_key",
    "apikey",
    "secret",
    "secret_key",
    "access_token",
    "auth_token",
    "bearer_token",
    "credential",
    "password",
})


def sanitize_provider_secret_id(provider_id: str) -> str:
    """Sanitize a provider_id into a safe credential target suffix."""
    cleaned = re.sub(r"[^A-Za-z0-9._\-]+", "_", str(provider_id or "").strip()).strip("_")
    return (cleaned or "default")[:96]


def credential_target_name(provider_id: str) -> str:
    """Return canonical Windows CredMan target name for a provider_id."""
    return f"{SECRET_TARGET_PREFIX}{sanitize_provider_secret_id(provider_id)}"


def strip_secret_fields(data: Dict[str, Any]) -> Dict[str, Any]:
    """Return a shallow copy of *data* with any raw secret/API-key fields stripped."""
    return {
        k: v
        for k, v in data.items()
        if str(k).strip().lower() not in _FORBIDDEN_SECRET_KEYS
    }


def redact_secrets(text: str, secrets: Iterable[str]) -> str:
    """Replace any non-empty secret tokens in *text* with a safe redaction marker."""
    out = str(text or "")
    for secret in secrets:
        s = str(secret or "").strip()
        if len(s) >= 6 and s in out:
            out = out.replace(s, "[REDACTED]")
    return out


class SecretStore(ABC):
    """Abstract credential store for provider API keys."""

    backend_name: str = "abstract"

    @abstractmethod
    def get_secret(self, provider_id: str) -> Optional[str]:
        """Return the stored API key for *provider_id*, or None if absent."""

    @abstractmethod
    def set_secret(self, provider_id: str, secret: str) -> None:
        """Persist *secret* for *provider_id* (or delete if blank)."""

    @abstractmethod
    def delete_secret(self, provider_id: str) -> bool:
        """Remove the stored API key for *provider_id*. Returns True if removed."""

    def has_secret(self, provider_id: str) -> bool:
        val = self.get_secret(provider_id)
        return bool(val and val.strip())

    def resolve_api_key(
        self,
        provider_id: str,
        provider_preset: str = "",
        api_key_env: str = "",
        base_url: str = "",
        allow_env_fallback: bool = True,
    ) -> Tuple[Optional[str], str]:
        """
        Resolve the effective API key and its source label.
        Priority:
          1. Stored OS / SecretStore credential for `provider_id`
          2. Explicit `api_key_env` environment variable
          3. Standard preset env var (`GEMINI_API_KEY`, `ANTHROPIC_API_KEY`,
             `OPENAI_API_KEY`, or `OPENROUTER_API_KEY` for OpenRouter endpoints)
        Returns `(api_key_or_None, source_label)`.
        """
        stored = self.get_secret(provider_id)
        if stored and stored.strip():
            return stored.strip(), self.backend_name

        if not allow_env_fallback:
            return None, ""

        candidate_vars = []
        if api_key_env and api_key_env.strip():
            candidate_vars.append(api_key_env.strip())
        preset_key = str(provider_preset or "").strip().lower()
        for env_name in PRESET_ENV_VARS.get(preset_key, ()):
            if env_name not in candidate_vars:
                candidate_vars.append(env_name)
        if preset_key == "openai_compatible":
            low_url = str(base_url or "").lower()
            low_pid = str(provider_id or "").lower()
            if ("openrouter" in low_url or "openrouter" in low_pid) and "OPENROUTER_API_KEY" not in candidate_vars:
                candidate_vars.append("OPENROUTER_API_KEY")

        for env_name in candidate_vars:
            val = os.getenv(env_name, "").strip()
            if val:
                return val, f"env:{env_name}"

        return None, ""


class InMemorySecretStore(SecretStore):
    """Thread-safe in-memory credential store for unit tests and non-Windows fallback."""

    backend_name = "memory"

    def __init__(self, initial: Optional[Dict[str, str]] = None) -> None:
        self._lock = threading.RLock()
        self._secrets: Dict[str, str] = {}
        if initial:
            for pid, val in initial.items():
                if val and str(val).strip():
                    self._secrets[sanitize_provider_secret_id(pid)] = str(val).strip()

    def get_secret(self, provider_id: str) -> Optional[str]:
        key = sanitize_provider_secret_id(provider_id)
        with self._lock:
            return self._secrets.get(key)

    def set_secret(self, provider_id: str, secret: str) -> None:
        key = sanitize_provider_secret_id(provider_id)
        cleaned = str(secret or "").strip()
        with self._lock:
            if not cleaned:
                self._secrets.pop(key, None)
            else:
                self._secrets[key] = cleaned

    def delete_secret(self, provider_id: str) -> bool:
        key = sanitize_provider_secret_id(provider_id)
        with self._lock:
            return self._secrets.pop(key, None) is not None


class _FILETIME(ctypes.Structure):
    _fields_ = [
        ("dwLowDateTime", wintypes.DWORD),
        ("dwHighDateTime", wintypes.DWORD),
    ]


class _CREDENTIAL_ATTRIBUTEW(ctypes.Structure):
    _fields_ = [
        ("Keyword", wintypes.LPWSTR),
        ("Flags", wintypes.DWORD),
        ("ValueSize", wintypes.DWORD),
        ("Value", ctypes.POINTER(ctypes.c_ubyte)),
    ]


class _CREDENTIALW(ctypes.Structure):
    _fields_ = [
        ("Flags", wintypes.DWORD),
        ("Type", wintypes.DWORD),
        ("TargetName", wintypes.LPWSTR),
        ("Comment", wintypes.LPWSTR),
        ("LastWritten", _FILETIME),
        ("CredentialBlobSize", wintypes.DWORD),
        ("CredentialBlob", ctypes.POINTER(ctypes.c_ubyte)),
        ("Persist", wintypes.DWORD),
        ("AttributeCount", wintypes.DWORD),
        ("Attributes", ctypes.POINTER(_CREDENTIAL_ATTRIBUTEW)),
        ("TargetAlias", wintypes.LPWSTR),
        ("UserName", wintypes.LPWSTR),
    ]


_PCREDENTIALW = ctypes.POINTER(_CREDENTIALW)


class WindowsCredentialStore(SecretStore):
    """
    Zero-dependency Windows Credential Manager store via Win32 `advapi32.dll`.
    Stores generic UTF-16LE credentials under `Apollo/AgentProvider/<provider_id>`.
    """

    backend_name = "windows_credman"

    def __init__(self, target_prefix: str = SECRET_TARGET_PREFIX) -> None:
        if os.name != "nt":
            raise RuntimeError("WindowsCredentialStore is only supported on Windows.")
        self._prefix = target_prefix
        self._lock = threading.RLock()
        self._advapi32 = ctypes.WinDLL("advapi32", use_last_error=True)

        self._cred_write = self._advapi32.CredWriteW
        self._cred_write.argtypes = [_PCREDENTIALW, wintypes.DWORD]
        self._cred_write.restype = wintypes.BOOL

        self._cred_read = self._advapi32.CredReadW
        self._cred_read.argtypes = [
            wintypes.LPCWSTR,
            wintypes.DWORD,
            wintypes.DWORD,
            ctypes.POINTER(_PCREDENTIALW),
        ]
        self._cred_read.restype = wintypes.BOOL

        self._cred_delete = self._advapi32.CredDeleteW
        self._cred_delete.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD]
        self._cred_delete.restype = wintypes.BOOL

        self._cred_free = self._advapi32.CredFree
        self._cred_free.argtypes = [wintypes.LPVOID]
        self._cred_free.restype = None

    def _target(self, provider_id: str) -> str:
        return f"{self._prefix}{sanitize_provider_secret_id(provider_id)}"

    def get_secret(self, provider_id: str) -> Optional[str]:
        target = self._target(provider_id)
        pcred = _PCREDENTIALW()
        with self._lock:
            ok = self._cred_read(target, CRED_TYPE_GENERIC, 0, ctypes.byref(pcred))
            if not ok:
                err = ctypes.get_last_error()
                if err == ERROR_NOT_FOUND:
                    return None
                return None
            try:
                cred = pcred.contents
                size = int(cred.CredentialBlobSize or 0)
                if size <= 0 or not cred.CredentialBlob:
                    return None
                raw = ctypes.string_at(cred.CredentialBlob, size)
                if size % 2 == 0:
                    try:
                        return raw.decode("utf-16-le").rstrip("\x00")
                    except UnicodeDecodeError:
                        pass
                return raw.decode("utf-8", errors="replace").rstrip("\x00")
            finally:
                self._cred_free(pcred)

    def set_secret(self, provider_id: str, secret: str) -> None:
        cleaned = str(secret or "").strip()
        if not cleaned:
            self.delete_secret(provider_id)
            return

        target = self._target(provider_id)
        raw_bytes = cleaned.encode("utf-16-le")
        blob_buf = (ctypes.c_ubyte * len(raw_bytes)).from_buffer_copy(raw_bytes)
        blob_ptr = ctypes.cast(blob_buf, ctypes.POINTER(ctypes.c_ubyte))

        last_err = 0
        with self._lock:
            for persist in (
                CRED_PERSIST_LOCAL_MACHINE,
                CRED_PERSIST_ENTERPRISE,
                CRED_PERSIST_SESSION,
            ):
                cred = _CREDENTIALW()
                cred.Flags = 0
                cred.Type = CRED_TYPE_GENERIC
                cred.TargetName = target
                cred.Comment = "Apollo Producer Agent API Key"
                cred.CredentialBlobSize = len(raw_bytes)
                cred.CredentialBlob = blob_ptr
                cred.Persist = persist
                cred.AttributeCount = 0
                cred.Attributes = None
                cred.TargetAlias = None
                cred.UserName = sanitize_provider_secret_id(provider_id)
                if self._cred_write(ctypes.byref(cred), 0):
                    return
                last_err = ctypes.get_last_error()

        raise OSError(f"Windows CredWriteW failed for target '{target}' (WinError {last_err})")

    def delete_secret(self, provider_id: str) -> bool:
        target = self._target(provider_id)
        with self._lock:
            ok = self._cred_delete(target, CRED_TYPE_GENERIC, 0)
            if ok:
                return True
            err = ctypes.get_last_error()
            if err == ERROR_NOT_FOUND:
                return False
            return False


def create_default_secret_store() -> SecretStore:
    """Create the default OS credential store (isolated in-memory under pytest)."""
    if os.getenv("PYTEST_CURRENT_TEST") and os.getenv("APOLLO_USE_OS_CREDMAN_IN_TESTS", "").strip() != "1":
        return InMemorySecretStore()
    if os.name == "nt":
        try:
            return WindowsCredentialStore()
        except Exception:
            return InMemorySecretStore()
    return InMemorySecretStore()
