/* ==========================================================================
   CivicBrief (CivicPulse) — Minimalist D1-Backed Civic Workspace Controller
   Connects live to https://civic-api.likulabs.com (dedicated D1 database)
   and shares unified LikuLabs Account SSO & Theme sync via auth.js.
   ========================================================================== */
(function () {
  "use strict";

  const API_BASE =
    (typeof window !== "undefined" && window.CIVICBRIEF_API_BASE) ||
    "https://civic-api.likulabs.com";
  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";

  const PALETTES = {
    pastel: {
      base: "#F6F5FB",
      orbA: [224, 218, 248],
      orbB: [212, 229, 247],
      orbC: [236, 224, 245],
      tint: "#ECE8FA",
      tintBorder: "rgba(86, 68, 148, 0.22)",
      ink: "#4E3E8C",
      inkSolid: "#473782",
    },
    light: {
      base: "#F8F8FA",
      orbA: [236, 233, 248],
      orbB: [234, 240, 248],
      orbC: [242, 236, 246],
      tint: "#F2EFFB",
      tintBorder: "rgba(86, 68, 148, 0.20)",
      ink: "#4E3E8C",
      inkSolid: "#4E3E8C",
    },
    dark: {
      base: "#12131B",
      orbA: [72, 58, 122],
      orbB: [46, 64, 108],
      orbC: [84, 52, 106],
      tint: "rgba(180, 165, 245, 0.16)",
      tintBorder: "rgba(196, 181, 253, 0.30)",
      ink: "#C4B5FD",
      inkSolid: "#C4B5FD",
    },
  };

  /* Local ZIP fallback preserves offline/unit-test parity while live D1 resolves expanding US packs */
  const LOCAL_ZIP_DIRECTORY = {
    "94022": { city: "Los Altos / Los Altos Hills", county: "Santa Clara County", state: "CA", csa: true, rentRule: "California AB 1482 Tenant Protection Act" },
    "94024": { city: "Los Altos", county: "Santa Clara County", state: "CA", csa: true, rentRule: "California AB 1482 Tenant Protection Act" },
    "94040": { city: "Mountain View", county: "Santa Clara County", state: "CA", csa: true, rentRule: "Mountain View CSFRA Rent Stabilization" },
    "94041": { city: "Mountain View", county: "Santa Clara County", state: "CA", csa: true, rentRule: "Mountain View CSFRA Rent Stabilization" },
    "94043": { city: "Mountain View", county: "Santa Clara County", state: "CA", csa: true, rentRule: "Mountain View CSFRA Rent Stabilization" },
    "94085": { city: "Sunnyvale", county: "Santa Clara County", state: "CA", csa: false, rentRule: "California AB 1482 + Sunnyvale Community Services" },
    "94086": { city: "Sunnyvale", county: "Santa Clara County", state: "CA", csa: false, rentRule: "California AB 1482 + Sunnyvale Community Services" },
    "94087": { city: "Sunnyvale", county: "Santa Clara County", state: "CA", csa: false, rentRule: "California AB 1482 + Sunnyvale Community Services" },
    "94301": { city: "Palo Alto", county: "Santa Clara County", state: "CA", csa: false, rentRule: "California AB 1482 + Palo Alto Mediation" },
    "95014": { city: "Cupertino", county: "Santa Clara County", state: "CA", csa: false, rentRule: "California AB 1482 + West Valley Community Services" },
    "95112": { city: "San Jose", county: "Santa Clara County", state: "CA", csa: false, rentRule: "San Jose Apartment Rent Ordinance (ARO)" },
    "94102": { city: "San Francisco", county: "San Francisco County", state: "CA", csa: false, rentRule: "San Francisco Rent Ordinance" },
    "90012": { city: "Los Angeles", county: "Los Angeles County", state: "CA", csa: false, rentRule: "Los Angeles County RSO / AB 1482" },
  };

  const SCREENS = [
    {
      id: "portal",
      shortLabel: "01 Resident Portal",
      title: "Resident Portal & Approximate Map Layers",
      src: "assets/screenshots/resident-dashboard.png",
      alt: "CivicPulse Resident Portal displaying Active Jurisdiction switcher and approximate map layers.",
      caption: "Jurisdiction-aware resident portal showing approximate civic boundaries without silent ZIP guessing.",
      hotspots: [
        { x: 24, y: 18, label: "Active Jurisdiction Switcher", detail: "Select covered municipalities, counties, or state briefs cleanly." },
        { x: 64, y: 55, label: "Approximate Civic Layers", detail: "Boundaries are clearly labeled informational and never substitute for official parcel records." },
      ],
    },
    {
      id: "incident",
      shortLabel: "02 Incident Notes",
      title: "Privacy-First Civic Incident Note Intake",
      src: "assets/screenshots/incident-intake.png",
      alt: "CivicPulse personal incident note intake showing non-311 disclaimer.",
      caption: "Record personal civic notes synced to your LikuLabs Account with clear non-311 guidance.",
      hotspots: [
        { x: 48, y: 34, label: "Optional Contact & EXIF Scrubbing", detail: "Photos are scrubbed of location metadata before saving; no PII required." },
        { x: 50, y: 74, label: "Explicit Non-311 Clarification", detail: "Personal notes never claim to submit an official 311 or municipal ticket." },
      ],
    },
    {
      id: "passport",
      shortLabel: "03 Benefit Passport",
      title: "Anonymous Multi-Benefit Eligibility Passport",
      src: "assets/screenshots/benefit-passport-los-altos.png",
      alt: "Anonymous presumptive eligibility passport for Los Altos ZIP 94022.",
      caption: "Browser-local presumptive screening for Los Altos 94022 with CSA service-area detection.",
      hotspots: [
        { x: 46, y: 26, label: "Zero-PII Local Screening", detail: "Household size and income stay in the browser with zero names, SSNs, or emails." },
        { x: 50, y: 66, label: "Service-Area Agency Matches", detail: "Surfaces CSA, CalFresh, Medi-Cal, CARE/FERA, and official verification links." },
      ],
    },
    {
      id: "rent",
      shortLabel: "04 Rent Guidance",
      title: "AB 1482 & Local Rent-Protection Draft",
      src: "assets/screenshots/rent-draft-ab1482.png",
      alt: "AB 1482 rent review draft with blank party details and not-filed notice.",
      caption: "Informational rent-increase calculator and review draft with blank party placeholders.",
      hotspots: [
        { x: 48, y: 30, label: "Local Ordinance Detection", detail: "Distinguishes CSFRA, San Jose ARO, SF/LA RSO, and California AB 1482." },
        { x: 50, y: 74, label: "Blank Review Draft Only", detail: "Drafts are for resident review and are never automatically filed or served." },
      ],
    },
  ];

  function escapeHtml(s) {
    return String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
  }

  function evaluateBenefitScreen(zipInput, householdSize, monthlyIncome, remoteZip) {
    const cleanZip = String(zipInput || "").trim();
    if (!/^\d{5}$/.test(cleanZip)) {
      return {
        resolved: false,
        reason: "Enter a five-digit ZIP code. ZIP+4 inputs are not silently shortened or guessed.",
        title: "Unresolved ZIP Format",
        detail: "Enter a five-digit ZIP code. ZIP+4 inputs are not silently shortened or guessed.",
        fplPercent: null,
        programs: [],
        rentRule: "Select or enter a supported five-digit ZIP code to inspect local rent rules.",
      };
    }

    let entry = null;
    if (remoteZip && remoteZip.resolved) {
      const tags = Array.isArray(remoteZip.serviceTags) ? remoteZip.serviceTags : [];
      entry = {
        city: remoteZip.cityLabel || remoteZip.jurisdictionName,
        county: remoteZip.countyName || "",
        state: remoteZip.stateCode || "CA",
        csa: tags.includes("csa"),
        rentRule: remoteZip.rentProgram || "California AB 1482 Tenant Protection Act",
      };
    } else if (LOCAL_ZIP_DIRECTORY[cleanZip]) {
      entry = LOCAL_ZIP_DIRECTORY[cleanZip];
    }

    if (!entry) {
      return {
        resolved: false,
        reason:
          "ZIP " +
          cleanZip +
          " stays explicitly unresolved until its county is added to CivicBrief's live database.",
        title: "Unresolved ZIP (" + cleanZip + ")",
        detail:
          "ZIP " +
          cleanZip +
          " is not yet in CivicBrief's live county coverage. CivicBrief never guesses nearby cities — add it under National Rollout.",
        fplPercent: null,
        programs: [],
        rentRule: "Verify local tenant protections and county human services with your local city or county clerk.",
      };
    }

    const hh = Math.max(1, Math.min(10, Number(householdSize) || 1));
    const income = Math.max(0, Number(monthlyIncome) || 0);
    const fplMonthly = 1255 + (hh - 1) * 448;
    const fplPercent = Math.round((income / fplMonthly) * 100);

    const programs = [];
    if (fplPercent <= 200) {
      programs.push({
        name: "CalFresh / SNAP Nutrition Assistance",
        tag: "Preliminary Match",
        note: "Household estimate (" + fplPercent + "% FPL) is within standard 200% FPL screening range. Confirm with county social services.",
      });
      programs.push({
        name: "Utility Discount (CARE / FERA / LIHEAP)",
        tag: "Preliminary Match",
        note: "Estimated within utility rate-relief thresholds. Apply directly with your utility provider.",
      });
    }
    if (fplPercent <= 138) {
      programs.push({
        name: "Medi-Cal / Medicaid Coverage",
        tag: "Preliminary Match",
        note: "Estimated within adult MAGI Medi-Cal range (<=138% FPL). Confirm directly via BenefitsCal.",
      });
    }
    if (entry.csa && fplPercent <= 300) {
      programs.push({
        name: "Community Services Agency (CSA) Emergency & Rent Assistance",
        tag: "Local Service Area",
        note: "ZIP " + cleanZip + " (" + entry.city + ") is inside CSA's Mountain View / Los Altos / Los Altos Hills service area.",
      });
    }
    if (programs.length === 0) {
      programs.push({
        name: "Local Civic Resource & Rent Guidance Directory",
        tag: "Informational",
        note: "Income estimate (" + fplPercent + "% FPL) exceeds typical means-tested screeners; tenant rules and clerk filings still apply.",
      });
    }

    return {
      resolved: true,
      city: entry.city,
      title: entry.city + ", " + entry.state + " (ZIP " + cleanZip + ")",
      detail: entry.county + " · Browser-local presumptive screen only (not an approval or award).",
      fplPercent,
      programs,
      rentRule: entry.rentRule,
    };
  }

  if (typeof window !== "undefined") {
    window.LIKULABS_CIVICBRIEF = {
      API_BASE,
      ZIP_DIRECTORY: LOCAL_ZIP_DIRECTORY,
      SCREENS,
      evaluateBenefitScreen,
    };
  }

  function boot() {
    if (typeof document === "undefined" || typeof document.getElementById !== "function") return;
    const shell = document.getElementById("likulabs-shell");
    if (!shell) return;

    const authApi = window.LIKULABS_AUTH || null;
    const shared = authApi ? authApi.readSharedTheme() : null;
    let themePref = (shared && shared.themePref) || "pastel";
    let visionMode = (shared && shared.visionMode) || "standard";
    let isImmersive = false;
    let activeJurId = "mv";
    let jurisdictions = [];
    let savedJurIds = new Set();
    let activeScreen = 0;
    let activeHotspot = 0;
    let lastRemoteZip = null;
    let currentAuthState = { authenticated: false, user: null };

    const auth = authApi ? authApi.createAuthClient() : null;
    if (auth) {
      auth.mountPanel(document.getElementById("panel-login"), {
        badgeEl: document.getElementById("menu-login-badge"),
        labelEl: document.getElementById("menu-login-label"),
      });
      auth.subscribe((st) => {
        currentAuthState = st;
        if (st.authenticated) {
          loadUserWorkspace();
        } else {
          savedJurIds = new Set();
          renderWorkspaceAuthState([], []);
        }
      });
      auth.refreshSession();
    }

    function resolveTheme() {
      if (themePref === "system") {
        return window.matchMedia && window.matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light";
      }
      return themePref;
    }

    function applyTheme() {
      const resolved = resolveTheme();
      const pal = PALETTES[resolved] || PALETTES.pastel;
      shell.dataset.themePref = themePref;
      shell.dataset.resolvedTheme = resolved;
      shell.style.setProperty("--env-base", pal.base);
      shell.style.setProperty("--app-tint", pal.tint);
      shell.style.setProperty("--app-tint-border", pal.tintBorder);
      shell.style.setProperty("--app-ink", pal.ink);
      shell.style.setProperty("--app-ink-solid", pal.inkSolid);
      document.documentElement.style.setProperty("--env-base", pal.base);
      if (visionMode === "none" || visionMode === "standard") {
        shell.style.filter = "none";
      } else {
        shell.style.filter = "url(#cvd-" + visionMode + ")";
      }
      const badge = document.getElementById("menu-settings-badge");
      if (badge) {
        const cap = themePref.charAt(0).toUpperCase() + themePref.slice(1);
        badge.textContent = cap + " \u00B7 " + (isImmersive ? "Immersive" : "Window");
      }
      document.querySelectorAll("[data-theme-mode]").forEach((b) => {
        b.classList.toggle("is-active", b.dataset.themeMode === themePref);
      });
      document.querySelectorAll("[data-vision-mode]").forEach((b) => {
        b.classList.toggle("is-active", b.dataset.visionMode === visionMode);
      });
      try {
        window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
      } catch (_) {
        /* ignore */
      }
      if (authApi) authApi.writeSharedTheme({ themePref, visionMode });
    }

    /* Header menu wiring */
    const menuBtn = document.getElementById("brand-menu-btn");
    const dropdown = document.getElementById("brand-dropdown");
    const chevron = document.getElementById("brand-chevron");
    if (menuBtn && dropdown) {
      menuBtn.addEventListener("click", (e) => {
        e.stopPropagation();
        const open = dropdown.hidden;
        dropdown.hidden = !open;
        menuBtn.setAttribute("aria-expanded", String(open));
        if (chevron) chevron.classList.toggle("is-open", open);
      });
      document.addEventListener("click", (e) => {
        const p = typeof e.composedPath === "function" ? e.composedPath() : [];
        if (!dropdown.hidden && !dropdown.contains(e.target) && !menuBtn.contains(e.target) && !p.includes(dropdown)) {
          dropdown.hidden = true;
          menuBtn.setAttribute("aria-expanded", "false");
          if (chevron) chevron.classList.remove("is-open");
        }
      });
    }

    document.querySelectorAll("[data-menu-panel]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        const target = btn.dataset.menuPanel;
        document.querySelectorAll("[data-menu-panel]").forEach((b) => b.classList.toggle("is-active", b.dataset.menuPanel === target));
        ["settings", "login", "about"].forEach((id) => {
          const el = document.getElementById("panel-" + id);
          if (el) el.hidden = id !== target;
        });
      });
    });

    document.querySelectorAll("[data-theme-mode]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        themePref = btn.dataset.themeMode || "pastel";
        applyTheme();
      });
    });
    document.querySelectorAll("[data-vision-mode]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        visionMode = btn.dataset.visionMode || "standard";
        applyTheme();
      });
    });
    document.querySelectorAll("[data-immersion-mode]").forEach((btn) => {
      btn.addEventListener("click", (e) => {
        e.stopPropagation();
        isImmersive = btn.dataset.immersionMode === "immersive";
        shell.dataset.immersion = isImmersive ? "immersive" : "window";
        const exitBtn = document.getElementById("btn-exit-immersive");
        if (exitBtn) exitBtn.hidden = !isImmersive;
        document.querySelectorAll("[data-immersion-mode]").forEach((b) => b.classList.toggle("is-active", (b.dataset.immersionMode === "immersive") === isImmersive));
        applyTheme();
      });
    });
    const exitImmBtn = document.getElementById("btn-exit-immersive");
    if (exitImmBtn) {
      exitImmBtn.addEventListener("click", () => {
        isImmersive = false;
        shell.dataset.immersion = "window";
        exitImmBtn.hidden = true;
        applyTheme();
      });
    }

    /* Workspace Tab Switcher */
    document.querySelectorAll("[data-cb-tab]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const tab = btn.dataset.cbTab;
        document.querySelectorAll("[data-cb-tab]").forEach((b) => {
          const active = b.dataset.cbTab === tab;
          b.classList.toggle("is-active", active);
          b.setAttribute("aria-selected", String(active));
        });
        document.querySelectorAll("[data-cb-panel]").forEach((panel) => {
          panel.hidden = panel.dataset.cbPanel !== tab;
        });
      });
    });

    /* Live D1 API Helpers */
    async function apiFetch(path, opts) {
      const resp = await fetch(API_BASE + path, Object.assign({ credentials: "include" }, opts || {}));
      const data = await resp.json().catch(() => ({}));
      return { ok: resp.ok, status: resp.status, data };
    }

    function updatePinButton() {
      const pinBtn = document.getElementById("cb-pin-btn");
      if (!pinBtn) return;
      const pinned = savedJurIds.has(activeJurId);
      pinBtn.textContent = pinned ? "\u2605 Pinned City" : "\u2606 Pin to Account";
    }

    async function loadJurisdictions() {
      const sel = document.getElementById("cb-jur-select");
      const statusEl = document.getElementById("cb-db-status");
      const totalEl = document.getElementById("cb-total-jurs");
      const dirEl = document.getElementById("cb-directory-list");
      const queueEl = document.getElementById("cb-queue-list");
      try {
        const res = await apiFetch("/v1/jurisdictions");
        if (!res.ok || !Array.isArray(res.data.jurisdictions)) throw new Error("API unavailable");
        jurisdictions = res.data.jurisdictions;
        if (statusEl) statusEl.textContent = "Live D1 \u00B7 " + jurisdictions.length + " jurisdictions";
        if (totalEl) totalEl.textContent = jurisdictions.length + " jurisdictions";

        if (sel) {
          sel.innerHTML = jurisdictions
            .map(
              (j) =>
                '<option value="' +
                escapeHtml(j.id) +
                '"' +
                (j.id === activeJurId ? " selected" : "") +
                ">" +
                escapeHtml(j.name) +
                " (" +
                escapeHtml(j.tier) +
                ")</option>"
            )
            .join("");
        }

        if (dirEl) {
          dirEl.innerHTML = jurisdictions
            .map(
              (j) =>
                '<div class="program-row">' +
                '<div><div class="program-name">' +
                escapeHtml(j.name) +
                '</div><div class="program-sub">' +
                escapeHtml(j.tier) +
                " \u00B7 " +
                escapeHtml(j.state_code) +
                (j.rent_program ? " \u00B7 " + escapeHtml(j.rent_program) : "") +
                "</div></div>" +
                '<button type="button" class="btn btn-secondary btn-sm" data-open-jur="' +
                escapeHtml(j.id) +
                '">' +
                escapeHtml(j.coverage_status === "live" ? "Open Brief" : "Preview Beta") +
                "</button></div>"
            )
            .join("");
          dirEl.querySelectorAll("[data-open-jur]").forEach((b) => {
            b.addEventListener("click", () => {
              activeJurId = b.dataset.openJur;
              if (sel) sel.value = activeJurId;
              loadBrief(activeJurId);
              const briefTab = document.querySelector('[data-cb-tab="brief"]');
              if (briefTab) briefTab.click();
            });
          });
        }

        if (queueEl) {
          const q = res.data.coverageQueue || [];
          queueEl.innerHTML = q.length
            ? q
                .map(
                  (r) =>
                    '<div class="program-row"><div><div class="program-name">' +
                    escapeHtml(r.city_name) +
                    ", " +
                    escapeHtml(r.state_code) +
                    '</div><div class="program-sub mono">ZIP ' +
                    escapeHtml(r.zip) +
                    '</div></div><span class="status-chip mono">' +
                    escapeHtml(r.requests) +
                    " req</span></div>"
                )
                .join("")
            : '<p class="program-sub" style="margin:0;">No community coverage requests queued yet &mdash; be the first to request your county.</p>';
        }
      } catch (_) {
        if (statusEl) statusEl.textContent = "Offline fallback mode";
      }
    }

    async function loadBrief(jid) {
      activeJurId = jid;
      updatePinButton();
      const crumbEl = document.getElementById("cb-breadcrumb");
      const subEl = document.getElementById("cb-brief-subtitle");
      const pillEl = document.getElementById("cb-coverage-pill");
      const metricsEl = document.getElementById("cb-metrics-list");
      const propsEl = document.getElementById("cb-proposals-list");
      const eventsEl = document.getElementById("cb-events-list");
      const filingsEl = document.getElementById("cb-filings-list");

      try {
        const res = await apiFetch("/v1/jurisdictions/" + encodeURIComponent(jid) + "/brief");
        if (!res.ok) throw new Error("Brief load failed");
        const b = res.data;
        const j = b.jurisdiction;
        if (subEl) {
          subEl.textContent =
            j.name + " \u00B7 " + j.tier + (j.rent_program ? " \u00B7 " + j.rent_program : "");
        }
        if (pillEl) pillEl.textContent = j.coverage_status === "live" ? "Live Coverage" : "Beta Expansion";

        if (crumbEl && Array.isArray(b.breadcrumb)) {
          crumbEl.innerHTML = b.breadcrumb
            .map(
              (c, idx) =>
                (idx > 0 ? '<span aria-hidden="true">\u203A</span>' : "") +
                '<button type="button" data-crumb-jur="' +
                escapeHtml(c.id) +
                '" class="' +
                (idx === b.breadcrumb.length - 1 ? "is-current" : "") +
                '">' +
                escapeHtml(c.name) +
                "</button>"
            )
            .join("");
          crumbEl.querySelectorAll("[data-crumb-jur]").forEach((btn) => {
            btn.addEventListener("click", () => {
              const sel = document.getElementById("cb-jur-select");
              if (sel) sel.value = btn.dataset.crumbJur;
              loadBrief(btn.dataset.crumbJur);
            });
          });
        }

        if (metricsEl) {
          const rows = b.metrics || [];
          metricsEl.innerHTML = rows.length
            ? rows
                .slice(0, 8)
                .map(
                  (m) =>
                    '<div class="program-row">' +
                    '<div><div class="program-name">' +
                    escapeHtml(m.category) +
                    '</div><div class="program-sub">' +
                    escapeHtml(m.entity_name) +
                    " \u00B7 FY " +
                    escapeHtml(m.fiscal_year) +
                    " \u00B7 " +
                    escapeHtml(m.type) +
                    '</div></div><span class="metric-val">$' +
                    Number(m.amount).toLocaleString(undefined, { maximumFractionDigits: 1 }) +
                    "M</span></div>"
                )
                .join("")
            : '<p class="program-sub" style="margin:0;">Direct fiscal line-item pack pending ingestion for ' +
              escapeHtml(j.name) +
              (j.budget_url
                ? '. <a href="' + escapeHtml(j.budget_url) + '" target="_blank" rel="noopener">Open official budget portal &rarr;</a>'
                : ".") +
              "</p>";
        }

        if (propsEl) {
          const rows = b.proposals || [];
          propsEl.innerHTML = rows.length
            ? rows
                .map(
                  (p) =>
                    '<div class="program-row">' +
                    '<div><div class="program-name">' +
                    escapeHtml(p.title) +
                    '</div><div class="program-sub">' +
                    escapeHtml(p.description) +
                    '</div></div><span class="status-chip">' +
                    escapeHtml(p.status) +
                    "</span></div>"
                )
                .join("")
            : '<p class="program-sub" style="margin:0;">No active policy items queued for this jurisdiction yet.</p>';
        }

        if (eventsEl) {
          const rows = b.events || [];
          eventsEl.innerHTML = rows.length
            ? rows
                .slice(0, 4)
                .map(
                  (ev) =>
                    '<div class="program-row">' +
                    '<div><div class="program-name">' +
                    escapeHtml(ev.title || ev.body_name) +
                    '</div><div class="program-sub">' +
                    escapeHtml(ev.body_name || "Public Hearing") +
                    " \u00B7 " +
                    escapeHtml(String(ev.starts_at || "").slice(0, 10)) +
                    (ev.comment_deadline ? " \u00B7 Comment cutoff " + escapeHtml(ev.comment_deadline) : "") +
                    "</div></div>" +
                    (ev.agenda_url
                      ? '<a class="btn btn-secondary btn-sm" href="' + escapeHtml(ev.agenda_url) + '" target="_blank" rel="noopener">Agenda</a>'
                      : "") +
                    "</div>"
                )
                .join("")
            : '<p class="program-sub" style="margin:0;">Check official clerk calendar: ' +
              (j.clerk_url
                ? '<a href="' + escapeHtml(j.clerk_url) + '" target="_blank" rel="noopener">' + escapeHtml(j.name) + " Clerk &rarr;</a>"
                : "Not published yet.") +
              "</p>";
        }

        if (filingsEl) {
          const filings = b.filings || [];
          const links = [];
          if (j.clerk_url) links.push('<a href="' + escapeHtml(j.clerk_url) + '" target="_blank" rel="noopener">Official City/County Clerk &rarr;</a>');
          if (j.budget_url) links.push('<a href="' + escapeHtml(j.budget_url) + '" target="_blank" rel="noopener">Official Budget Portal &rarr;</a>');
          filings.forEach((f) => {
            links.push(
              '<div class="menu-info-row"><span class="menu-info-key">' +
                escapeHtml(f.title) +
                '</span><a class="menu-info-val" href="' +
                escapeHtml(f.official_url) +
                '" target="_blank" rel="noopener">Official Site</a></div>'
            );
          });
          filingsEl.innerHTML =
            '<p class="setting-label" style="margin:0 0 6px;">Verified Official Portals</p>' +
            (links.length ? links.join(" ") : '<p class="program-sub" style="margin:0;">Official links coming soon.</p>');
        }
      } catch (_) {
        if (metricsEl) {
          metricsEl.innerHTML = '<p class="program-sub" style="margin:0;">Unable to load live D1 brief right now. Use the browser-local Assistance Screener anytime.</p>';
        }
      }
    }

    function renderWorkspaceAuthState(saved, notes) {
      const hint = document.getElementById("cb-notes-auth-hint");
      const savedEl = document.getElementById("cb-saved-jurs");
      const notesEl = document.getElementById("cb-notes-list");
      updatePinButton();
      if (hint) {
        hint.textContent = currentAuthState.authenticated && currentAuthState.user
          ? "Signed in as " + (currentAuthState.user.displayName || currentAuthState.user.email)
          : "Sign in via LikuLabs \u25BE to sync pinned cities and personal civic notes";
      }
      if (savedEl) {
        savedEl.innerHTML = saved.length
          ? saved
              .map(
                (s) =>
                  '<button type="button" class="hotspot-chip is-active" data-jump-jur="' +
                  escapeHtml(s.jurisdiction_id) +
                  '">\u2605 ' +
                  escapeHtml(s.name) +
                  "</button>"
              )
              .join("")
          : '<span class="program-sub">No pinned cities yet.</span>';
        savedEl.querySelectorAll("[data-jump-jur]").forEach((b) => {
          b.addEventListener("click", () => {
            const sel = document.getElementById("cb-jur-select");
            if (sel) sel.value = b.dataset.jumpJur;
            loadBrief(b.dataset.jumpJur);
            const briefTab = document.querySelector('[data-cb-tab="brief"]');
            if (briefTab) briefTab.click();
          });
        });
      }
      if (notesEl) {
        notesEl.innerHTML = notes.length
          ? notes
              .map(
                (n) =>
                  '<div class="program-row">' +
                  '<div><div class="program-name">' +
                  escapeHtml(n.title) +
                  '</div><div class="program-sub">' +
                  escapeHtml(n.jurisdiction_name) +
                  " \u00B7 " +
                  escapeHtml(n.category) +
                  (n.street_hint ? " \u00B7 " + escapeHtml(n.street_hint) : "") +
                  "</div><div class=\"program-sub\" style=\"margin-top:3px;\">" +
                  escapeHtml(n.description) +
                  "</div></div>" +
                  '<button type="button" class="btn btn-secondary btn-sm" data-del-note="' +
                  escapeHtml(n.id) +
                  '">Delete</button></div>'
              )
              .join("")
          : '<p class="program-sub" style="margin:0;">' +
            (currentAuthState.authenticated
              ? "No personal civic notes saved yet."
              : "Sign in to save personal civic notes across devices.") +
            "</p>";
        notesEl.querySelectorAll("[data-del-note]").forEach((b) => {
          b.addEventListener("click", async () => {
            await apiFetch("/v1/me/incidents/" + encodeURIComponent(b.dataset.delNote), { method: "DELETE" });
            loadUserWorkspace();
          });
        });
      }
    }

    async function loadUserWorkspace() {
      const res = await apiFetch("/v1/me/workspace");
      if (!res.ok) {
        savedJurIds = new Set();
        renderWorkspaceAuthState([], []);
        return;
      }
      const saved = res.data.savedJurisdictions || [];
      savedJurIds = new Set(saved.map((s) => s.jurisdiction_id));
      renderWorkspaceAuthState(saved, res.data.incidentNotes || []);
    }

    /* Jurisdiction dropdown & Pin button */
    const jurSel = document.getElementById("cb-jur-select");
    if (jurSel) {
      jurSel.addEventListener("change", () => loadBrief(jurSel.value));
    }
    const pinBtn = document.getElementById("cb-pin-btn");
    if (pinBtn) {
      pinBtn.addEventListener("click", async () => {
        if (!currentAuthState.authenticated) {
          if (menuBtn) menuBtn.click();
          const loginTab = document.querySelector('[data-menu-panel="login"]');
          if (loginTab) loginTab.click();
          return;
        }
        const pinned = savedJurIds.has(activeJurId);
        await apiFetch("/v1/me/saved-jurisdictions/" + encodeURIComponent(activeJurId), {
          method: pinned ? "DELETE" : "PUT",
        });
        loadUserWorkspace();
      });
    }

    /* Incident Note submission */
    const noteForm = document.getElementById("cb-note-form");
    if (noteForm) {
      noteForm.addEventListener("submit", async (e) => {
        e.preventDefault();
        const fb = document.getElementById("cb-note-feedback");
        if (!currentAuthState.authenticated) {
          if (fb) fb.textContent = "Please sign in via LikuLabs \u25BE -> Login to save notes.";
          return;
        }
        const payload = {
          jurisdictionId: activeJurId,
          category: document.getElementById("cb-note-category").value,
          streetHint: document.getElementById("cb-note-street").value,
          title: document.getElementById("cb-note-title").value,
          description: document.getElementById("cb-note-desc").value,
        };
        const res = await apiFetch("/v1/me/incidents", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        if (res.ok) {
          noteForm.reset();
          if (fb) fb.textContent = res.data.disclaimer || "Note saved to CivicBrief D1.";
          loadUserWorkspace();
        } else if (fb) {
          fb.textContent = res.data.error || "Could not save note.";
        }
      });
    }

    /* National Rollout coverage request form */
    const covForm = document.getElementById("cb-coverage-form");
    if (covForm) {
      covForm.addEventListener("submit", async (e) => {
        e.preventDefault();
        const fb = document.getElementById("cb-req-feedback");
        const payload = {
          zip: document.getElementById("cb-req-zip").value,
          stateCode: document.getElementById("cb-req-state").value,
          cityName: document.getElementById("cb-req-city").value,
        };
        const res = await apiFetch("/v1/coverage-requests", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        if (res.ok) {
          covForm.reset();
          if (fb) fb.textContent = "Added " + res.data.cityName + ", " + res.data.stateCode + " (" + res.data.zip + ") to the national rollout queue.";
          loadJurisdictions();
        } else if (fb) {
          fb.textContent = res.data.error || "Check ZIP and 2-letter state code.";
        }
      });
    }

    /* Anonymous Screener wired to live D1 ZIP resolution + local fallback */
    const zipEl = document.getElementById("cb-zip");
    const citySel = document.getElementById("cb-city-select");
    const hhEl = document.getElementById("cb-household");
    const incEl = document.getElementById("cb-income");

    async function renderScreener(lookupRemote) {
      const zipVal = zipEl ? zipEl.value.trim() : "94022";
      if (lookupRemote && /^\d{5}$/.test(zipVal)) {
        try {
          const r = await apiFetch("/v1/zip/" + encodeURIComponent(zipVal));
          lastRemoteZip = r.ok ? r.data : null;
        } catch (_) {
          lastRemoteZip = null;
        }
      } else if (!/^\d{5}$/.test(zipVal)) {
        lastRemoteZip = null;
      }

      const out = evaluateBenefitScreen(zipVal, hhEl ? hhEl.value : 3, incEl ? incEl.value : 3400, lastRemoteZip);
      const jurLbl = document.getElementById("cb-jurisdiction-label");
      const fplEl = document.getElementById("cb-fpl-badge");
      const bodyEl = document.getElementById("cb-passport-body");
      const rentEl = document.getElementById("cb-rent-box");

      if (jurLbl) jurLbl.textContent = out.title;
      if (fplEl) fplEl.textContent = out.fplPercent !== null ? "~" + out.fplPercent + "% FPL" : "Unresolved";
      if (bodyEl) {
        if (!out.resolved) {
          bodyEl.innerHTML = '<p class="program-name">' + escapeHtml(out.title) + '</p><p class="program-sub">' + escapeHtml(out.detail) + "</p>";
        } else {
          bodyEl.innerHTML =
            '<p class="program-sub" style="margin:0;">' +
            escapeHtml(out.detail) +
            "</p>" +
            out.programs
              .map(
                (p) =>
                  '<div class="program-row"><div><div class="program-name">' +
                  escapeHtml(p.name) +
                  '</div><div class="program-sub">' +
                  escapeHtml(p.note) +
                  '</div></div><span class="status-chip">' +
                  escapeHtml(p.tag) +
                  "</span></div>"
              )
              .join("");
        }
      }
      if (rentEl) {
        rentEl.innerHTML =
          '<p class="setting-label" style="margin:0 0 4px;">Applicable Rent &amp; Tenant Framework</p><p class="program-sub" style="margin:0;">' +
          escapeHtml(out.rentRule) +
          "</p>";
      }
    }

    if (zipEl) zipEl.addEventListener("input", () => renderScreener(true));
    if (hhEl) hhEl.addEventListener("input", () => renderScreener(false));
    if (incEl) incEl.addEventListener("input", () => renderScreener(false));
    if (citySel) {
      citySel.addEventListener("change", () => {
        if (zipEl) zipEl.value = citySel.value;
        renderScreener(true);
      });
    }

    /* Reference Gallery + Lightbox (tucked neatly inside National Rollout disclosure) */
    function renderGallery() {
      const tabsEl = document.getElementById("civic-gallery-tabs");
      const stageEl = document.getElementById("civic-gallery-stage");
      const inspEl = document.getElementById("civic-gallery-inspector");
      if (!tabsEl || !stageEl || !inspEl) return;
      const scr = SCREENS[activeScreen];
      const hsIdx = Math.min(activeHotspot, scr.hotspots.length - 1);
      const hs = scr.hotspots[hsIdx];
      tabsEl.innerHTML = SCREENS.map(
        (s, idx) => '<button type="button" data-screen-idx="' + idx + '" class="gallery-tab-btn' + (idx === activeScreen ? " is-active" : "") + '">' + s.shortLabel + "</button>"
      ).join("");
      stageEl.innerHTML =
        '<div class="gallery-stage-inner"><img src="' + scr.src + '" alt="' + scr.alt + '" loading="lazy" />' +
        scr.hotspots.map((pin, idx) => '<button type="button" data-hs-idx="' + idx + '" class="hotspot-pin' + (idx === hsIdx ? " is-active" : "") + '" style="left:' + pin.x + "%; top:" + pin.y + '%;" aria-label="Inspect ' + pin.label + '">' + (idx + 1) + "</button>").join("") +
        "</div>";
      inspEl.innerHTML =
        '<div><div class="hotspot-chips">' +
        scr.hotspots.map((pin, idx) => '<button type="button" data-hs-idx="' + idx + '" class="hotspot-chip' + (idx === hsIdx ? " is-active" : "") + '">' + (idx + 1) + " \u00B7 " + pin.label + "</button>").join("") +
        '</div><h3 class="detail-card-title">' + hs.label + '</h3><p class="detail-card-copy" style="margin-top:4px;">' + hs.detail + '</p></div><span class="app-pill">' + scr.shortLabel + " \u00B7 " + (activeScreen + 1) + "/4</span>";
      tabsEl.querySelectorAll("[data-screen-idx]").forEach((b) => b.addEventListener("click", () => { activeScreen = Number(b.dataset.screenIdx); activeHotspot = 0; renderGallery(); }));
      stageEl.querySelectorAll("[data-hs-idx]").forEach((b) => b.addEventListener("click", () => { activeHotspot = Number(b.dataset.hsIdx); renderGallery(); }));
      inspEl.querySelectorAll("[data-hs-idx]").forEach((b) => b.addEventListener("click", () => { activeHotspot = Number(b.dataset.hsIdx); renderGallery(); }));
    }

    const lb = document.getElementById("interface-lightbox");
    function openLightbox(idx) {
      activeScreen = ((idx % SCREENS.length) + SCREENS.length) % SCREENS.length;
      const scr = SCREENS[activeScreen];
      document.getElementById("lightbox-kicker").textContent = scr.shortLabel + " \u00B7 " + (activeScreen + 1) + " / 4";
      document.getElementById("lightbox-title").textContent = scr.title;
      const img = document.getElementById("lightbox-img");
      img.src = scr.src;
      img.alt = scr.alt;
      document.getElementById("lightbox-caption").textContent = scr.caption;
      if (lb) lb.hidden = false;
    }
    const expBtn = document.getElementById("civic-expand-btn");
    if (expBtn) expBtn.addEventListener("click", () => openLightbox(activeScreen));
    const lbPrev = document.getElementById("lightbox-prev");
    const lbNext = document.getElementById("lightbox-next");
    const lbClose = document.getElementById("lightbox-close");
    if (lbPrev) lbPrev.addEventListener("click", () => openLightbox(activeScreen - 1));
    if (lbNext) lbNext.addEventListener("click", () => openLightbox(activeScreen + 1));
    if (lbClose) lbClose.addEventListener("click", () => { if (lb) lb.hidden = true; });
    document.addEventListener("keydown", (e) => { if (e.key === "Escape" && lb && !lb.hidden) lb.hidden = true; });

    applyTheme();
    renderGallery();
    renderScreener(true);
    loadJurisdictions().then(() => loadBrief(activeJurId));
  }

  if (typeof document !== "undefined") {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", boot);
    } else {
      boot();
    }
  }
})();
