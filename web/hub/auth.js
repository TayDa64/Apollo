/* ==========================================================================
   LikuLabs — Unified Cross-Subdomain Account & Theme Sync Client
   Zero dependencies, zero trackers. Shared across *.likulabs.com:
   www.likulabs.com, apollo.likulabs.com, showoff.likulabs.com, civicbrief.likulabs.com
   ========================================================================== */
(function () {
  "use strict";

  const DEFAULT_AUTH_ORIGIN = "https://auth.likulabs.com";
  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";
  const COOKIE_KEY_THEME = "likulabs_theme";
  const VALID_THEMES = ["pastel", "light", "dark", "system"];

  function isLikuLabsDomain() {
    try {
      const host = String(window.location && window.location.hostname || "").toLowerCase();
      return host === "likulabs.com" || host.endsWith(".likulabs.com");
    } catch (_) {
      return false;
    }
  }

  function readCookie(name) {
    try {
      const cookies = String(document.cookie || "").split(";");
      for (const part of cookies) {
        const idx = part.indexOf("=");
        if (idx < 0) continue;
        const k = part.slice(0, idx).trim();
        if (k === name) return decodeURIComponent(part.slice(idx + 1).trim());
      }
    } catch (_) {
      /* ignore */
    }
    return "";
  }

  function readSharedTheme(fallback) {
    const fromCookie = readCookie(COOKIE_KEY_THEME);
    if (VALID_THEMES.includes(fromCookie)) return fromCookie;
    try {
      const saved = window.localStorage && window.localStorage.getItem(STORAGE_KEY_THEME);
      if (saved && VALID_THEMES.includes(saved)) return saved;
    } catch (_) {
      /* ignore */
    }
    return fallback || "pastel";
  }

  function writeSharedTheme(themePref) {
    if (!VALID_THEMES.includes(themePref)) return;
    try {
      if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
    } catch (_) {
      /* ignore */
    }
    try {
      const domainAttr = isLikuLabsDomain() ? "; Domain=.likulabs.com; Secure" : "";
      document.cookie =
        COOKIE_KEY_THEME +
        "=" +
        encodeURIComponent(themePref) +
        "; Path=/; Max-Age=31536000; SameSite=Lax" +
        domainAttr;
    } catch (_) {
      /* ignore */
    }
  }

  function escapeHtml(str) {
    return String(str == null ? "" : str)
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;")
      .replace(/'/g, "&#39;");
  }

  function initialsFor(name, email) {
    const src = String(name || email || "L").trim();
    const parts = src.split(/[\s@._-]+/).filter(Boolean);
    if (parts.length >= 2) return (parts[0][0] + parts[1][0]).toUpperCase();
    return src.slice(0, 2).toUpperCase();
  }

  const GOOGLE_SVG =
    '<svg width="15" height="15" viewBox="0 0 24 24" aria-hidden="true">' +
    '<path fill="#4285F4" d="M23.49 12.27c0-.79-.07-1.54-.19-2.27H12v4.51h6.47c-.29 1.48-1.14 2.73-2.4 3.58v3h3.86c2.26-2.09 3.56-5.17 3.56-8.82z"/>' +
    '<path fill="#34A853" d="M12 24c3.24 0 5.95-1.08 7.93-2.91l-3.86-3c-1.08.72-2.45 1.16-4.07 1.16-3.13 0-5.78-2.11-6.73-4.96H1.29v3.09C3.26 21.3 7.31 24 12 24z"/>' +
    '<path fill="#FBBC05" d="M5.27 14.29c-.25-.72-.38-1.49-.38-2.29s.14-1.57.38-2.29V6.62H1.29C.47 8.24 0 10.06 0 12s.47 3.76 1.29 5.38l3.98-3.09z"/>' +
    '<path fill="#EA4335" d="M12 4.75c1.77 0 3.35.61 4.6 1.8l3.42-3.42C17.95 1.19 15.24 0 12 0 7.31 0 3.26 2.7 1.29 6.62l3.98 3.09c.95-2.85 3.6-4.96 6.73-4.96z"/>' +
    "</svg>";

  const GITHUB_SVG =
    '<svg width="15" height="15" viewBox="0 0 24 24" fill="currentColor" aria-hidden="true">' +
    '<path fill-rule="evenodd" clip-rule="evenodd" d="M12 2C6.48 2 2 6.58 2 12.23c0 4.52 2.87 8.35 6.84 9.7.5.09.68-.22.68-.49 0-.24-.01-.88-.01-1.73-2.78.62-3.37-1.37-3.37-1.37-.45-1.18-1.11-1.49-1.11-1.49-.91-.64.07-.63.07-.63 1 .07 1.53 1.06 1.53 1.06.89 1.56 2.34 1.11 2.91.85.09-.66.35-1.11.63-1.37-2.22-.26-4.55-1.14-4.55-5.06 0-1.12.39-2.03 1.03-2.75-.1-.26-.45-1.3.1-2.71 0 0 .84-.27 2.75 1.05A9.38 9.38 0 0 1 12 6.84c.85 0 1.71.12 2.51.35 1.91-1.32 2.75-1.05 2.75-1.05.55 1.41.2 2.45.1 2.71.64.72 1.03 1.63 1.03 2.75 0 3.93-2.34 4.8-4.57 5.05.36.32.68.94.68 1.9 0 1.37-.01 2.48-.01 2.82 0 .27.18.59.69.49A10.22 10.22 0 0 0 22 12.23C22 6.58 17.52 2 12 2z"/>' +
    "</svg>";

  const AUTH_ERROR_MESSAGES = {
    cancelled: {
      message: "Sign-in was cancelled. You can try again or sign in with email.",
      tone: "info"
    },
    oauth_state_invalid: {
      message: "That sign-in session expired. Please try again.",
      tone: "error"
    },
    oauth_email_unverified: {
      message: "Your social account needs a verified email address to sign in.",
      tone: "error"
    },
    oauth_unavailable: {
      message: "Social sign-in isn't available right now. Please sign in with email.",
      tone: "info"
    },
    oauth_failed: {
      message: "Could not complete social sign-in. Please try again or sign in with email.",
      tone: "error"
    }
  };

  function consumeOAuthErrorFromUrl() {
    try {
      if (typeof window === "undefined" || !window.location || !window.location.search) return null;
      const params = new URLSearchParams(window.location.search);
      const code = String(params.get("auth_error") || "").trim().toLowerCase();
      if (!code) return null;
      const mapped = AUTH_ERROR_MESSAGES[code] || AUTH_ERROR_MESSAGES.oauth_failed;
      params.delete("auth_error");
      if (window.history && typeof window.history.replaceState === "function") {
        const nextQuery = params.toString();
        const nextUrl =
          (window.location.pathname || "/") +
          (nextQuery ? "?" + nextQuery : "") +
          (window.location.hash || "");
        window.history.replaceState(null, "", nextUrl);
      }
      return mapped;
    } catch (_) {
      return null;
    }
  }

  function createAuthClient(config) {
    const authOrigin = (config && config.authOrigin) || DEFAULT_AUTH_ORIGIN;
    const initialOAuthError = consumeOAuthErrorFromUrl();
    let state = {
      loaded: false,
      reachable: true,
      authenticated: false,
      user: null,
      licenses: [],
      providers: { email: true, google: false, github: false },
      mode: "signin",
      busy: false,
      message: initialOAuthError ? initialOAuthError.message : "",
      messageTone: initialOAuthError ? initialOAuthError.tone : "info"
    };
    const listeners = new Set();

    function notify() {
      listeners.forEach((fn) => {
        try {
          fn(state);
        } catch (_) {
          /* ignore */
        }
      });
    }

    async function apiRequest(path, options) {
      const opts = Object.assign(
        {
          credentials: "include",
          headers: { "Content-Type": "application/json" }
        },
        options || {}
      );
      const res = await fetch(authOrigin + path, opts);
      let data = {};
      try {
        data = await res.json();
      } catch (_) {
        data = {};
      }
      return { ok: res.ok, status: res.status, data };
    }

    async function refreshSession() {
      if (typeof fetch !== "function") {
        state = Object.assign({}, state, { loaded: true, reachable: false });
        notify();
        return state;
      }
      try {
        const res = await apiRequest("/v1/auth/session", { method: "GET", headers: {} });
        if (res.ok && res.data && typeof res.data === "object") {
          state = Object.assign({}, state, {
            loaded: true,
            reachable: true,
            authenticated: Boolean(res.data.authenticated && res.data.user),
            user: res.data.user || null,
            licenses: Array.isArray(res.data.licenses) ? res.data.licenses : [],
            providers: Object.assign(
              { email: true, google: false, github: false },
              res.data.providers || {}
            )
          });
        } else {
          state = Object.assign({}, state, { loaded: true, reachable: false });
        }
      } catch (_) {
        state = Object.assign({}, state, { loaded: true, reachable: false });
      }
      notify();
      return state;
    }

    async function signIn(email, password) {
      state = Object.assign({}, state, { busy: true, message: "", messageTone: "info" });
      notify();
      try {
        const res = await apiRequest("/v1/auth/login", {
          method: "POST",
          body: JSON.stringify({ email, password })
        });
        if (!res.ok) {
          state = Object.assign({}, state, {
            busy: false,
            message: (res.data && res.data.error) || "Unable to sign in. Check your email and password.",
            messageTone: "error"
          });
          notify();
          return { ok: false, error: state.message };
        }
        state = Object.assign({}, state, {
          busy: false,
          authenticated: true,
          user: res.data.user || null,
          licenses: Array.isArray(res.data.licenses) ? res.data.licenses : [],
          message: "Signed in across all LikuLabs apps.",
          messageTone: "success"
        });
        notify();
        return { ok: true, user: state.user };
      } catch (_) {
        state = Object.assign({}, state, {
          busy: false,
          message: "Could not reach auth.likulabs.com. Check your connection and try again.",
          messageTone: "error"
        });
        notify();
        return { ok: false, error: state.message };
      }
    }

    async function signUp(displayName, email, password) {
      state = Object.assign({}, state, { busy: true, message: "", messageTone: "info" });
      notify();
      try {
        const res = await apiRequest("/v1/auth/signup", {
          method: "POST",
          body: JSON.stringify({ displayName, email, password })
        });
        if (!res.ok) {
          state = Object.assign({}, state, {
            busy: false,
            message: (res.data && res.data.error) || "Unable to create account.",
            messageTone: "error"
          });
          notify();
          return { ok: false, error: state.message };
        }
        state = Object.assign({}, state, {
          busy: false,
          authenticated: true,
          user: res.data.user || null,
          licenses: Array.isArray(res.data.licenses) ? res.data.licenses : [],
          message: "LikuLabs account created — active across *.likulabs.com.",
          messageTone: "success"
        });
        notify();
        return { ok: true, user: state.user };
      } catch (_) {
        state = Object.assign({}, state, {
          busy: false,
          message: "Could not reach auth.likulabs.com. Check your connection and try again.",
          messageTone: "error"
        });
        notify();
        return { ok: false, error: state.message };
      }
    }

    async function signOut() {
      state = Object.assign({}, state, { busy: true, message: "", messageTone: "info" });
      notify();
      try {
        await apiRequest("/v1/auth/logout", { method: "POST", body: "{}" });
      } catch (_) {
        /* still clear client UI */
      }
      state = Object.assign({}, state, {
        busy: false,
        authenticated: false,
        user: null,
        licenses: [],
        message: "Signed out of LikuLabs.",
        messageTone: "info"
      });
      notify();
    }

    async function linkLicense(licenseKey) {
      state = Object.assign({}, state, { busy: true, message: "", messageTone: "info" });
      notify();
      try {
        const res = await apiRequest("/v1/auth/link-license", {
          method: "POST",
          body: JSON.stringify({ licenseKey })
        });
        if (!res.ok) {
          state = Object.assign({}, state, {
            busy: false,
            message: (res.data && res.data.error) || "Could not verify license key.",
            messageTone: "error"
          });
          notify();
          return { ok: false };
        }
        state = Object.assign({}, state, {
          busy: false,
          licenses: Array.isArray(res.data.licenses) ? res.data.licenses : state.licenses,
          message: "Apollo license linked to your LikuLabs account.",
          messageTone: "success"
        });
        notify();
        return { ok: true };
      } catch (_) {
        state = Object.assign({}, state, {
          busy: false,
          message: "Unable to contact LikuLabs account service.",
          messageTone: "error"
        });
        notify();
        return { ok: false };
      }
    }

    function startOAuth(provider) {
      const p = String(provider || "").toLowerCase();
      if (p !== "google" && p !== "github") return;
      if (!state.providers[p]) {
        const label = p === "google" ? "Google" : "GitHub";
        state = Object.assign({}, state, {
          message: label + " sign-in isn't available right now. Please sign in with your email below.",
          messageTone: "info"
        });
        notify();
        return;
      }
      const returnTo = encodeURIComponent(window.location.href);
      window.location.assign(authOrigin + "/v1/auth/oauth/" + p + "/start?return_to=" + returnTo);
    }

    function setMode(mode) {
      state = Object.assign({}, state, {
        mode: mode === "signup" ? "signup" : "signin",
        message: ""
      });
      notify();
    }

    function mountPanel(container, opts) {
      if (!container) return;
      const options = opts || {};
      const badgeEl = options.badgeEl || null;
      const labelEl = options.labelEl || null;

      function render(st) {
        if (badgeEl) {
          badgeEl.textContent = st.authenticated && st.user
            ? st.user.displayName || st.user.email
            : "Sign In · SSO";
        }
        if (labelEl) {
          labelEl.textContent = st.authenticated ? "Account" : "Login";
        }

        const msgHtml = st.message
          ? '<p class="auth-feedback auth-feedback-' +
            escapeHtml(st.messageTone) +
            '" role="status">' +
            escapeHtml(st.message) +
            "</p>"
          : "";

        if (st.authenticated && st.user) {
          const u = st.user;
          const initials = initialsFor(u.displayName, u.email);
          const avatarHtml = u.avatarUrl
            ? '<img class="auth-avatar-img" src="' + escapeHtml(u.avatarUrl) + '" alt="" />'
            : '<span class="auth-avatar-initials">' + escapeHtml(initials) + "</span>";
          const licenseRows = st.licenses.length
            ? st.licenses
                .map(
                  (lic) =>
                    '<div class="menu-info-row">' +
                    '<span class="menu-info-key">Apollo ' +
                    escapeHtml(lic.tier || "Pro") +
                    "</span>" +
                    '<span class="menu-info-val mono">' +
                    escapeHtml(lic.license_key_masked || "Linked") +
                    "</span>" +
                    "</div>"
                )
                .join("")
            : '<p class="menu-copy" style="margin:0;">No Apollo license linked yet. Link your Pro or Founder key below.</p>';

          container.innerHTML =
            '<div class="auth-profile-card">' +
            '<div class="auth-profile-head">' +
            '<span class="auth-avatar">' +
            avatarHtml +
            "</span>" +
            '<div class="auth-profile-meta">' +
            '<p class="auth-profile-name">' +
            escapeHtml(u.displayName || "LikuLabs Member") +
            "</p>" +
            '<p class="auth-profile-email">' +
            escapeHtml(u.email) +
            "</p>" +
            "</div>" +
            "</div>" +
            '<div class="auth-sso-badge">&#9679; Active across *.likulabs.com</div>' +
            "</div>" +
            msgHtml +
            '<div class="menu-info-box">' +
            '<p class="setting-label" style="margin-bottom:2px;">Linked Licenses &amp; Billing</p>' +
            licenseRows +
            '<form class="auth-inline-form" data-auth-link-form>' +
            '<input type="text" name="licenseKey" class="auth-input mono" placeholder="APOLLO-PRO-XXXX-XXXX" aria-label="Apollo license key" />' +
            '<button type="submit" class="btn btn-secondary btn-sm"' +
            (st.busy ? " disabled" : "") +
            ">Link</button>" +
            "</form>" +
            "</div>" +
            '<div class="stack-sm">' +
            '<a href="https://apollo.likulabs.com/success.html" class="btn btn-secondary btn-sm btn-block">Apollo Billing &amp; Downloads</a>' +
            '<button type="button" data-auth-logout class="btn btn-secondary btn-sm btn-block"' +
            (st.busy ? " disabled" : "") +
            ">Sign Out</button>" +
            "</div>";

          const linkForm = container.querySelector("[data-auth-link-form]");
          if (linkForm) {
            linkForm.addEventListener("submit", (e) => {
              e.preventDefault();
              const input = linkForm.querySelector('input[name="licenseKey"]');
              const val = input ? input.value.trim() : "";
              if (val) linkLicense(val);
            });
          }
          const logoutBtn = container.querySelector("[data-auth-logout]");
          if (logoutBtn) {
            logoutBtn.addEventListener("click", (e) => {
              e.stopPropagation();
              signOut();
            });
          }
          return;
        }

        const isSignup = st.mode === "signup";
        const hasGoogle = Boolean(st.providers && st.providers.google);
        const hasGithub = Boolean(st.providers && st.providers.github);
        const socialHtml =
          hasGoogle || hasGithub
            ? '<div class="auth-social-row">' +
              (hasGoogle
                ? '<button type="button" data-auth-oauth="google" class="auth-social-btn">' +
                  GOOGLE_SVG +
                  "<span>Continue with Google</span></button>"
                : "") +
              (hasGithub
                ? '<button type="button" data-auth-oauth="github" class="auth-social-btn">' +
                  GITHUB_SVG +
                  "<span>Continue with GitHub</span></button>"
                : "") +
              '</div><div class="auth-divider"><span>or continue with email</span></div>'
            : "";

        container.innerHTML =
          '<div class="setting-group">' +
          '<div class="setting-header">' +
          '<p class="setting-label">LikuLabs Account</p>' +
          '<span class="setting-hint">Works across all LikuLabs apps</span>' +
          "</div>" +
          '<div class="segmented-control segmented-2" role="tablist" aria-label="Account mode">' +
          '<button type="button" data-auth-mode="signin" class="seg-btn' +
          (!isSignup ? " is-active" : "") +
          '" role="tab" aria-selected="' +
          String(!isSignup) +
          '">Sign In</button>' +
          '<button type="button" data-auth-mode="signup" class="seg-btn' +
          (isSignup ? " is-active" : "") +
          '" role="tab" aria-selected="' +
          String(isSignup) +
          '">Create Account</button>' +
          "</div>" +
          "</div>" +
          socialHtml +
          msgHtml +
          '<form class="auth-form" data-auth-form>' +
          (isSignup
            ? '<label class="auth-field"><span>Display Name</span><input type="text" name="displayName" class="auth-input" required minlength="2" maxlength="60" autocomplete="name" placeholder="Your artist or display name" /></label>'
            : "") +
          '<label class="auth-field"><span>Email</span><input type="email" name="email" class="auth-input" required autocomplete="email" placeholder="you@example.com" /></label>' +
          '<label class="auth-field"><span>Password</span><input type="password" name="password" class="auth-input" required minlength="8" autocomplete="' +
          (isSignup ? "new-password" : "current-password") +
          '" placeholder="' +
          (isSignup ? "At least 8 characters" : "Your password") +
          '" /></label>' +
          '<button type="submit" class="btn btn-primary btn-sm btn-block"' +
          (st.busy ? " disabled" : "") +
          ">" +
          (st.busy
            ? "Connecting\u2026"
            : isSignup
              ? "Create Free LikuLabs Account"
              : "Sign In") +
          "</button>" +
          "</form>" +
          '<div class="auth-footer-links">' +
          '<a href="https://apollo.likulabs.com/success.html">Apollo License &amp; Billing Portal \u2192</a>' +
          "</div>";

        container.querySelectorAll("[data-auth-mode]").forEach((btn) => {
          btn.addEventListener("click", (e) => {
            e.stopPropagation();
            setMode(btn.dataset.authMode);
          });
        });
        container.querySelectorAll("[data-auth-oauth]").forEach((btn) => {
          btn.addEventListener("click", (e) => {
            e.stopPropagation();
            startOAuth(btn.dataset.authOauth);
          });
        });
        const form = container.querySelector("[data-auth-form]");
        if (form) {
          form.addEventListener("submit", (e) => {
            e.preventDefault();
            const fd = new FormData(form);
            const email = String(fd.get("email") || "").trim();
            const password = String(fd.get("password") || "");
            if (isSignup) {
              const displayName = String(fd.get("displayName") || "").trim();
              signUp(displayName, email, password);
            } else {
              signIn(email, password);
            }
          });
        }
      }

      container.addEventListener("click", (e) => {
        e.stopPropagation();
      });

      listeners.add(render);
      render(state);
      return () => listeners.delete(render);
    }

    let modalEl = null;
    let modalUnmount = null;
    let modalSuccessCb = null;

    function closeAuthModal() {
      if (modalEl) {
        modalEl.hidden = true;
        if (document.body && document.body.classList) {
          document.body.classList.remove("liku-auth-modal-open");
        }
      }
      modalSuccessCb = null;
    }

    function openAuthModal(opts) {
      if (typeof document === "undefined" || !document.body) return;
      const options = opts || {};
      if (options.mode === "signup" || options.mode === "signin") {
        setMode(options.mode);
      } else if (!options.preserveMessage) {
        state = Object.assign({}, state, { message: "" });
        notify();
      }
      if (!state.loaded) {
        refreshSession();
      }
      modalSuccessCb = typeof options.onAuthenticated === "function" ? options.onAuthenticated : null;

      if (state.authenticated && state.user) {
        if (modalSuccessCb) {
          const cb = modalSuccessCb;
          modalSuccessCb = null;
          cb(state.user);
        }
        return;
      }

      if (!modalEl) {
        modalEl = document.createElement("div");
        modalEl.id = "liku-auth-modal";
        modalEl.className = "liku-auth-modal";
        modalEl.setAttribute("role", "dialog");
        modalEl.setAttribute("aria-modal", "true");
        modalEl.setAttribute("aria-labelledby", "liku-auth-modal-title");
        modalEl.innerHTML =
          '<div class="liku-auth-modal-card">' +
          '<div class="liku-auth-modal-head">' +
          '<div>' +
          '<h2 id="liku-auth-modal-title" class="liku-auth-modal-title">Sign in to LikuLabs</h2>' +
          '<p id="liku-auth-modal-sub" class="liku-auth-modal-sub">One free account works across Apollo, Showoff, and CivicBrief.</p>' +
          "</div>" +
          '<button type="button" class="liku-auth-modal-close" data-auth-modal-close aria-label="Close sign in dialog">&times;</button>' +
          "</div>" +
          '<div class="liku-auth-modal-body" data-auth-modal-mount></div>' +
          "</div>";
        document.body.appendChild(modalEl);

        const mountTarget = modalEl.querySelector("[data-auth-modal-mount]");
        modalUnmount = mountPanel(mountTarget);

        const closeBtn = modalEl.querySelector("[data-auth-modal-close]");
        if (closeBtn) closeBtn.addEventListener("click", closeAuthModal);
        modalEl.addEventListener("click", (e) => {
          if (e.target === modalEl) closeAuthModal();
        });
        document.addEventListener("keydown", (e) => {
          if (e.key === "Escape" && modalEl && !modalEl.hidden) {
            e.preventDefault();
            closeAuthModal();
          }
        });

        listeners.add((st) => {
          if (st.authenticated && st.user && modalEl && !modalEl.hidden) {
            const cb = modalSuccessCb;
            closeAuthModal();
            if (typeof cb === "function") cb(st.user);
          }
        });
      }

      const titleEl = modalEl.querySelector("#liku-auth-modal-title");
      const subEl = modalEl.querySelector("#liku-auth-modal-sub");
      if (titleEl) titleEl.textContent = options.title || "Sign in to LikuLabs";
      if (subEl) {
        subEl.textContent =
          options.subtitle ||
          "Sign in or create a free account — one login works across Apollo, Showoff, and CivicBrief.";
      }

      modalEl.hidden = false;
      if (document.body && document.body.classList) {
        document.body.classList.add("liku-auth-modal-open");
      }
      const firstInput = modalEl.querySelector("input");
      if (firstInput && typeof firstInput.focus === "function") {
        setTimeout(() => firstInput.focus(), 40);
      }
    }

    if (initialOAuthError && typeof document !== "undefined") {
      const surfaceError = () => {
        if (!state.authenticated && state.message) {
          openAuthModal({ preserveMessage: true });
        }
      };
      if (document.body) {
        if (typeof queueMicrotask === "function") queueMicrotask(surfaceError);
        else surfaceError();
      } else if (typeof document.addEventListener === "function") {
        document.addEventListener("DOMContentLoaded", surfaceError, { once: true });
      }
    }

    return {
      authOrigin,
      getState: () => state,
      subscribe: (fn) => {
        listeners.add(fn);
        return () => listeners.delete(fn);
      },
      refreshSession,
      signIn,
      signUp,
      signOut,
      linkLicense,
      startOAuth,
      setMode,
      mountPanel,
      openAuthModal,
      closeAuthModal
    };
  }

  if (typeof window !== "undefined") {
    window.LIKULABS_AUTH = {
      DEFAULT_AUTH_ORIGIN,
      createAuthClient,
      readSharedTheme,
      writeSharedTheme,
      initialsFor,
      AUTH_ERROR_MESSAGES
    };
  }
})();
