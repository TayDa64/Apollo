/* ==========================================================================
   LikuLabs — Security & Privacy Trust Page Controller
   Zero external dependencies, zero inline scripts, shared LikuLabs theme & SSO.
   ========================================================================== */
(function () {
  "use strict";

  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";

  const PALETTES = {
    pastel: {
      base: "#F3F6FB",
      orbA: [204, 224, 252],
      orbB: [216, 239, 236],
      orbC: [230, 224, 248],
      tint: "#E5EEFC",
      tintBorder: "rgba(29, 75, 143, 0.22)",
      ink: "#1D4B8F",
      inkSolid: "#1E4682"
    },
    light: {
      base: "#F7F8FA",
      orbA: [226, 237, 252],
      orbB: [232, 242, 248],
      orbC: [238, 240, 246],
      tint: "#EDF3FC",
      tintBorder: "rgba(29, 75, 143, 0.20)",
      ink: "#1D4B8F",
      inkSolid: "#1D4B8F"
    },
    dark: {
      base: "#0F131B",
      orbA: [42, 78, 128],
      orbB: [34, 82, 88],
      orbC: [58, 54, 108],
      tint: "rgba(125, 179, 252, 0.16)",
      tintBorder: "rgba(147, 197, 253, 0.30)",
      ink: "#93C5FD",
      inkSolid: "#93C5FD"
    }
  };

  function boot() {
    const shell = document.getElementById("likulabs-shell");
    const brandMenuBtn = document.getElementById("brand-menu-btn");
    const brandChevron = document.getElementById("brand-chevron");
    const brandDropdown = document.getElementById("brand-dropdown");
    const menuSettingsBadge = document.getElementById("menu-settings-badge");
    const menuLoginLabel = document.getElementById("menu-login-label");
    const menuLoginBadge = document.getElementById("menu-login-badge");
    const panelLogin = document.getElementById("panel-login");
    const toggleReducedTransparency = document.getElementById("toggle-reduced-transparency");
    const toggleReducedMotion = document.getElementById("toggle-reduced-motion");
    const canvas = document.getElementById("ambient-canvas");
    const ctx = canvas && typeof canvas.getContext === "function" ? canvas.getContext("2d") : null;

    if (!shell) return;

    const systemDarkQuery =
      typeof window.matchMedia === "function"
        ? window.matchMedia("(prefers-color-scheme: dark)")
        : null;
    const systemReducedMotionQuery =
      typeof window.matchMedia === "function"
        ? window.matchMedia("(prefers-reduced-motion: reduce)")
        : null;
    const systemReducedTransparencyQuery =
      typeof window.matchMedia === "function"
        ? window.matchMedia("(prefers-reduced-transparency: reduce)")
        : null;

    let themePref =
      window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.readSharedTheme === "function"
        ? window.LIKULABS_AUTH.readSharedTheme("pastel")
        : "pastel";
    let cvdMode = "normal";
    let reducedMotion = Boolean(systemReducedMotionQuery && systemReducedMotionQuery.matches);
    let reducedTransparency = Boolean(
      systemReducedTransparencyQuery && systemReducedTransparencyQuery.matches
    );

    function resolveThemeMode() {
      if (themePref === "system") {
        return systemDarkQuery && systemDarkQuery.matches ? "dark" : "light";
      }
      return PALETTES[themePref] ? themePref : "pastel";
    }

    function drawAmbientOnce() {
      if (!canvas || !ctx) return;
      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      const w = window.innerWidth;
      const h = window.innerHeight;
      canvas.width = Math.floor(w * dpr);
      canvas.height = Math.floor(h * dpr);
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
      ctx.clearRect(0, 0, w, h);

      const resolved = resolveThemeMode();
      const pal = PALETTES[resolved] || PALETTES.pastel;
      const alpha = resolved === "light" ? 0.44 : resolved === "dark" ? 0.52 : 0.62;
      const orbs = [
        { x: w * 0.16, y: h * 0.18, r: Math.max(w, h) * 0.48, rgb: pal.orbA },
        { x: w * 0.84, y: h * 0.22, r: Math.max(w, h) * 0.44, rgb: pal.orbB },
        { x: w * 0.5, y: h * 0.88, r: Math.max(w, h) * 0.42, rgb: pal.orbC }
      ];
      for (const orb of orbs) {
        const grad = ctx.createRadialGradient(orb.x, orb.y, 0, orb.x, orb.y, orb.r);
        grad.addColorStop(0, "rgba(" + orb.rgb.join(",") + "," + alpha + ")");
        grad.addColorStop(0.55, "rgba(" + orb.rgb.join(",") + "," + (alpha * 0.32).toFixed(3) + ")");
        grad.addColorStop(1, "rgba(" + orb.rgb.join(",") + ",0)");
        ctx.fillStyle = grad;
        ctx.fillRect(0, 0, w, h);
      }
    }

    function applyTheme() {
      const resolved = resolveThemeMode();
      const pal = PALETTES[resolved] || PALETTES.pastel;
      shell.dataset.themePref = themePref;
      shell.dataset.resolvedTheme = resolved;
      document.documentElement.style.setProperty("--env-base", pal.base);
      shell.style.setProperty("--env-base", pal.base);
      shell.style.setProperty("--app-tint", pal.tint);
      shell.style.setProperty("--app-tint-border", pal.tintBorder);
      shell.style.setProperty("--app-ink", pal.ink);
      shell.style.setProperty("--app-ink-solid", pal.inkSolid);

      const themeMeta = document.querySelector('meta[name="theme-color"]');
      if (themeMeta) themeMeta.setAttribute("content", pal.base);

      if (menuSettingsBadge) {
        menuSettingsBadge.textContent = themePref.charAt(0).toUpperCase() + themePref.slice(1);
      }

      document.querySelectorAll("[data-theme-choice]").forEach((btn) => {
        const active = btn.dataset.themeChoice === themePref;
        btn.classList.toggle("is-active", active);
        btn.setAttribute("aria-checked", String(active));
      });

      document.querySelectorAll("[data-cvd-choice]").forEach((btn) => {
        const active = btn.dataset.cvdChoice === cvdMode;
        btn.classList.toggle("is-active", active);
        btn.setAttribute("aria-checked", String(active));
      });

      drawAmbientOnce();
    }

    function setDropdownOpen(open) {
      if (!brandDropdown || !brandMenuBtn || !brandChevron) return;
      brandDropdown.hidden = !open;
      brandMenuBtn.setAttribute("aria-expanded", String(open));
      brandChevron.classList.toggle("is-open", open);
    }

    function showMenuPanel(panelName) {
      ["settings", "login", "about"].forEach((name) => {
        const panel = document.getElementById("panel-" + name);
        if (panel) panel.hidden = name !== panelName;
      });
      document.querySelectorAll(".menu-nav-btn").forEach((btn) => {
        btn.classList.toggle("is-active", btn.dataset.menuPanel === panelName);
      });
    }

    if (brandMenuBtn) {
      brandMenuBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        setDropdownOpen(Boolean(brandDropdown && brandDropdown.hidden));
      });
    }

    document.addEventListener("click", (e) => {
      if (
        brandDropdown &&
        !brandDropdown.hidden &&
        !brandDropdown.contains(e.target) &&
        brandMenuBtn &&
        !brandMenuBtn.contains(e.target)
      ) {
        setDropdownOpen(false);
      }
    });

    window.addEventListener("keydown", (e) => {
      if (e.key === "Escape" && brandDropdown && !brandDropdown.hidden) {
        setDropdownOpen(false);
      }
    });

    document.querySelectorAll("[data-menu-panel]").forEach((btn) => {
      btn.addEventListener("click", () => showMenuPanel(btn.dataset.menuPanel));
    });

    document.querySelectorAll("[data-theme-choice]").forEach((btn) => {
      btn.addEventListener("click", () => {
        themePref = btn.dataset.themeChoice;
        if (window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.writeSharedTheme === "function") {
          window.LIKULABS_AUTH.writeSharedTheme(themePref);
        } else {
          try {
            if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
          } catch (_) {
            /* ignore */
          }
        }
        applyTheme();
      });
    });

    document.querySelectorAll("[data-cvd-choice]").forEach((btn) => {
      btn.addEventListener("click", () => {
        cvdMode = btn.dataset.cvdChoice;
        document.documentElement.dataset.cvd = cvdMode;
        applyTheme();
      });
    });

    if (toggleReducedTransparency) {
      toggleReducedTransparency.checked = reducedTransparency;
      shell.dataset.reducedTransparency = String(reducedTransparency);
      toggleReducedTransparency.addEventListener("change", (e) => {
        reducedTransparency = Boolean(e.target.checked);
        shell.dataset.reducedTransparency = String(reducedTransparency);
      });
    }

    if (toggleReducedMotion) {
      toggleReducedMotion.checked = reducedMotion;
      shell.dataset.reducedMotion = String(reducedMotion);
      toggleReducedMotion.addEventListener("change", (e) => {
        reducedMotion = Boolean(e.target.checked);
        shell.dataset.reducedMotion = String(reducedMotion);
      });
    }

    if (systemDarkQuery && typeof systemDarkQuery.addEventListener === "function") {
      systemDarkQuery.addEventListener("change", () => {
        if (themePref === "system") applyTheme();
      });
    }

    window.addEventListener("resize", drawAmbientOnce);

    if (window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.createAuthClient === "function") {
      const authClient = window.LIKULABS_AUTH.createAuthClient();
      if (panelLogin) {
        authClient.mountPanel(panelLogin, {
          badgeEl: menuLoginBadge,
          labelEl: menuLoginLabel
        });
      }
      authClient.refreshSession();
    }

    showMenuPanel("settings");
    applyTheme();
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})();
