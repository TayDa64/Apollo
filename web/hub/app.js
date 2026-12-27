/* ==========================================================================
   LikuLabs — Company Hub Interactive Controller
   Zero build step, zero external dependencies, zero trackers.
   ========================================================================== */
(function () {
  "use strict";

  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";
  const DEFAULT_MANIFEST_URL = "https://api.likulabs.com/v1/manifest";
  const DEFAULT_CORE_DOWNLOAD_URL = "https://api.likulabs.com/v1/downloads/core";

  const APPS = [
    {
      id: "studio",
      name: "LikuLabs",
      shortLabel: "LikuLabs",
      tagline: "Independent Creative Software",
      status: "Studio Hub",
      statusGlyph: "\u25C6",
      domain: "likulabs.com",
      motif: "horizon",
      palettes: {
        pastel: {
          base: "#F3F6FB",
          orbA: [204, 224, 252],
          orbB: [230, 224, 248],
          orbC: [216, 239, 236],
          ringRgb: [29, 75, 143],
          tint: "#E5EEFC",
          tintBorder: "rgba(29, 75, 143, 0.22)",
          ink: "#1D4B8F",
          inkSolid: "#1E4682"
        },
        light: {
          base: "#F7F8FA",
          orbA: [226, 237, 252],
          orbB: [238, 240, 246],
          orbC: [232, 242, 248],
          ringRgb: [29, 75, 143],
          tint: "#EDF3FC",
          tintBorder: "rgba(29, 75, 143, 0.20)",
          ink: "#1D4B8F",
          inkSolid: "#1D4B8F"
        },
        dark: {
          base: "#0F131B",
          orbA: [42, 78, 128],
          orbB: [58, 54, 108],
          orbC: [34, 82, 88],
          ringRgb: [147, 197, 253],
          tint: "rgba(125, 179, 252, 0.16)",
          tintBorder: "rgba(147, 197, 253, 0.30)",
          ink: "#93C5FD",
          inkSolid: "#93C5FD"
        }
      },
      glyphSvg:
        '<svg width="15" height="15" viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
        '<rect x="3" y="3" width="7.5" height="7.5" rx="2.2" fill="currentColor"/>' +
        '<rect x="13.5" y="3" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.65"/>' +
        '<rect x="3" y="13.5" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.65"/>' +
        '<rect x="13.5" y="13.5" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.4"/>' +
        "</svg>",
      heroTitle: "Quiet, human-centered software across creative worlds.",
      heroBody:
        "LikuLabs builds focused, craft-driven applications spanning local-first music production, hands-free presenting, and calm civic clarity. Glide across the Liquid Glass switcher above to step into each application.",
      primaryCta: { label: "Explore Apollo", action: "switch:apollo" },
      secondaryCta: { label: "Enter Immersive Stage", action: "toggle-immersive" }
    },
    {
      id: "apollo",
      name: "Apollo",
      shortLabel: "Apollo",
      tagline: "Local-First Neural DAW",
      status: "Live \u00B7 v1.0.0",
      statusGlyph: "\u25CF",
      domain: "apollo.likulabs.com",
      motif: "waves",
      palettes: {
        pastel: {
          base: "#F2F8F6",
          orbA: [198, 235, 226],
          orbB: [244, 234, 210],
          orbC: [212, 233, 248],
          ringRgb: [20, 92, 86],
          tint: "#DCF1EC",
          tintBorder: "rgba(20, 92, 86, 0.24)",
          ink: "#145C56",
          inkSolid: "#145953"
        },
        light: {
          base: "#F6F9F8",
          orbA: [220, 242, 237],
          orbB: [245, 242, 232],
          orbC: [232, 242, 246],
          ringRgb: [20, 92, 86],
          tint: "#E7F5F1",
          tintBorder: "rgba(20, 92, 86, 0.22)",
          ink: "#145C56",
          inkSolid: "#145C56"
        },
        dark: {
          base: "#0E1517",
          orbA: [30, 94, 88],
          orbB: [92, 76, 48],
          orbC: [36, 74, 108],
          ringRgb: [125, 211, 200],
          tint: "rgba(94, 211, 198, 0.16)",
          tintBorder: "rgba(125, 211, 200, 0.30)",
          ink: "#7DD3C8",
          inkSolid: "#7DD3C8"
        }
      },
      glyphSvg:
        '<svg width="15" height="15" viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
        '<rect x="2.5" y="5" width="5.2" height="3" rx="1.2" fill="currentColor"/>' +
        '<rect x="9.4" y="5" width="5.2" height="3" rx="1.2" fill="currentColor"/>' +
        '<rect x="16.3" y="5" width="5.2" height="3" rx="1.2" fill="currentColor"/>' +
        '<rect x="2.5" y="10.5" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.72"/>' +
        '<rect x="9.4" y="10.5" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.72"/>' +
        '<rect x="16.3" y="10.5" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.72"/>' +
        '<rect x="2.5" y="16" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.46"/>' +
        '<rect x="9.4" y="16" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.46"/>' +
        '<rect x="16.3" y="16" width="5.2" height="3" rx="1.2" fill="currentColor" opacity="0.46"/>' +
        "</svg>",
      heroTitle: "Apollo \u2014 The agentic, local-first DAW for Windows.",
      heroBody:
        "Native C++/JUCE studio architecture combining multi-track Arrange & Mixer, 16-Pad Live Sampler, a 5-engine synth suite, local Gemma 4 Producer Agent, and on-device ACE-Step neural stems \u2014 with zero cloud lock-in.",
      primaryCta: { label: "Visit apollo.likulabs.com \u2192", href: "https://apollo.likulabs.com" },
      secondaryCta: { label: "Download Core (Free \u00B7 162 MB)", href: DEFAULT_CORE_DOWNLOAD_URL, id: "apollo-core-cta" }
    },
    {
      id: "showoff",
      name: "Showoff",
      shortLabel: "Showoff",
      tagline: "Look ma, no clickers.",
      status: "Studio Preview",
      statusGlyph: "\u25A3",
      domain: "Self-contained preview",
      motif: "frames",
      palettes: {
        pastel: {
          base: "#FAF6F0",
          orbA: [248, 226, 194],
          orbB: [244, 220, 210],
          orbC: [222, 234, 246],
          ringRgb: [122, 72, 11],
          tint: "#FAECD5",
          tintBorder: "rgba(122, 72, 11, 0.24)",
          ink: "#7A480B",
          inkSolid: "#74440B"
        },
        light: {
          base: "#FAF9F7",
          orbA: [248, 237, 220],
          orbB: [244, 236, 232],
          orbC: [234, 240, 246],
          ringRgb: [122, 72, 11],
          tint: "#FBF2E4",
          tintBorder: "rgba(122, 72, 11, 0.22)",
          ink: "#7A480B",
          inkSolid: "#7A480B"
        },
        dark: {
          base: "#171410",
          orbA: [112, 78, 42],
          orbB: [98, 60, 56],
          orbC: [48, 68, 96],
          ringRgb: [246, 198, 130],
          tint: "rgba(246, 198, 130, 0.16)",
          tintBorder: "rgba(246, 198, 130, 0.30)",
          ink: "#F6C682",
          inkSolid: "#F6C682"
        }
      },
      glyphSvg:
        '<svg width="15" height="15" viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
        '<rect x="3" y="5" width="18" height="12" rx="2.6" stroke="currentColor" stroke-width="1.9"/>' +
        '<path d="M8.5 20H15.5M12 17V20" stroke="currentColor" stroke-width="1.8" stroke-linecap="round"/>' +
        '<path d="M10.2 8.7L15 11L10.2 13.3V8.7Z" fill="currentColor"/>' +
        "</svg>",
      heroTitle: "Showoff \u2014 Look ma, no clickers.",
      heroBody:
        "Hands-free presenting designed so speakers stay present with their audience instead of tethered to slide clickers. Dedicated subdomain hosting is on deck; explore the flow directly inside LikuLabs below.",
      primaryCta: { label: "Request Preview Updates", href: "mailto:support@likulabs.com?subject=Showoff%20Updates" },
      secondaryCta: { label: "Step Through Flow", action: "focus-showoff-stage" }
    },
    {
      id: "civicbrief",
      name: "CivicBrief",
      shortLabel: "CivicBrief",
      tagline: "CivicPulse \u00B7 Calm Civic Clarity",
      status: "Studio Preview",
      statusGlyph: "\u25D0",
      domain: "Self-contained preview",
      motif: "orbits",
      palettes: {
        pastel: {
          base: "#F6F5FB",
          orbA: [222, 218, 248],
          orbB: [212, 232, 248],
          orbC: [236, 226, 242],
          ringRgb: [72, 54, 134],
          tint: "#EAE6FA",
          tintBorder: "rgba(72, 54, 134, 0.24)",
          ink: "#483686",
          inkSolid: "#453380"
        },
        light: {
          base: "#F8F8FB",
          orbA: [235, 232, 250],
          orbB: [230, 239, 248],
          orbC: [240, 236, 246],
          ringRgb: [72, 54, 134],
          tint: "#F0EDFA",
          tintBorder: "rgba(72, 54, 134, 0.22)",
          ink: "#483686",
          inkSolid: "#483686"
        },
        dark: {
          base: "#12121C",
          orbA: [72, 62, 126],
          orbB: [46, 76, 114],
          orbC: [86, 58, 102],
          ringRgb: [196, 181, 253],
          tint: "rgba(196, 181, 253, 0.16)",
          tintBorder: "rgba(196, 181, 253, 0.30)",
          ink: "#C4B5FD",
          inkSolid: "#C4B5FD"
        }
      },
      glyphSvg:
        '<svg width="15" height="15" viewBox="0 0 24 24" fill="none" aria-hidden="true">' +
        '<circle cx="12" cy="12" r="8.2" stroke="currentColor" stroke-width="1.8"/>' +
        '<path d="M5.5 12H9L10.8 8.5L13.2 15.5L15 12H18.5" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"/>' +
        "</svg>",
      heroTitle: "CivicBrief \u2014 Clear civic briefs, without the noise.",
      heroBody:
        "Built under the CivicPulse initiative at LikuLabs to turn dense public updates into readable, grounded briefs at a glance. Dedicated subdomain launch is upcoming; inspect the briefing lenses below.",
      primaryCta: { label: "Request Early Updates", href: "mailto:support@likulabs.com?subject=CivicBrief%20Updates" },
      secondaryCta: { label: "Inspect Brief Lenses", action: "focus-civic-stage" }
    }
  ];

  const SHOWOFF_BEATS = [
    {
      code: "01",
      title: "Hands-Free Cueing",
      summary: "Advance cleanly through your narrative without reaching for a hardware remote or breaking eye contact with the room.",
      meta: "Zero Clicker Friction"
    },
    {
      code: "02",
      title: "Natural Pacing",
      summary: "Transitions follow your spoken rhythm and structured beats so slides feel responsive rather than rigidly timed.",
      meta: "Speaker-Led Flow"
    },
    {
      code: "03",
      title: "Calm Stage Presence",
      summary: "Minimal presenter chrome keeps focus on your story while preserving instant manual override whenever you want it.",
      meta: "Always Controllable"
    },
    {
      code: "04",
      title: "Self-Contained Preview",
      summary: "Showoff stays self-contained inside LikuLabs until its dedicated subdomain and public walkthrough ship.",
      meta: "Subdomain Upcoming"
    }
  ];

  const CIVIC_LENSES = {
    brief: {
      label: "Executive Brief",
      glyph: "\u25CF",
      headline: "Dense civic proceedings distilled into calm, scannable summaries.",
      note: "Structured around what changed, why it matters locally, and clear source context rather than sensational feeds."
    },
    signals: {
      label: "Accessible Signals",
      glyph: "\u25C6",
      headline: "Colorblind-safe status cues backed by explicit geometric markers.",
      note: "Every brief separates categories by icon shape, typography, and Okabe-Ito tonal contrast so meaning never relies on hue alone."
    },
    preview: {
      label: "CivicPulse Preview",
      glyph: "\u25D0",
      headline: "Polished inside LikuLabs ahead of its standalone subdomain.",
      note: "CivicBrief remains self-contained here while dedicated routing and public release feeds are finalized."
    }
  };

  function formatByteSize(bytes, fallbackLabel) {
    const num = typeof bytes === "number" ? bytes : Number(bytes);
    if (!Number.isFinite(num) || num <= 0) return fallbackLabel || "";
    const GB = 1024 * 1024 * 1024;
    const MB = 1024 * 1024;
    if (num >= GB) return (num / GB).toFixed(1) + " GB";
    if (num >= MB) {
      const mb = num / MB;
      return (mb >= 100 ? Math.round(mb) : mb.toFixed(1)) + " MB";
    }
    return fallbackLabel || "";
  }

  function stepCarouselIndex(current, delta, total) {
    if (!total || total <= 0) return 0;
    return ((current + delta) % total + total) % total;
  }

  function resolveAppIndexFromHash(hashValue) {
    const clean = String(hashValue || "").replace(/^#/, "").trim().toLowerCase();
    if (!clean) return -1;
    return APPS.findIndex((a) => a.id === clean);
  }

  /* Export deterministic state & helpers for test_hub.mjs and optional runtime overrides */
  const hubApi = {
    APPS,
    SHOWOFF_BEATS,
    CIVIC_LENSES,
    DEFAULT_MANIFEST_URL,
    DEFAULT_CORE_DOWNLOAD_URL,
    formatByteSize,
    stepCarouselIndex,
    resolveAppIndexFromHash
  };

  if (typeof window !== "undefined") {
    window.LIKULABS_HUB = Object.assign(hubApi, window.LIKULABS_HUB || {});
  }

  if (typeof document === "undefined") {
    return;
  }

  function boot() {
    const shell = document.getElementById("likulabs-shell");
    const stageContent = document.getElementById("stage-content");
    const dockCarousel = document.getElementById("dock-carousel");
    const dockEl = document.getElementById("liquid-dock");
    const lensEl = document.getElementById("liquid-lens");
    const dockPrevBtn = document.getElementById("dock-prev-btn");
    const dockNextBtn = document.getElementById("dock-next-btn");
    const dockHint = document.getElementById("dock-hint");
    const topContextLabel = document.getElementById("top-context-label");
    const brandMenuBtn = document.getElementById("brand-menu-btn");
    const brandChevron = document.getElementById("brand-chevron");
    const brandDropdown = document.getElementById("brand-dropdown");
    const menuSettingsBadge = document.getElementById("menu-settings-badge");
    const btnExitImmersive = document.getElementById("btn-exit-immersive");
    const btnWindow = document.getElementById("btn-mode-window");
    const btnImmersive = document.getElementById("btn-mode-immersive");
    const toggleReducedTransparency = document.getElementById("toggle-reduced-transparency");
    const toggleReducedMotion = document.getElementById("toggle-reduced-motion");

    if (!shell || !stageContent || !dockEl || !lensEl) {
      return;
    }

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

    let activeIndex = 0;
    let themePref = "pastel";
    let isImmersive = false;
    let reducedMotion = Boolean(systemReducedMotionQuery && systemReducedMotionQuery.matches);
    let reducedTransparency = Boolean(
      systemReducedTransparencyQuery && systemReducedTransparencyQuery.matches
    );
    let cvdMode = "normal";
    let hintDismissed = false;
    let activeShowoffBeat = 0;
    let activeCivicLens = "brief";

    const apolloMeta = {
      version: "v1.0.0",
      coreSize: "162 MB",
      modelPackSize: "12.7 GB",
      coreDownloadUrl: DEFAULT_CORE_DOWNLOAD_URL
    };

    const apolloStems = {
      drums: { label: "16-Pad Drums", active: true, pattern: [72, 34, 62, 28, 78, 40, 56, 30] },
      bass: { label: "Analog 808", active: true, pattern: [52, 68, 44, 76, 54, 64, 48, 70] },
      keys: { label: "SF2 Keys", active: true, pattern: [38, 48, 66, 54, 42, 60, 52, 44] },
      stem: { label: "ACE-Step Stem", active: true, pattern: [44, 58, 50, 64, 72, 56, 62, 50] }
    };

    try {
      const savedTheme = window.localStorage && window.localStorage.getItem(STORAGE_KEY_THEME);
      if (savedTheme && ["pastel", "light", "dark", "system"].includes(savedTheme)) {
        themePref = savedTheme;
      }
    } catch (_) {
      /* ignore storage blocks */
    }

    const hashIdx = resolveAppIndexFromHash(window.location && window.location.hash);
    if (hashIdx >= 0) {
      activeIndex = hashIdx;
    }

    function resolveThemeMode() {
      if (themePref === "system") {
        return systemDarkQuery && systemDarkQuery.matches ? "dark" : "light";
      }
      return themePref;
    }

    function getPalette(app) {
      return app.palettes[resolveThemeMode()];
    }

    /* Ambient Atmospheric Canvas */
    const canvas = document.getElementById("ambient-canvas");
    const ctx = canvas && typeof canvas.getContext === "function" ? canvas.getContext("2d") : null;
    const initPal = getPalette(APPS[activeIndex]);
    const currentColors = {
      a: [...initPal.orbA],
      b: [...initPal.orbB],
      c: [...initPal.orbC],
      ring: [...initPal.ringRgb]
    };
    const targetColors = {
      a: [...initPal.orbA],
      b: [...initPal.orbB],
      c: [...initPal.orbC],
      ring: [...initPal.ringRgb]
    };
    const pointerOffset = { x: 0, y: 0, tx: 0, ty: 0 };
    let animTime = 0;

    function resizeCanvas() {
      if (!canvas || !ctx) return;
      const dpr = Math.min(window.devicePixelRatio || 1, 2);
      canvas.width = Math.floor(window.innerWidth * dpr);
      canvas.height = Math.floor(window.innerHeight * dpr);
      ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    }

    function lerpColor(cur, tgt, alpha) {
      cur[0] += (tgt[0] - cur[0]) * alpha;
      cur[1] += (tgt[1] - cur[1]) * alpha;
      cur[2] += (tgt[2] - cur[2]) * alpha;
    }

    function drawSpatialMotif(w, h, motif) {
      if (!ctx) return;
      const resolved = resolveThemeMode();
      const baseOpacity = isImmersive
        ? resolved === "dark" ? 0.14 : 0.085
        : resolved === "dark" ? 0.06 : 0.032;
      const r = Math.round(currentColors.ring[0]);
      const g = Math.round(currentColors.ring[1]);
      const b = Math.round(currentColors.ring[2]);
      ctx.strokeStyle = "rgba(" + r + ", " + g + ", " + b + ", " + baseOpacity + ")";
      ctx.lineWidth = 1;

      const cx = w * 0.5 + pointerOffset.x * 0.5;
      const cy = h * 0.52 + pointerOffset.y * 0.5;

      if (motif === "waves") {
        for (let i = 0; i < 4; i++) {
          ctx.beginPath();
          const yBase = h * (0.26 + i * 0.16);
          for (let x = 0; x <= w; x += 24) {
            const phase = reducedMotion ? 0 : animTime * 1.1;
            const y = yBase + Math.sin(x * 0.0045 + phase + i * 1.1) * (isImmersive ? 22 : 10);
            if (x === 0) ctx.moveTo(x, y);
            else ctx.lineTo(x, y);
          }
          ctx.stroke();
        }
      } else if (motif === "frames") {
        for (let i = 1; i <= 3; i++) {
          const rw = Math.min(w * 0.72, 340 + i * 180);
          const rh = rw * 0.5625;
          ctx.strokeRect(cx - rw / 2, cy - rh / 2, rw, rh);
        }
      } else if (motif === "orbits") {
        for (let i = 1; i <= 4; i++) {
          const radius = Math.min(w, h) * (0.18 + i * 0.12);
          ctx.beginPath();
          ctx.ellipse(cx, cy, radius * 1.25, radius * 0.72, i * 0.18, 0, Math.PI * 2);
          ctx.stroke();
        }
      } else {
        for (let i = 1; i <= 3; i++) {
          const radius = Math.min(w, h) * (0.24 + i * 0.16);
          ctx.beginPath();
          ctx.arc(cx, cy, radius, 0, Math.PI * 2);
          ctx.stroke();
        }
      }
    }

    function drawAmbient() {
      if (!ctx) return;
      const w = window.innerWidth;
      const h = window.innerHeight;
      const resolved = resolveThemeMode();
      const lerpRate = reducedMotion ? 1 : 0.055;
      lerpColor(currentColors.a, targetColors.a, lerpRate);
      lerpColor(currentColors.b, targetColors.b, lerpRate);
      lerpColor(currentColors.c, targetColors.c, lerpRate);
      lerpColor(currentColors.ring, targetColors.ring, lerpRate);

      pointerOffset.x += (pointerOffset.tx - pointerOffset.x) * (reducedMotion ? 1 : 0.06);
      pointerOffset.y += (pointerOffset.ty - pointerOffset.y) * (reducedMotion ? 1 : 0.06);

      if (!reducedMotion) {
        animTime += 0.004;
      }

      ctx.clearRect(0, 0, w, h);

      const driftX = reducedMotion ? 0 : Math.sin(animTime) * 26;
      const driftY = reducedMotion ? 0 : Math.cos(animTime * 0.8) * 20;
      const intensity = resolved === "light" ? 0.48 : resolved === "dark" ? 0.56 : 0.68;
      const immBoost = isImmersive ? 1.24 : 1.0;

      const orbs = [
        {
          x: w * 0.18 + driftX + pointerOffset.x,
          y: h * 0.16 + driftY + pointerOffset.y,
          r: Math.max(w, h) * (isImmersive ? 0.64 : 0.50),
          rgb: currentColors.a,
          alpha: Math.min(0.92, intensity * immBoost)
        },
        {
          x: w * 0.84 - driftX * 0.8 - pointerOffset.x * 0.7,
          y: h * 0.24 - driftY * 0.7 + pointerOffset.y * 0.6,
          r: Math.max(w, h) * (isImmersive ? 0.58 : 0.46),
          rgb: currentColors.b,
          alpha: Math.min(0.86, intensity * 0.90 * immBoost)
        },
        {
          x: w * 0.50 + driftY * 0.9,
          y: h * 0.88 - driftX * 0.6 - pointerOffset.y,
          r: Math.max(w, h) * (isImmersive ? 0.56 : 0.44),
          rgb: currentColors.c,
          alpha: Math.min(0.84, intensity * 0.86 * immBoost)
        }
      ];

      for (const orb of orbs) {
        const grad = ctx.createRadialGradient(orb.x, orb.y, 0, orb.x, orb.y, orb.r);
        const r = Math.round(orb.rgb[0]);
        const g = Math.round(orb.rgb[1]);
        const b = Math.round(orb.rgb[2]);
        grad.addColorStop(0, "rgba(" + r + ", " + g + ", " + b + ", " + orb.alpha + ")");
        grad.addColorStop(0.55, "rgba(" + r + ", " + g + ", " + b + ", " + orb.alpha * 0.36 + ")");
        grad.addColorStop(1, "rgba(" + r + ", " + g + ", " + b + ", 0)");
        ctx.fillStyle = grad;
        ctx.fillRect(0, 0, w, h);
      }

      drawSpatialMotif(w, h, APPS[activeIndex].motif);
      if (typeof window.requestAnimationFrame === "function") {
        window.requestAnimationFrame(drawAmbient);
      }
    }

    if (ctx) {
      resizeCanvas();
      window.addEventListener("resize", resizeCanvas);
      window.addEventListener(
        "pointermove",
        (e) => {
          if (reducedMotion) return;
          const nx = (e.clientX / Math.max(window.innerWidth, 1) - 0.5) * 2;
          const ny = (e.clientY / Math.max(window.innerHeight, 1) - 0.5) * 2;
          pointerOffset.tx = nx * (isImmersive ? 18 : 7);
          pointerOffset.ty = ny * (isImmersive ? 14 : 5);
        },
        { passive: true }
      );
      if (typeof window.requestAnimationFrame === "function") {
        window.requestAnimationFrame(drawAmbient);
      }
    }

    /* Build Top Liquid Glass Tabs + Overflow-Aware Infinite Carousel */
    const tabButtons = [];

    APPS.forEach((app, idx) => {
      const btn = document.createElement("button");
      btn.type = "button";
      btn.setAttribute("role", "tab");
      btn.id = "tab-" + app.id;
      btn.dataset.index = String(idx);
      btn.setAttribute("aria-selected", idx === activeIndex ? "true" : "false");
      btn.className = "dock-tab";
      btn.innerHTML =
        '<span class="dock-glyph">' + app.glyphSvg + "</span><span>" + app.shortLabel + "</span>";
      btn.addEventListener("click", () => {
        if (!wasDragged) {
          selectApp(idx);
        }
      });
      dockEl.appendChild(btn);
      tabButtons.push(btn);
    });

    function updateDockGlyphColors() {
      tabButtons.forEach((btn, i) => {
        const glyph = btn.querySelector(".dock-glyph");
        if (glyph) glyph.style.color = getPalette(APPS[i]).ink;
      });
    }

    function updateDockOverflowState() {
      if (!dockCarousel) return;
      const overflowing = dockEl.scrollWidth > dockEl.clientWidth + 2;
      dockCarousel.dataset.overflow = overflowing ? "true" : "false";
      if (dockPrevBtn) dockPrevBtn.setAttribute("aria-hidden", overflowing ? "false" : "true");
      if (dockNextBtn) dockNextBtn.setAttribute("aria-hidden", overflowing ? "false" : "true");
    }

    function scrollActiveTabIntoView(idx, immediate) {
      const btn = tabButtons[idx];
      if (!btn || typeof dockEl.scrollTo !== "function") return;
      if (dockEl.scrollWidth <= dockEl.clientWidth + 2) return;
      const targetLeft = btn.offsetLeft - (dockEl.clientWidth - btn.offsetWidth) / 2;
      const clamped = Math.max(0, Math.min(dockEl.scrollWidth - dockEl.clientWidth, targetLeft));
      dockEl.scrollTo({
        left: clamped,
        behavior: immediate || reducedMotion ? "auto" : "smooth"
      });
    }

    function positionLensToTab(idx, immediate) {
      const btn = tabButtons[idx];
      if (!btn) return;
      const left = btn.offsetLeft;
      const width = btn.offsetWidth;
      if (immediate) lensEl.classList.add("is-dragging");
      lensEl.style.width = width + "px";
      lensEl.style.transform = "translate3d(" + left + "px, 0, 0)";
      if (immediate && typeof window.requestAnimationFrame === "function") {
        window.requestAnimationFrame(() => lensEl.classList.remove("is-dragging"));
      } else if (immediate) {
        lensEl.classList.remove("is-dragging");
      }
    }

    if (dockPrevBtn) {
      dockPrevBtn.addEventListener("click", () => {
        selectApp(stepCarouselIndex(activeIndex, -1, APPS.length));
      });
    }
    if (dockNextBtn) {
      dockNextBtn.addEventListener("click", () => {
        selectApp(stepCarouselIndex(activeIndex, 1, APPS.length));
      });
    }

    /* Pointer Drag-to-Scrub across the Liquid Glass capsule */
    let isPointerDown = false;
    let wasDragged = false;
    let capturedPointerId = null;
    let dragStartX = 0;

    dockEl.addEventListener("pointerdown", (e) => {
      if (e.button !== 0 && e.pointerType === "mouse") return;
      isPointerDown = true;
      wasDragged = false;
      capturedPointerId = null;
      dragStartX = e.clientX;
    });

    dockEl.addEventListener("pointermove", (e) => {
      if (!isPointerDown) return;
      if (Math.abs(e.clientX - dragStartX) > 6) {
        if (!wasDragged) {
          wasDragged = true;
          capturedPointerId = e.pointerId;
          try {
            dockEl.setPointerCapture(e.pointerId);
          } catch (_) {
            /* ignore */
          }
        }
        lensEl.classList.add("is-dragging");
        const dockRect = dockEl.getBoundingClientRect();
        const localX = e.clientX - dockRect.left + dockEl.scrollLeft;

        let bestIdx = activeIndex;
        let bestDist = Infinity;
        tabButtons.forEach((btn, i) => {
          const center = btn.offsetLeft + btn.offsetWidth / 2;
          const dist = Math.abs(localX - center);
          if (dist < bestDist) {
            bestDist = dist;
            bestIdx = i;
          }
        });

        const activeBtn = tabButtons[bestIdx];
        const minLeft = tabButtons[0].offsetLeft;
        const maxLeft = tabButtons[tabButtons.length - 1].offsetLeft;
        const clampedLeft = Math.max(
          minLeft,
          Math.min(maxLeft, localX - activeBtn.offsetWidth / 2)
        );

        lensEl.style.width = activeBtn.offsetWidth + "px";
        const stretch = reducedMotion ? "" : " scaleY(1.06)";
        lensEl.style.transform = "translate3d(" + clampedLeft + "px, 0, 0)" + stretch;

        if (bestIdx !== activeIndex) {
          selectApp(bestIdx, { skipLensSnap: true });
        }
      }
    });

    function finishDrag() {
      if (!isPointerDown) return;
      isPointerDown = false;
      if (capturedPointerId !== null) {
        try {
          dockEl.releasePointerCapture(capturedPointerId);
        } catch (_) {
          /* ignore */
        }
        capturedPointerId = null;
      }
      lensEl.classList.remove("is-dragging");
      positionLensToTab(activeIndex, false);
      scrollActiveTabIntoView(activeIndex, false);
      setTimeout(() => {
        wasDragged = false;
      }, 0);
    }

    dockEl.addEventListener("pointerup", finishDrag);
    dockEl.addEventListener("pointercancel", finishDrag);

    window.addEventListener("keydown", (e) => {
      if (e.target && (e.target.tagName === "INPUT" || e.target.tagName === "TEXTAREA")) return;
      if (e.key === "ArrowRight") {
        e.preventDefault();
        selectApp(stepCarouselIndex(activeIndex, 1, APPS.length));
      } else if (e.key === "ArrowLeft") {
        e.preventDefault();
        selectApp(stepCarouselIndex(activeIndex, -1, APPS.length));
      } else if (e.key === "Escape") {
        if (brandDropdown && !brandDropdown.hidden) {
          setDropdownOpen(false);
        } else if (isImmersive) {
          setImmersion(false);
        }
      }
    });

    /* Render Active Application Stage */
    function renderCta(cta, variantClass) {
      if (cta.href) {
        const idAttr = cta.id ? ' id="' + cta.id + '"' : "";
        return (
          '<a class="btn ' + variantClass + '"' + idAttr + ' href="' + cta.href + '">' +
          cta.label +
          "</a>"
        );
      }
      return (
        '<button type="button" data-cta-action="' +
        cta.action +
        '" class="btn ' +
        variantClass +
        '">' +
        cta.label +
        "</button>"
      );
    }

    function renderAppSpecificStage(app) {
      const pal = getPalette(app);

      if (app.id === "studio") {
        const cards = APPS.slice(1)
          .map((item, offset) => {
            const p = getPalette(item);
            const statusText =
              item.id === "apollo" ? "Live \u00B7 " + apolloMeta.version : item.status;
            return (
              '<button type="button" data-jump-app="' +
              (offset + 1) +
              '" class="stage-card suite-card">' +
              '<div class="suite-card-top">' +
              '<span class="suite-glyph-box" style="background:' +
              p.tint +
              "; color:" +
              p.ink +
              "; border:1px solid " +
              p.tintBorder +
              ';">' +
              item.glyphSvg +
              "</span>" +
              '<span class="app-pill" style="background:' +
              p.tint +
              "; color:" +
              p.ink +
              "; border-color:" +
              p.tintBorder +
              ';">' +
              item.statusGlyph +
              " " +
              statusText +
              "</span>" +
              "</div>" +
              '<div class="suite-card-body">' +
              '<h3 class="suite-card-title">' +
              item.name +
              "</h3>" +
              '<p class="suite-card-desc">' +
              item.tagline +
              "</p>" +
              "</div>" +
              '<div class="suite-card-footer">' +
              '<span class="suite-card-domain">' +
              item.domain +
              "</span>" +
              '<span class="suite-card-cta" style="color:' +
              p.ink +
              ';">Explore \u2192</span>' +
              "</div>" +
              "</button>"
            );
          })
          .join("");

        return (
          '<div class="stage-section">' +
          "<div>" +
          '<div class="section-bar">' +
          '<h2 class="section-kicker">Applications in the LikuLabs Suite</h2>' +
          '<span class="section-caption">3 active applications \u00B7 more in refinement</span>' +
          "</div>" +
          '<div class="suite-grid">' +
          cards +
          "</div>" +
          "</div>" +
          '<div class="pillars-grid">' +
          '<div class="stage-card">' +
          '<p class="pillar-title">01 \u00B7 Local-First Craft</p>' +
          '<p class="pillar-copy">Native performance designed to feel responsive and dependable on your own hardware first.</p>' +
          "</div>" +
          '<div class="stage-card">' +
          '<p class="pillar-title">02 \u00B7 Accessible by Default</p>' +
          '<p class="pillar-copy">Okabe-Ito &amp; Paul Tol colorblind-safe hues paired with geometric glyphs across Pastel, Light, and Dark.</p>' +
          "</div>" +
          '<div class="stage-card">' +
          '<p class="pillar-title">03 \u00B7 Independent Worlds</p>' +
          '<p class="pillar-copy">Each LikuLabs application grows cleanly from this studio hub into its own dedicated subdomain.</p>' +
          "</div>" +
          "</div>" +
          "</div>"
        );
      }

      if (app.id === "apollo") {
        const stemPalettes = [
          getPalette(APPS[1]),
          getPalette(APPS[0]),
          getPalette(APPS[2]),
          getPalette(APPS[3])
        ];
        const stemRows = Object.entries(apolloStems)
          .map(([key, s], i) => {
            const sc = stemPalettes[i];
            const bars = s.pattern
              .map(
                (h) =>
                  '<span class="stem-bar" style="height:' +
                  (s.active ? h : 16) +
                  "%; background:" +
                  sc.ink +
                  "; opacity:" +
                  (s.active ? 0.78 : 0.20) +
                  ';"></span>'
              )
              .join("");
            return (
              '<button type="button" data-toggle-stem="' +
              key +
              '" aria-pressed="' +
              s.active +
              '" class="stem-btn" style="background:' +
              (s.active ? sc.tint : "var(--surface-recessed)") +
              "; border-color:" +
              (s.active ? sc.tintBorder : "var(--hairline)") +
              ';">' +
              '<span class="stem-check" style="background:' +
              (s.active ? sc.inkSolid : "var(--hairline-strong)") +
              '; color:var(--btn-primary-text);">' +
              (s.active ? "\u2713" : "\u00B7") +
              "</span>" +
              '<span class="stem-meta"><span class="stem-name">' +
              s.label +
              '</span><span class="stem-state">' +
              (s.active ? "Active in Mix" : "Muted") +
              "</span></span>" +
              '<span class="stem-bars" aria-hidden="true">' +
              bars +
              "</span>" +
              "</button>"
            );
          })
          .join("");

        return (
          '<div class="split-grid">' +
          '<div class="stage-card stack-sm">' +
          '<div class="detail-card-head">' +
          '<div><h2 class="section-kicker" style="color:' +
          pal.ink +
          ';">Interactive Stem Focus</h2><p class="section-caption" style="margin:2px 0 0;">Tap any stem lane to toggle active mix layers</p></div>' +
          '<span class="app-pill mono">92 BPM \u00B7 C MIN</span>' +
          "</div>" +
          '<div class="stack-sm">' +
          stemRows +
          "</div>" +
          "</div>" +
          '<div class="stack-md">' +
          '<div class="stage-card">' +
          '<h3 class="section-kicker">Verified ' +
          apolloMeta.version +
          " Distribution</h3>" +
          '<dl class="spec-list">' +
          '<div class="spec-row"><dt>Apollo Core (Bundle 1)</dt><dd>Free \u00B7 ' +
          apolloMeta.coreSize +
          " Signed</dd></div>" +
          '<div class="spec-row"><dt>Offline AI Pack (Bundle 2)</dt><dd>' +
          apolloMeta.modelPackSize +
          " \u00B7 Gemma 4 + ACE-Step</dd></div>" +
          '<div class="spec-row"><dt>Commercial Plans</dt><dd>$9/mo \u00B7 $79/yr \u00B7 $99 Founder</dd></div>' +
          "</dl>" +
          '<div style="margin-top:14px; display:flex; flex-wrap:wrap; gap:8px;">' +
          '<a class="btn btn-secondary btn-sm" href="https://apollo.likulabs.com/docs.html">Read Visual Docs</a>' +
          '<a class="btn btn-secondary btn-sm" href="https://apollo.likulabs.com/support.html">Apollo Support</a>' +
          "</div>" +
          "</div>" +
          '<details class="stage-card disclosure-card">' +
          '<summary><span>System Requirements</span><span style="color:' +
          pal.ink +
          ';">\u25BE</span></summary>' +
          '<p class="disclosure-body">Windows 10/11 64-bit native C++/JUCE. Apollo Core runs on any 4-core CPU with 8 GB RAM; the optional Offline AI Model Pack uses NVIDIA RTX 8 GB+ VRAM with a 30-day offline license grace window.</p>' +
          "</details>" +
          "</div>" +
          "</div>"
        );
      }

      if (app.id === "showoff") {
        const beat = SHOWOFF_BEATS[activeShowoffBeat];
        const selectorButtons = SHOWOFF_BEATS.map(
          (b, idx) =>
            '<button type="button" data-showoff-beat="' +
            idx +
            '" class="selector-btn' +
            (activeShowoffBeat === idx ? " is-active" : "") +
            '">' +
            '<span class="selector-leading"><span class="selector-code">' +
            b.code +
            '</span><span class="selector-label">' +
            b.title +
            "</span></span>" +
            '<span class="selector-status">' +
            (activeShowoffBeat === idx ? "Active" : "View") +
            "</span>" +
            "</button>"
        ).join("");

        const beatTiles = SHOWOFF_BEATS.map(
          (b, idx) =>
            '<div class="beat-tile' +
            (activeShowoffBeat === idx ? " is-active" : "") +
            '">' +
            '<div class="beat-index">' +
            (idx + 1) +
            "/4</div>" +
            '<span class="beat-name">Beat ' +
            b.code +
            "</span>" +
            "</div>"
        ).join("");

        return (
          '<div class="split-grid split-grid-reverse">' +
          '<div class="stack-sm">' +
          '<h2 class="section-kicker" style="margin-bottom:4px;">Hands-Free Flow</h2>' +
          selectorButtons +
          "</div>" +
          '<div class="stage-card stack-md">' +
          '<div class="detail-card-head">' +
          '<h3 class="detail-card-title">' +
          beat.code +
          " \u00B7 " +
          beat.title +
          "</h3>" +
          '<span class="app-pill">' +
          beat.meta +
          "</span>" +
          "</div>" +
          '<p class="detail-card-copy">' +
          beat.summary +
          "</p>" +
          '<div class="beat-strip" aria-label="Showoff 4-beat hands-free progression">' +
          beatTiles +
          "</div>" +
          "</div>" +
          "</div>"
        );
      }

      /* CivicBrief (CivicPulse) */
      const lens = CIVIC_LENSES[activeCivicLens];
      const lensButtons = Object.entries(CIVIC_LENSES)
        .map(
          ([k, item]) =>
            '<button type="button" data-civic-lens="' +
            k +
            '" class="selector-btn' +
            (activeCivicLens === k ? " is-active" : "") +
            '">' +
            '<span class="selector-leading"><span class="selector-code">' +
            item.glyph +
            '</span><span class="selector-label">' +
            item.label +
            "</span></span>" +
            '<span class="selector-status">' +
            (activeCivicLens === k ? "Selected" : "\u2192") +
            "</span>" +
            "</button>"
        )
        .join("");

      return (
        '<div class="split-grid split-grid-reverse">' +
        '<div class="stack-sm">' +
        '<h2 class="section-kicker" style="margin-bottom:4px;">Briefing Lenses</h2>' +
        lensButtons +
        "</div>" +
        '<div class="stage-card stack-md">' +
        '<div><span class="app-pill">' +
        lens.glyph +
        " " +
        lens.label +
        "</span></div>" +
        '<h3 class="detail-card-title" style="font-size:1.05rem;">' +
        lens.headline +
        "</h3>" +
        '<p class="detail-card-copy">' +
        lens.note +
        "</p>" +
        '<ul class="bullet-list">' +
        '<li><span class="bullet-mark">\u25CF</span><span>Self-contained preview inside LikuLabs until its dedicated subdomain launches.</span></li>' +
        '<li><span class="bullet-mark">\u25CF</span><span>Designed for calm reading cadence and full colorblind legibility.</span></li>' +
        "</ul>" +
        "</div>" +
        "</div>"
      );
    }

    function renderStage(app) {
      const statusText =
        app.id === "apollo" ? "Live \u00B7 " + apolloMeta.version : app.status;
      const secondaryCta =
        app.id === "apollo"
          ? Object.assign({}, app.secondaryCta, {
              label: "Download Core (Free \u00B7 " + apolloMeta.coreSize + ")",
              href: apolloMeta.coreDownloadUrl
            })
          : app.secondaryCta;

      stageContent.innerHTML =
        '<div class="hero-header">' +
        '<div class="hero-copy">' +
        '<div class="hero-meta-row">' +
        '<span class="app-pill"><span aria-hidden="true">' +
        app.statusGlyph +
        "</span><span>" +
        statusText +
        "</span></span>" +
        '<span class="hero-domain">' +
        app.domain +
        "</span>" +
        "</div>" +
        '<h1 class="hero-title">' +
        app.heroTitle +
        "</h1>" +
        '<p class="hero-body">' +
        app.heroBody +
        "</p>" +
        "</div>" +
        '<div class="hero-actions">' +
        renderCta(app.primaryCta, "btn-primary") +
        renderCta(secondaryCta, "btn-secondary") +
        "</div>" +
        "</div>" +
        renderAppSpecificStage(app);

      wireStageEvents();
    }

    function wireStageEvents() {
      stageContent.querySelectorAll("[data-jump-app]").forEach((btn) => {
        btn.addEventListener("click", () => selectApp(Number(btn.dataset.jumpApp)));
      });

      stageContent.querySelectorAll("[data-cta-action]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const action = btn.dataset.ctaAction || "";
          if (action.startsWith("switch:")) {
            const idx = APPS.findIndex((a) => a.id === action.split(":")[1]);
            if (idx >= 0) selectApp(idx);
          } else if (action === "toggle-immersive") {
            setImmersion(!isImmersive);
          } else if (action === "focus-showoff-stage") {
            const el = stageContent.querySelector("[data-showoff-beat]");
            if (el) el.focus();
          } else if (action === "focus-civic-stage") {
            const el = stageContent.querySelector("[data-civic-lens]");
            if (el) el.focus();
          }
        });
      });

      stageContent.querySelectorAll("[data-toggle-stem]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const k = btn.dataset.toggleStem;
          if (apolloStems[k]) {
            apolloStems[k].active = !apolloStems[k].active;
            renderStage(APPS[activeIndex]);
          }
        });
      });

      stageContent.querySelectorAll("[data-showoff-beat]").forEach((btn) => {
        btn.addEventListener("click", () => {
          activeShowoffBeat = Number(btn.dataset.showoffBeat);
          renderStage(APPS[activeIndex]);
        });
      });

      stageContent.querySelectorAll("[data-civic-lens]").forEach((btn) => {
        btn.addEventListener("click", () => {
          activeCivicLens = btn.dataset.civicLens;
          renderStage(APPS[activeIndex]);
        });
      });
    }

    /* Apply Theme & App Palette */
    function applyThemeTokens(app) {
      const resolved = resolveThemeMode();
      const pal = getPalette(app);

      shell.dataset.app = app.id;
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

      targetColors.a = [...pal.orbA];
      targetColors.b = [...pal.orbB];
      targetColors.c = [...pal.orbC];
      targetColors.ring = [...pal.ringRgb];

      if (topContextLabel) topContextLabel.textContent = app.tagline;
      updateDockGlyphColors();
      updateSettingsBadge();
      updateThemeButtons();
      updateCvdButtons();
      updateImmersionButtons();
    }

    function selectApp(idx, opts) {
      const options = opts || {};
      const clamped = Math.max(0, Math.min(APPS.length - 1, idx));
      const changed = clamped !== activeIndex;
      activeIndex = clamped;
      const app = APPS[activeIndex];

      if (!hintDismissed && changed && dockHint) {
        hintDismissed = true;
        dockHint.style.opacity = "0";
        setTimeout(() => {
          dockHint.hidden = true;
        }, 300);
      }

      tabButtons.forEach((btn, i) => {
        btn.setAttribute("aria-selected", i === activeIndex ? "true" : "false");
      });

      applyThemeTokens(app);
      if (!options.skipLensSnap) {
        positionLensToTab(activeIndex, Boolean(options.immediate));
        scrollActiveTabIntoView(activeIndex, Boolean(options.immediate));
      }

      if (
        changed &&
        !options.skipHash &&
        window.history &&
        typeof window.history.replaceState === "function"
      ) {
        const nextHash = app.id === "studio" ? window.location.pathname : "#" + app.id;
        try {
          window.history.replaceState(null, "", nextHash);
        } catch (_) {
          /* ignore file:// restrictions */
        }
      }

      if (changed && !reducedMotion) {
        stageContent.classList.add("is-switching");
        setTimeout(() => {
          renderStage(app);
          if (typeof window.requestAnimationFrame === "function") {
            window.requestAnimationFrame(() => stageContent.classList.remove("is-switching"));
          } else {
            stageContent.classList.remove("is-switching");
          }
        }, 140);
      } else {
        renderStage(app);
      }
    }

    /* Brand Chevron Menu Controls */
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

    function updateSettingsBadge() {
      if (!menuSettingsBadge) return;
      const modeCap = themePref.charAt(0).toUpperCase() + themePref.slice(1);
      const stageCap = isImmersive ? "Immersive" : "Window";
      menuSettingsBadge.textContent = modeCap + " \u00B7 " + stageCap;
    }

    function updateThemeButtons() {
      document.querySelectorAll("[data-theme-choice]").forEach((btn) => {
        const active = btn.dataset.themeChoice === themePref;
        btn.classList.toggle("is-active", active);
        btn.setAttribute("aria-checked", String(active));
      });
    }

    function updateImmersionButtons() {
      if (btnWindow) {
        btnWindow.classList.toggle("is-active", !isImmersive);
        btnWindow.setAttribute("aria-pressed", String(!isImmersive));
      }
      if (btnImmersive) {
        btnImmersive.classList.toggle("is-active", isImmersive);
        btnImmersive.setAttribute("aria-pressed", String(isImmersive));
      }
      if (btnExitImmersive) {
        btnExitImmersive.hidden = !isImmersive;
      }
    }

    function updateCvdButtons() {
      document.querySelectorAll("[data-cvd-choice]").forEach((btn) => {
        const active = btn.dataset.cvdChoice === cvdMode;
        btn.classList.toggle("is-active", active);
        btn.setAttribute("aria-checked", String(active));
      });
    }

    function setImmersion(next) {
      isImmersive = Boolean(next);
      shell.dataset.immersion = isImmersive ? "immersive" : "window";
      updateImmersionButtons();
      updateSettingsBadge();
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

    document.querySelectorAll("[data-menu-panel]").forEach((btn) => {
      btn.addEventListener("click", () => showMenuPanel(btn.dataset.menuPanel));
    });

    document.querySelectorAll("[data-theme-choice]").forEach((btn) => {
      btn.addEventListener("click", () => {
        themePref = btn.dataset.themeChoice;
        try {
          if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
        } catch (_) {
          /* ignore */
        }
        applyThemeTokens(APPS[activeIndex]);
        renderStage(APPS[activeIndex]);
      });
    });

    if (systemDarkQuery && typeof systemDarkQuery.addEventListener === "function") {
      systemDarkQuery.addEventListener("change", () => {
        if (themePref === "system") {
          applyThemeTokens(APPS[activeIndex]);
          renderStage(APPS[activeIndex]);
        }
      });
    }

    if (btnWindow) btnWindow.addEventListener("click", () => setImmersion(false));
    if (btnImmersive) btnImmersive.addEventListener("click", () => setImmersion(true));
    if (btnExitImmersive) btnExitImmersive.addEventListener("click", () => setImmersion(false));

    document.querySelectorAll("[data-cvd-choice]").forEach((btn) => {
      btn.addEventListener("click", () => {
        cvdMode = btn.dataset.cvdChoice;
        document.documentElement.dataset.cvd = cvdMode;
        updateCvdButtons();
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

    window.addEventListener("hashchange", () => {
      const idx = resolveAppIndexFromHash(window.location && window.location.hash);
      if (idx >= 0 && idx !== activeIndex) {
        selectApp(idx, { skipHash: true });
      }
    });

    /* Live Manifest Hydration for Apollo Card (non-blocking, graceful fallback) */
    function hydrateApolloManifest() {
      if (typeof fetch !== "function") return;
      const manifestUrl =
        (window.LIKULABS_HUB && window.LIKULABS_HUB.manifestUrl) || DEFAULT_MANIFEST_URL;
      fetch(manifestUrl, { mode: "cors" })
        .then((res) => (res && res.ok ? res.json() : null))
        .then((data) => {
          if (!data || typeof data !== "object") return;
          const ver = data.latest_version || data.version || (data.core && data.core.version);
          if (typeof ver === "string" && ver.trim()) {
            apolloMeta.version = ver.trim().startsWith("v") ? ver.trim() : "v" + ver.trim();
          }
          if (data.core && data.core.size_bytes) {
            apolloMeta.coreSize = formatByteSize(data.core.size_bytes, apolloMeta.coreSize);
          }
          if (data.core && typeof data.core.download_url === "string" && data.core.download_url.startsWith("https://")) {
            apolloMeta.coreDownloadUrl = data.core.download_url;
          }
          if (data.model_pack && data.model_pack.size_bytes) {
            apolloMeta.modelPackSize = formatByteSize(
              data.model_pack.size_bytes,
              apolloMeta.modelPackSize
            );
          }
          if (activeIndex === 0 || activeIndex === 1) {
            renderStage(APPS[activeIndex]);
          }
        })
        .catch(() => {
          /* Keep verified static fallback metadata */
        });
    }

    /* Observe Dock Resize for Automatic Infinite-Carousel Arrows */
    function syncDockMetrics() {
      updateDockOverflowState();
      positionLensToTab(activeIndex, true);
      scrollActiveTabIntoView(activeIndex, true);
    }

    if (typeof window.ResizeObserver === "function") {
      const ro = new window.ResizeObserver(syncDockMetrics);
      ro.observe(dockEl);
      if (dockCarousel) ro.observe(dockCarousel);
    }
    window.addEventListener("resize", syncDockMetrics);

    /* Expose live controller hooks for deterministic verification */
    window.LIKULABS_HUB.getState = () => ({
      activeIndex,
      activeAppId: APPS[activeIndex].id,
      themePref,
      resolvedTheme: resolveThemeMode(),
      isImmersive,
      cvdMode,
      reducedMotion,
      reducedTransparency,
      overflowing: Boolean(dockCarousel && dockCarousel.dataset.overflow === "true")
    });
    window.LIKULABS_HUB.selectApp = selectApp;
    window.LIKULABS_HUB.syncDockMetrics = syncDockMetrics;

    /* Initial Mount */
    showMenuPanel("settings");
    setImmersion(false);
    applyThemeTokens(APPS[activeIndex]);
    renderStage(APPS[activeIndex]);
    if (typeof window.requestAnimationFrame === "function") {
      window.requestAnimationFrame(syncDockMetrics);
    } else {
      syncDockMetrics();
    }
    hydrateApolloManifest();
  }

  if (document.readyState === "loading") {
    document.addEventListener("DOMContentLoaded", boot);
  } else {
    boot();
  }
})();
