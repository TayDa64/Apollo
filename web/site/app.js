/* ==========================================================================
   Apollo by LikuLabs — Commercial Launch Website Controller
   Pure browser ES/DOM script — zero frameworks, zero trackers.
   ========================================================================== */
(function () {
  "use strict";

  // Cleanly configurable runtime configuration.
  // Override via window.APOLLO_CONFIG before app.js loads if pointing to a
  // staging or legacy Workers endpoint.
  const DEFAULT_API_BASE = "https://api.likulabs.com";

  const DEFAULT_CONFIG = {
    apiBaseUrl: DEFAULT_API_BASE,
    customApiBaseUrl: "https://api.likulabs.com",
    downloadsBaseUrl: "https://api.likulabs.com",
    coreInstallerPath: "/v1/downloads/core",
    coreInstallerFilename: "ApolloSetup-v1.0.1.exe",
    coreDownloadUrl: DEFAULT_API_BASE + "/v1/downloads/core",
    manifestUrl: DEFAULT_API_BASE + "/v1/manifest",
    fallbackManifestUrl: "./manifest.json",
    supportEmail: "support@likulabs.com",
    plans: {
      apollo_pro_monthly: {
        lookupKey: "apollo_pro_monthly",
        stripePriceId: "price_1UpESiRi1Ut8a9igTmhvv52C",
        amount: "$9",
        interval: "/month",
        billingNote: "Billed monthly via Stripe. Cancel anytime."
      },
      apollo_pro_annual: {
        lookupKey: "apollo_pro_annual",
        stripePriceId: "price_1UpETHRi1Ut8a9igHKKd4a7x",
        amount: "$79",
        interval: "/year",
        billingNote: "Save 27% vs monthly ($6.58/mo effective). Cancel anytime."
      },
      apollo_founder_lifetime: {
        lookupKey: "apollo_founder_lifetime",
        stripePriceId: "price_1UpETVRi1Ut8a9igxjkITnhX",
        amount: "$99",
        interval: "one-time",
        billingNote: "Limited Holiday Offer. Permanent v1 Pro Desktop license."
      }
    }
  };

  const userConfig =
    typeof window !== "undefined" && window.APOLLO_CONFIG && typeof window.APOLLO_CONFIG === "object"
      ? window.APOLLO_CONFIG
      : {};

  const resolvedApiBase = String(
    (userConfig && userConfig.apiBaseUrl) || DEFAULT_CONFIG.apiBaseUrl
  ).replace(/\/+$/, "");

  const config = Object.assign({}, DEFAULT_CONFIG, userConfig, {
    apiBaseUrl: resolvedApiBase,
    coreDownloadUrl:
      (userConfig && userConfig.coreDownloadUrl) || resolvedApiBase + "/v1/downloads/core",
    manifestUrl:
      (userConfig && userConfig.manifestUrl) || resolvedApiBase + "/v1/manifest",
    fallbackManifestUrl:
      (userConfig && userConfig.fallbackManifestUrl) || DEFAULT_CONFIG.fallbackManifestUrl,
    plans: Object.assign({}, DEFAULT_CONFIG.plans, userConfig.plans || {})
  });

  if (typeof window !== "undefined") {
    window.APOLLO_CONFIG = config;
  }

  function apiUrl(path) {
    const base = String(config.apiBaseUrl || "").replace(/\/+$/, "");
    const suffix = String(path || "").startsWith("/") ? path : "/" + path;
    return base + suffix;
  }

  function coreDownloadUrl(manifestCoreUrl) {
    if (manifestCoreUrl && /^https:\/\//i.test(manifestCoreUrl)) {
      return manifestCoreUrl;
    }
    if (config.coreDownloadUrl && /^https:\/\//i.test(config.coreDownloadUrl)) {
      return config.coreDownloadUrl;
    }
    return apiUrl("/v1/downloads/core");
  }

  function formatByteSize(bytes, fallbackLabel) {
    const num = typeof bytes === "number" ? bytes : Number(bytes);
    if (!Number.isFinite(num) || num <= 0) {
      return fallbackLabel || "";
    }
    const GB = 1024 * 1024 * 1024;
    const MB = 1024 * 1024;
    const KB = 1024;
    if (num >= GB) {
      return (num / GB).toFixed(1) + " GB";
    }
    if (num >= MB) {
      const mb = num / MB;
      return (mb >= 100 ? Math.round(mb) : mb.toFixed(1)) + " MB";
    }
    if (num >= KB) {
      return Math.round(num / KB) + " KB";
    }
    return Math.round(num) + " B";
  }

  function formatSha256Display(rawHash) {
    const clean = typeof rawHash === "string" ? rawHash.trim() : "";
    if (/^[a-f0-9]{64}$/i.test(clean)) {
      const lower = clean.toLowerCase();
      const shortHex = lower.slice(0, 12) + "..." + lower.slice(-8);
      return {
        isVerified: true,
        full: lower,
        shortHex: shortHex,
        preview: "SHA-256: " + shortHex
      };
    }
    return {
      isVerified: false,
      full: "Pending release build (auto-populated from /v1/manifest)",
      shortHex: "",
      preview: "SHA-256 pending release build"
    };
  }

  function normalizeManifest(raw) {
    const src = raw && typeof raw === "object" ? raw : {};
    const bundles = src.bundles && typeof src.bundles === "object" ? src.bundles : {};
    const coreObj = (src.core && typeof src.core === "object" ? src.core : null) || bundles.core || {};
    const modelObj =
      (src.model_pack && typeof src.model_pack === "object" ? src.model_pack : null) ||
      bundles.offline_models ||
      {};

    const version = String(
      src.latest_version || src.version || coreObj.version || "1.0.1"
    ).replace(/^v/i, "");

    const coreBytes =
      Number(coreObj.size_bytes) > 0
        ? Number(coreObj.size_bytes)
        : Number(src.size_bytes) > 0
          ? Number(src.size_bytes)
          : 0;
    const coreEstimatedMb =
      Number(coreObj.estimated_size_mb) > 0 ? Number(coreObj.estimated_size_mb) : 350;
    const coreInstalledMb =
      Number(coreObj.installed_size_mb) > 0 ? Number(coreObj.installed_size_mb) : 950;
    const coreFallbackDisplay =
      coreObj.size_display || "~" + coreEstimatedMb + " MB";
    const coreInstalledDisplay =
      coreObj.installed_size_display || "~" + coreInstalledMb + " MB";
    const coreSha = formatSha256Display(coreObj.sha256 || src.sha256 || "");

    const modelBytes = Number(modelObj.size_bytes) > 0 ? Number(modelObj.size_bytes) : 0;
    const modelEstimatedGb =
      Number(modelObj.estimated_size_gb) > 0 ? Number(modelObj.estimated_size_gb) : 12.7;
    const modelFallbackDisplay =
      modelObj.size_display || "~" + modelEstimatedGb + " GB";
    const modelSha = formatSha256Display(modelObj.sha256 || "");

    return {
      version: version,
      core: {
        filename: coreObj.filename || config.coreInstallerFilename || "ApolloSetup-v1.0.1.exe",
        downloadUrl: coreDownloadUrl(coreObj.download_url || coreObj.url || src.download_url || null),
        sizeBytes: coreBytes,
        estimatedSizeMb: coreEstimatedMb,
        installedSizeMb: coreInstalledMb,
        sizeDisplay: formatByteSize(coreBytes, coreFallbackDisplay),
        installedSizeDisplay: coreInstalledDisplay,
        sha256: coreSha.isVerified ? coreSha.full : "",
        sha256Display: coreSha
      },
      modelPack: {
        filename: modelObj.filename || "Apollo-Offline-Models-v1.0.0.zip",
        downloadUrl:
          (modelObj.download_url && /^https:\/\//i.test(modelObj.download_url)
            ? modelObj.download_url
            : apiUrl("/v1/downloads/model-pack")),
        sizeBytes: modelBytes,
        estimatedSizeGb: modelEstimatedGb,
        sizeDisplay: formatByteSize(modelBytes, modelFallbackDisplay),
        sha256: modelSha.isVerified ? modelSha.full : "",
        sha256Display: modelSha
      }
    };
  }

  if (typeof window !== "undefined") {
    window.APOLLO_MANIFEST_HELPERS = {
      coreDownloadUrl: coreDownloadUrl,
      formatByteSize: formatByteSize,
      formatSha256Display: formatSha256Display,
      normalizeManifest: normalizeManifest
    };
  }

  function isSafeRedirectUrl(rawUrl) {
    try {
      const parsed = new URL(String(rawUrl));
      return parsed.protocol === "https:";
    } catch (_err) {
      return false;
    }
  }

  async function copyText(text) {
    if (navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
      await navigator.clipboard.writeText(text);
      return true;
    }
    const ta = document.createElement("textarea");
    ta.value = text;
    ta.setAttribute("readonly", "");
    ta.style.position = "fixed";
    ta.style.opacity = "0";
    document.body.appendChild(ta);
    ta.select();
    let ok = false;
    try {
      ok = document.execCommand("copy");
    } finally {
      document.body.removeChild(ta);
    }
    return ok;
  }

  function setFeedback(el, message, variant) {
    if (!el) return;
    el.textContent = message;
    el.classList.remove("feedback-ok", "feedback-err", "feedback-info");
    if (variant === "ok") el.classList.add("feedback-ok");
    if (variant === "err") el.classList.add("feedback-err");
    if (variant === "info") el.classList.add("feedback-info");
  }

  function formatBillingType(raw) {
    const norm = String(raw || "").toLowerCase();
    if (norm === "monthly") return "Apollo Pro (Monthly)";
    if (norm === "annual") return "Apollo Pro (Annual)";
    if (norm === "lifetime_v1" || norm === "lifetime") return "Founder's Holiday Pro Lifetime (v1)";
    return raw ? String(raw) : "Apollo Pro";
  }

  /* ------------------------------------------------------------------------
     1. Mobile Navigation Drawer
     ------------------------------------------------------------------------ */
  function initMobileNav() {
    const toggle = document.querySelector("[data-nav-toggle]");
    const links = document.querySelector("[data-nav-links]");
    if (!toggle || !links) return;

    function closeMenu() {
      links.classList.remove("is-open");
      toggle.setAttribute("aria-expanded", "false");
    }

    toggle.addEventListener("click", function () {
      const nextOpen = !links.classList.contains("is-open");
      links.classList.toggle("is-open", nextOpen);
      toggle.setAttribute("aria-expanded", String(nextOpen));
    });

    links.querySelectorAll("a").forEach(function (anchor) {
      anchor.addEventListener("click", closeMenu);
    });

    document.addEventListener("keydown", function (ev) {
      if (ev.key === "Escape") closeMenu();
    });
  }

  /* ------------------------------------------------------------------------
     2. Monthly / Annual Billing Toggle (#pricing)
     ------------------------------------------------------------------------ */
  function initBillingToggle() {
    const buttons = document.querySelectorAll("[data-billing-cycle]");
    const proAmountEl = document.querySelector("[data-pro-amount]");
    const proIntervalEl = document.querySelector("[data-pro-interval]");
    const proNoteEl = document.querySelector("[data-pro-note]");
    const proCheckoutBtn = document.querySelector("[data-pro-checkout-btn]");
    if (!buttons.length || !proCheckoutBtn) return;

    function selectCycle(cycle) {
      const planKey = cycle === "monthly" ? "apollo_pro_monthly" : "apollo_pro_annual";
      const plan = config.plans[planKey];
      if (!plan) return;

      buttons.forEach(function (btn) {
        const active = btn.getAttribute("data-billing-cycle") === cycle;
        btn.setAttribute("aria-pressed", String(active));
      });

      if (proAmountEl) proAmountEl.textContent = plan.amount;
      if (proIntervalEl) proIntervalEl.textContent = plan.interval;
      if (proNoteEl) proNoteEl.textContent = plan.billingNote;
      proCheckoutBtn.setAttribute("data-checkout-plan", plan.lookupKey);
      proCheckoutBtn.textContent =
        cycle === "monthly" ? "Get Apollo Pro ($9/mo)" : "Get Apollo Pro ($79/yr)";
    }

    buttons.forEach(function (btn) {
      btn.addEventListener("click", function () {
        selectCycle(btn.getAttribute("data-billing-cycle") || "annual");
      });
    });

    // Default to annual (best value), while both $9 and $79 remain visible in the toggle
    selectCycle("annual");
  }

  /* ------------------------------------------------------------------------
     3. Stripe Checkout Session Launcher (POST /v1/checkout/session)
     ------------------------------------------------------------------------ */
  function initCheckoutButtons() {
    const checkoutBtns = document.querySelectorAll("[data-checkout-plan]");
    if (!checkoutBtns.length) return;

    checkoutBtns.forEach(function (btn) {
      btn.addEventListener("click", async function () {
        const plan = btn.getAttribute("data-checkout-plan");
        if (!plan) return;

        const feedbackSelector = btn.getAttribute("data-feedback-target");
        const feedbackEl = feedbackSelector ? document.querySelector(feedbackSelector) : null;
        const originalText = btn.textContent;

        btn.disabled = true;
        btn.textContent = "Opening Stripe Checkout...";
        setFeedback(feedbackEl, "Creating secure Stripe Checkout session...", "info");

        try {
          const res = await fetch(apiUrl("/v1/checkout/session"), {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              Accept: "application/json"
            },
            body: JSON.stringify({ plan: plan })
          });

          const data = await res.json().catch(function () {
            return {};
          });

          if (!res.ok) {
            throw new Error(data.message || data.error || "Checkout service returned status " + res.status);
          }

          const checkoutUrl = data.url || data.checkout_url;
          if (!isSafeRedirectUrl(checkoutUrl)) {
            throw new Error("Invalid checkout redirect URL returned by licensing API.");
          }

          window.location.assign(checkoutUrl);
        } catch (err) {
          btn.disabled = false;
          btn.textContent = originalText;
          const detail = err && err.message ? err.message : "Network error";
          setFeedback(
            feedbackEl,
            "Unable to start checkout right now (" + detail + "). Please retry or email " + config.supportEmail + ".",
            "err"
          );
        }
      });
    });
  }

  /* ------------------------------------------------------------------------
     4. Waitlist Forms (POST /v1/waitlist for studio & developer tiers)
     ------------------------------------------------------------------------ */
  function initWaitlistForms() {
    const forms = document.querySelectorAll("[data-waitlist-form]");
    if (!forms.length) return;

    forms.forEach(function (form) {
      form.addEventListener("submit", async function (ev) {
        ev.preventDefault();
        const tier = form.getAttribute("data-waitlist-tier") || "studio";
        const emailInput = form.querySelector('input[type="email"]');
        const submitBtn = form.querySelector('button[type="submit"]');
        const feedbackEl = form.querySelector("[data-waitlist-feedback]");

        const email = emailInput ? emailInput.value.trim() : "";
        if (!email || !/^[^\s@]+@[^\s@]+\.[^\s@]+$/.test(email)) {
          setFeedback(feedbackEl, "Please enter a valid email address.", "err");
          if (emailInput) emailInput.focus();
          return;
        }

        const originalLabel = submitBtn ? submitBtn.textContent : "Join Waitlist";
        if (submitBtn) {
          submitBtn.disabled = true;
          submitBtn.textContent = "Joining...";
        }
        setFeedback(feedbackEl, "Submitting waitlist request...", "info");

        try {
          const res = await fetch(apiUrl("/v1/waitlist"), {
            method: "POST",
            headers: {
              "Content-Type": "application/json",
              Accept: "application/json"
            },
            body: JSON.stringify({ email: email, tier: tier })
          });

          const data = await res.json().catch(function () {
            return {};
          });

          if (!res.ok) {
            throw new Error(data.message || data.error || "Waitlist request failed (" + res.status + ")");
          }

          if (emailInput) emailInput.value = "";
          setFeedback(
            feedbackEl,
            data.message || "You're on the Apollo " + tier + " early-access list. We'll email you when slots open.",
            "ok"
          );
        } catch (err) {
          const detail = err && err.message ? err.message : "Network error";
          setFeedback(
            feedbackEl,
            "Could not save waitlist signup (" + detail + "). Email " + config.supportEmail + " to reserve a spot.",
            "err"
          );
        } finally {
          if (submitBtn) {
            submitBtn.disabled = false;
            submitBtn.textContent = originalLabel;
          }
        }
      });
    });
  }

  /* ------------------------------------------------------------------------
     5. Release Manifest Hydration & Copy Helpers
        Fetches ${apiBaseUrl}/v1/manifest with graceful fallback to ./manifest.json
     ------------------------------------------------------------------------ */
  async function fetchManifestWithFallback() {
    const candidates = [config.manifestUrl];
    if (config.fallbackManifestUrl && config.fallbackManifestUrl !== config.manifestUrl) {
      candidates.push(config.fallbackManifestUrl);
    }

    for (let i = 0; i < candidates.length; i++) {
      const url = candidates[i];
      if (!url) continue;
      try {
        const res = await fetch(url, { headers: { Accept: "application/json" } });
        if (!res.ok) continue;
        const manifest = await res.json();
        if (manifest && typeof manifest === "object") {
          return {
            manifest: manifest,
            sourceUrl: url,
            isFallback: i > 0
          };
        }
      } catch (_err) {
        // Fall through to next manifest candidate
      }
    }
    return null;
  }

  async function initReleaseManifest() {
    const coreLinks = document.querySelectorAll("[data-core-download]");
    const versionEls = document.querySelectorAll("[data-release-version]");
    const coreHashEls = document.querySelectorAll("[data-core-sha256]");
    const coreHashPreviewEls = document.querySelectorAll("[data-core-sha256-preview]");
    const coreFilenameEls = document.querySelectorAll("[data-core-filename]");
    const coreSizeEls = document.querySelectorAll("[data-core-size]");
    const coreInstalledSizeEls = document.querySelectorAll("[data-core-installed-size]");
    const hashCmdEls = document.querySelectorAll("[data-hash-cmd]");
    const modelFilenameEls = document.querySelectorAll("[data-model-pack-filename]");
    const modelSizeEls = document.querySelectorAll("[data-model-pack-size]");
    const modelHashEls = document.querySelectorAll("[data-model-pack-sha256]");
    const modelHashPreviewEls = document.querySelectorAll("[data-model-pack-sha256-preview]");
    const manifestLinks = document.querySelectorAll("[data-manifest-link]");
    const manifestStatusEls = document.querySelectorAll("[data-manifest-status]");

    // Set default hrefs immediately so links work even if manifest fetch fails offline
    const defaultCoreUrl = coreDownloadUrl(null);
    coreLinks.forEach(function (link) {
      link.setAttribute("href", defaultCoreUrl);
    });

    const fetched = await fetchManifestWithFallback();
    if (!fetched) return;

    const normalized = normalizeManifest(fetched.manifest);

    versionEls.forEach(function (el) {
      el.textContent = "v" + normalized.version;
    });

    coreLinks.forEach(function (link) {
      link.setAttribute("href", normalized.core.downloadUrl);
    });

    coreFilenameEls.forEach(function (el) {
      el.textContent = normalized.core.filename;
    });

    coreSizeEls.forEach(function (el) {
      el.textContent = normalized.core.sizeDisplay;
    });

    coreInstalledSizeEls.forEach(function (el) {
      el.textContent = normalized.core.installedSizeDisplay;
    });

    coreHashEls.forEach(function (el) {
      el.textContent = normalized.core.sha256Display.full;
      el.setAttribute("data-sha256-state", normalized.core.sha256Display.isVerified ? "verified" : "pending");
    });

    coreHashPreviewEls.forEach(function (el) {
      el.textContent = normalized.core.sha256Display.preview;
      if (normalized.core.sha256Display.isVerified) {
        el.setAttribute("title", normalized.core.sha256Display.full);
      }
    });

    hashCmdEls.forEach(function (el) {
      el.textContent = "Get-FileHash .\\" + normalized.core.filename + " -Algorithm SHA256";
    });

    modelFilenameEls.forEach(function (el) {
      el.textContent = normalized.modelPack.filename;
    });

    modelSizeEls.forEach(function (el) {
      el.textContent = normalized.modelPack.sizeDisplay;
    });

    modelHashEls.forEach(function (el) {
      el.textContent = normalized.modelPack.sha256Display.full;
      el.setAttribute(
        "data-sha256-state",
        normalized.modelPack.sha256Display.isVerified ? "verified" : "pending"
      );
    });

    modelHashPreviewEls.forEach(function (el) {
      el.textContent = normalized.modelPack.sha256Display.preview;
      if (normalized.modelPack.sha256Display.isVerified) {
        el.setAttribute("title", normalized.modelPack.sha256Display.full);
      }
    });

    if (!fetched.isFallback && /^https:\/\//i.test(fetched.sourceUrl)) {
      manifestLinks.forEach(function (link) {
        link.setAttribute("href", fetched.sourceUrl);
      });
    }

    manifestStatusEls.forEach(function (el) {
      el.textContent = fetched.isFallback
        ? "Local manifest.json fallback"
        : "Live /v1/manifest synced";
    });
  }

  function initCopyButtons() {
    document.querySelectorAll("[data-copy-target]").forEach(function (btn) {
      btn.addEventListener("click", async function () {
        const targetSel = btn.getAttribute("data-copy-target");
        const target = targetSel ? document.querySelector(targetSel) : null;
        if (!target) return;

        const text = (target.textContent || "").trim();
        if (!text) return;

        const orig = btn.textContent;
        try {
          await copyText(text);
          btn.textContent = "Copied!";
          window.setTimeout(function () {
            btn.textContent = orig;
          }, 1800);
        } catch (_err) {
          btn.textContent = "Copy failed";
          window.setTimeout(function () {
            btn.textContent = orig;
          }, 1800);
        }
      });
    });
  }

  /* ------------------------------------------------------------------------
     6. Billing Portal Helper (used on success.html and support.html)
     ------------------------------------------------------------------------ */
  async function openBillingPortal(licenseKey, triggerBtn, feedbackEl) {
    const cleanKey = String(licenseKey || "").trim().toUpperCase();
    if (!cleanKey) {
      setFeedback(feedbackEl, "Enter a valid Apollo license key (e.g. APOLLO-PRO-XXXX-XXXX-XXXX).", "err");
      return;
    }

    const origText = triggerBtn ? triggerBtn.textContent : "Manage Billing";
    if (triggerBtn) {
      triggerBtn.disabled = true;
      triggerBtn.textContent = "Opening Billing Portal...";
    }
    setFeedback(feedbackEl, "Contacting Stripe Customer Portal...", "info");

    try {
      const res = await fetch(apiUrl("/v1/billing/portal"), {
        method: "POST",
        headers: {
          "Content-Type": "application/json",
          Accept: "application/json"
        },
        body: JSON.stringify({ license_key: cleanKey })
      });

      const data = await res.json().catch(function () {
        return {};
      });

      if (!res.ok) {
        throw new Error(data.message || data.error || "Billing portal unavailable (" + res.status + ")");
      }

      const portalUrl = data.url || data.portal_url;
      if (!isSafeRedirectUrl(portalUrl)) {
        throw new Error("Invalid billing portal URL returned.");
      }

      window.location.assign(portalUrl);
    } catch (err) {
      if (triggerBtn) {
        triggerBtn.disabled = false;
        triggerBtn.textContent = origText;
      }
      const detail = err && err.message ? err.message : "Network error";
      setFeedback(
        feedbackEl,
        "Could not open billing portal (" + detail + "). Contact " + config.supportEmail + " for billing assistance.",
        "err"
      );
    }
  }

  function initSupportPortalForm() {
    const form = document.querySelector("[data-portal-form]");
    if (!form) return;

    form.addEventListener("submit", function (ev) {
      ev.preventDefault();
      const input = form.querySelector("[data-portal-key-input]");
      const btn = form.querySelector('button[type="submit"]');
      const feedbackEl = form.querySelector("[data-portal-feedback]");
      openBillingPortal(input ? input.value : "", btn, feedbackEl);
    });
  }

  /* ------------------------------------------------------------------------
     7. Post-Stripe Checkout Portal (success.html)
     ------------------------------------------------------------------------ */
  function initSuccessPortal() {
    const root = document.querySelector("[data-success-portal]");
    if (!root) return;

    const statusBadge = root.querySelector("[data-checkout-status]");
    const keyValueEl = root.querySelector("[data-license-key]");
    const copyKeyBtn = root.querySelector("[data-copy-key-btn]");
    const planLabelEl = root.querySelector("[data-plan-label]");
    const devicesLabelEl = root.querySelector("[data-devices-label]");
    const graceLabelEl = root.querySelector("[data-grace-label]");
    const founderNoticeEl = root.querySelector("[data-founder-notice]");
    const modelPackBtn = root.querySelector("[data-model-pack-btn]");
    const modelPackCmdEl = root.querySelector("[data-model-pack-cmd]");
    const billingPortalBtn = root.querySelector("[data-billing-portal-btn]");
    const portalFeedbackEl = root.querySelector("[data-success-feedback]");
    const noSessionBanner = root.querySelector("[data-no-session-banner]");
    const mintedPanel = root.querySelector("[data-minted-panel]");

    let activeLicenseKey = "";

    const params = new URLSearchParams(window.location.search);
    const sessionId = (params.get("session_id") || "").trim();

    if (copyKeyBtn) {
      copyKeyBtn.addEventListener("click", async function () {
        if (!activeLicenseKey) return;
        const orig = copyKeyBtn.textContent;
        try {
          await copyText(activeLicenseKey);
          copyKeyBtn.textContent = "Copied Key!";
          window.setTimeout(function () {
            copyKeyBtn.textContent = orig;
          }, 2000);
        } catch (_err) {
          copyKeyBtn.textContent = "Copy failed";
          window.setTimeout(function () {
            copyKeyBtn.textContent = orig;
          }, 2000);
        }
      });
    }

    if (billingPortalBtn) {
      billingPortalBtn.addEventListener("click", function () {
        openBillingPortal(activeLicenseKey, billingPortalBtn, portalFeedbackEl);
      });
    }

    if (modelPackBtn) {
      modelPackBtn.addEventListener("click", async function () {
        if (!activeLicenseKey) {
          setFeedback(portalFeedbackEl, "Waiting for your minted license key before starting the Offline Model Pack download.", "err");
          return;
        }
        const orig = modelPackBtn.textContent;
        modelPackBtn.disabled = true;
        modelPackBtn.textContent = "Authorizing Model Pack...";
        setFeedback(portalFeedbackEl, "Validating license with LikuLabs download service...", "info");

        try {
          const endpoint = apiUrl("/v1/downloads/model-pack");
          const res = await fetch(endpoint + "?manifest=1", {
            method: "GET",
            headers: {
              "X-Apollo-License-Key": activeLicenseKey,
              Accept: "application/json"
            }
          });

          if (!res.ok) {
            const errBody = await res.json().catch(function () {
              return {};
            });
            throw new Error(errBody.message || errBody.error || "Download authorization returned " + res.status);
          }

          const contentType = res.headers.get("content-type") || "";
          if (contentType.includes("application/json")) {
            const data = await res.json();
            if (data.download_url && isSafeRedirectUrl(data.download_url)) {
              setFeedback(portalFeedbackEl, "Authorized. Starting Bundle 2 Offline AI Model Pack download...", "ok");
              window.location.assign(data.download_url);
            } else {
              setFeedback(
                portalFeedbackEl,
                "License verified against Bundle 2 manifest! Copy the resumable curl.exe command below (or use Apollo Desktop -> Settings) to download the ~12.7 GB pack.",
                "ok"
              );
            }
          } else {
            setFeedback(
              portalFeedbackEl,
              "Model Pack endpoint is live! For reliable ~12.7 GB resumable downloads, run the curl.exe command below or trigger download inside Apollo Desktop.",
              "ok"
            );
          }
        } catch (err) {
          const detail = err && err.message ? err.message : "Network error";
          setFeedback(
            portalFeedbackEl,
            "Model Pack endpoint note: " + detail + ". You can always download Bundle 2 directly inside Apollo Desktop after pasting your key, or email " + config.supportEmail + ".",
            "err"
          );
        } finally {
          modelPackBtn.disabled = false;
          modelPackBtn.textContent = orig;
        }
      });
    }

    if (!sessionId) {
      if (statusBadge) statusBadge.textContent = "Awaiting Checkout Session";
      if (noSessionBanner) noSessionBanner.hidden = false;
      if (mintedPanel) mintedPanel.hidden = true;
      return;
    }

    if (noSessionBanner) noSessionBanner.hidden = true;
    if (mintedPanel) mintedPanel.hidden = false;

    async function fetchCheckoutResult(attempt) {
      const maxAttempts = 6;
      try {
        const res = await fetch(
          apiUrl("/v1/checkout/result?session_id=" + encodeURIComponent(sessionId)),
          { headers: { Accept: "application/json" } }
        );

        const data = await res.json().catch(function () {
          return {};
        });

        // Stripe webhook can occasionally take 1-2s after redirect; retry cleanly on 202/404 pending
        if ((res.status === 202 || res.status === 404) && attempt < maxAttempts) {
          if (statusBadge) {
            statusBadge.textContent = "Finalizing Payment (" + attempt + "/" + maxAttempts + ")...";
          }
          window.setTimeout(function () {
            fetchCheckoutResult(attempt + 1);
          }, 1500);
          return;
        }

        if (!res.ok || !data.license_key) {
          throw new Error(data.message || data.error || "License record not found for this checkout session.");
        }

        activeLicenseKey = String(data.license_key).trim();
        if (statusBadge) statusBadge.textContent = "License Active";
        if (keyValueEl) keyValueEl.textContent = activeLicenseKey;
        if (copyKeyBtn) copyKeyBtn.disabled = false;
        if (modelPackBtn) modelPackBtn.disabled = false;

        if (planLabelEl) {
          planLabelEl.textContent = formatBillingType(data.billing_type || data.plan_tier);
        }
        if (devicesLabelEl) {
          const maxDev = data.max_devices || 3;
          devicesLabelEl.textContent = "Up to " + maxDev + " Windows PCs";
        }
        if (graceLabelEl) {
          graceLabelEl.textContent = "30-day signed offline grace";
        }

        const isFounder =
          String(data.billing_type || "").toLowerCase().includes("lifetime") ||
          activeLicenseKey.startsWith("APOLLO-FND-");

        if (founderNoticeEl) {
          founderNoticeEl.hidden = !isFounder;
        }

        if (billingPortalBtn) {
          const portalOk = data.customer_portal_available !== false;
          billingPortalBtn.disabled = !portalOk;
          if (!portalOk) {
            billingPortalBtn.title = "One-time purchase — contact support@likulabs.com for receipts or refunds.";
          }
        }

        if (modelPackCmdEl) {
          modelPackCmdEl.textContent =
            'curl.exe -L -C - -H "X-Apollo-License-Key: ' +
            activeLicenseKey +
            '" -o Apollo-Offline-Models-v1.0.0.zip "' +
            apiUrl("/v1/downloads/model-pack") +
            '"';
        }

        setFeedback(
          portalFeedbackEl,
          "Your Apollo license key has been minted. Save a copy and activate it in Apollo Desktop Settings.",
          "ok"
        );
      } catch (err) {
        if (statusBadge) statusBadge.textContent = "Lookup Failed";
        if (keyValueEl) keyValueEl.textContent = "Unable to retrieve key";
        const detail = err && err.message ? err.message : "Network error";
        setFeedback(
          portalFeedbackEl,
          "Could not load checkout result (" + detail + "). Please refresh in a few seconds or email " + config.supportEmail + " with your Stripe receipt.",
          "err"
        );
      }
    }

    fetchCheckoutResult(1);
  }

  function initUnifiedThemeAndAccount() {
    if (
      typeof document === "undefined" ||
      typeof document.getElementById !== "function" ||
      typeof document.createElement !== "function"
    ) {
      return;
    }

    const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";
    const STORAGE_KEY_VISION = "likulabs_hub_vision_v1";
    const VALID_THEMES = ["pastel", "light", "dark", "system"];
    const VALID_VISIONS = ["standard", "deutan", "tritan", "contrast"];
    const rootEl = document.documentElement;
    const authApi = window.LIKULABS_AUTH || null;

    function readVisionCookie() {
      try {
        const parts = String(document.cookie || "").split(";");
        for (let i = 0; i < parts.length; i++) {
          const idx = parts[i].indexOf("=");
          if (idx > 0 && parts[i].slice(0, idx).trim() === "likulabs_vision") {
            const val = decodeURIComponent(parts[i].slice(idx + 1).trim());
            if (VALID_VISIONS.includes(val)) return val;
          }
        }
      } catch (_) {
        /* ignore */
      }
      return "";
    }

    function writeVisionPref(val) {
      if (!VALID_VISIONS.includes(val)) return;
      try {
        if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_VISION, val);
      } catch (_) {
        /* ignore */
      }
      try {
        const host = String((window.location && window.location.hostname) || "").toLowerCase();
        const domainAttr = host === "likulabs.com" || host.endsWith(".likulabs.com")
          ? "; Domain=.likulabs.com; Secure"
          : "";
        document.cookie =
          "likulabs_vision=" +
          encodeURIComponent(val) +
          "; Path=/; Max-Age=31536000; SameSite=Lax" +
          domainAttr;
      } catch (_) {
        /* ignore */
      }
    }

    let themePref = "pastel";
    const sharedTheme =
      authApi && typeof authApi.readSharedTheme === "function"
        ? authApi.readSharedTheme("pastel")
        : "";
    if (typeof sharedTheme === "string" && VALID_THEMES.includes(sharedTheme)) {
      themePref = sharedTheme;
    } else if (sharedTheme && typeof sharedTheme.themePref === "string" && VALID_THEMES.includes(sharedTheme.themePref)) {
      themePref = sharedTheme.themePref;
    } else {
      try {
        const saved = window.localStorage && window.localStorage.getItem(STORAGE_KEY_THEME);
        if (saved && VALID_THEMES.includes(saved)) themePref = saved;
      } catch (_) {
        /* ignore storage errors */
      }
    }

    let visionMode = readVisionCookie() || "standard";
    if (visionMode === "standard") {
      try {
        const savedVision = window.localStorage && window.localStorage.getItem(STORAGE_KEY_VISION);
        if (savedVision && VALID_VISIONS.includes(savedVision)) visionMode = savedVision;
      } catch (_) {
        /* ignore */
      }
    }

    function resolveThemeMode() {
      if (themePref === "system") {
        const darkQuery =
          typeof window.matchMedia === "function" && window.matchMedia("(prefers-color-scheme: dark)").matches;
        return darkQuery ? "dark" : "light";
      }
      return themePref;
    }

    function applyTheme(shouldPersist) {
      const resolved = resolveThemeMode();
      if (rootEl && rootEl.dataset) {
        rootEl.dataset.resolvedTheme = resolved;
        rootEl.dataset.vision = visionMode;
      }
      const metaTheme = typeof document.querySelector === "function"
        ? document.querySelector('meta[name="theme-color"]')
        : null;
      if (metaTheme) {
        metaTheme.setAttribute(
          "content",
          resolved === "dark" ? "#0E1515" : resolved === "light" ? "#F6F9F8" : "#EEF5F2"
        );
      }
      if (shouldPersist) {
        try {
          if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
        } catch (_) {
          /* ignore */
        }
        if (authApi && typeof authApi.writeSharedTheme === "function") {
          authApi.writeSharedTheme(themePref);
        }
        writeVisionPref(visionMode);
      }
    }

    applyTheme(false);
    if (typeof window.matchMedia === "function") {
      try {
        const mq = window.matchMedia("(prefers-color-scheme: dark)");
        if (mq && typeof mq.addEventListener === "function") {
          mq.addEventListener("change", function () {
            if (themePref === "system") applyTheme();
          });
        }
      } catch (_) {
        /* ignore */
      }
    }

    const auth = authApi ? authApi.createAuthClient() : null;
    window.LIKULABS_ACTIVE_AUTH = auth;

    /* Mount unified LikuLabs Liquid Glass Suite Bar at top of every Apollo page */
    const body = document.body;
    if (body && typeof body.insertBefore === "function" && !document.getElementById("liku-suite-bar")) {
      const bar = document.createElement("div");
      bar.id = "liku-suite-bar";
      bar.className = "liku-suite-bar";
      bar.innerHTML =
        '<div class="liku-suite-inner">' +
        '<div class="liku-suite-brand-wrap">' +
        '<button type="button" id="liku-suite-menu-btn" class="liku-suite-brand-btn liku-suite-glass" aria-expanded="false" aria-controls="liku-suite-popover">' +
        '<span class="liku-suite-mark" aria-hidden="true">' +
        '<svg width="15" height="15" viewBox="0 0 24 24" fill="none">' +
        '<rect x="3" y="3" width="7.5" height="7.5" rx="2.2" fill="currentColor"/>' +
        '<rect x="13.5" y="3" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.65"/>' +
        '<rect x="3" y="13.5" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.65"/>' +
        '<rect x="13.5" y="13.5" width="7.5" height="7.5" rx="2.2" fill="currentColor" opacity="0.4"/>' +
        "</svg></span>" +
        '<span class="liku-suite-brand-copy">' +
        '<span class="liku-suite-brand-title">LikuLabs</span>' +
        '<span class="liku-suite-brand-sub" id="liku-suite-sub">Apollo &middot; Calm Sage</span>' +
        "</span>" +
        '<span aria-hidden="true" style="font-size:0.72rem;opacity:0.7;">&#9662;</span>' +
        "</button>" +
        '<div id="liku-suite-popover" class="liku-suite-popover" hidden role="dialog" aria-label="LikuLabs Suite Settings and Account">' +
        '<div class="liku-suite-tabs" role="tablist">' +
        '<button type="button" class="liku-suite-tab is-active" data-suite-tab="settings">Settings</button>' +
        '<button type="button" class="liku-suite-tab" data-suite-tab="account" id="liku-suite-acct-tab">Login</button>' +
        '<button type="button" class="liku-suite-tab" data-suite-tab="about">About Us</button>' +
        "</div>" +
        '<div data-suite-panel="settings" class="menu-panel">' +
        '<div class="liku-setting-block">' +
        '<div class="liku-setting-head"><span>Appearance</span><span class="liku-setting-hint" id="liku-theme-hint">Synced across *.likulabs.com</span></div>' +
        '<div class="liku-seg-4" role="group" aria-label="Appearance mode">' +
        '<button type="button" class="liku-seg-btn" data-set-theme="pastel">Pastel</button>' +
        '<button type="button" class="liku-seg-btn" data-set-theme="light">Light</button>' +
        '<button type="button" class="liku-seg-btn" data-set-theme="dark">Dark</button>' +
        '<button type="button" class="liku-seg-btn" data-set-theme="system">System</button>' +
        "</div></div>" +
        '<div class="liku-setting-block">' +
        '<div class="liku-setting-head"><span>Vision</span><span class="liku-setting-hint">Colorblind-safe palettes</span></div>' +
        '<div class="liku-seg-2" role="group" aria-label="Vision accessibility preset">' +
        '<button type="button" class="liku-seg-btn" data-set-vision="standard">Standard</button>' +
        '<button type="button" class="liku-seg-btn" data-set-vision="deutan">Deutan / Protan</button>' +
        '<button type="button" class="liku-seg-btn" data-set-vision="tritan">Tritan</button>' +
        '<button type="button" class="liku-seg-btn" data-set-vision="contrast">High Contrast</button>' +
        "</div></div>" +
        "</div>" +
        '<div data-suite-panel="account" class="menu-panel liku-auth-popover" style="position:static;width:auto;padding:0;border:0;box-shadow:none;background:transparent;" hidden>' +
        '<div id="liku-suite-auth-mount"></div>' +
        "</div>" +
        '<div data-suite-panel="about" class="menu-panel" hidden>' +
        '<p class="setting-label" style="margin:0;">LikuLabs Independent Software</p>' +
        '<p class="menu-copy" style="margin:0;font-size:0.78rem;color:var(--text-secondary);">Focused creative and civic tools built around calm spatial layout, shared Liquid Glass navigation, and unified serverless accounts across likulabs.com.</p>' +
        '<a href="https://www.likulabs.com/" class="btn btn-secondary btn-sm btn-block">Visit LikuLabs Hub &rarr;</a>' +
        "</div>" +
        "</div>" +
        "</div>" +
        '<nav class="liku-suite-switcher liku-suite-glass" aria-label="LikuLabs Applications">' +
        '<a class="liku-suite-pill" href="https://www.likulabs.com/">LikuLabs</a>' +
        '<a class="liku-suite-pill is-active" href="index.html" aria-current="page">Apollo</a>' +
        '<a class="liku-suite-pill" href="https://showoff.likulabs.com/">Showoff</a>' +
        '<a class="liku-suite-pill" href="https://civicbrief.likulabs.com/">CivicBrief</a>' +
        "</nav>" +
        "</div>";

      body.insertBefore(bar, body.firstChild);

      const menuBtn = document.getElementById("liku-suite-menu-btn");
      const suitePop = document.getElementById("liku-suite-popover");
      const suiteAuthMount = document.getElementById("liku-suite-auth-mount");
      const suiteAcctTab = document.getElementById("liku-suite-acct-tab");

      function syncThemeButtons() {
        bar.querySelectorAll("[data-set-theme]").forEach(function (b) {
          b.classList.toggle("is-active", b.dataset.setTheme === themePref);
        });
        bar.querySelectorAll("[data-set-vision]").forEach(function (b) {
          b.classList.toggle("is-active", b.dataset.setVision === visionMode);
        });
      }
      syncThemeButtons();

      bar.querySelectorAll("[data-suite-tab]").forEach(function (tabBtn) {
        tabBtn.addEventListener("click", function (e) {
          e.stopPropagation();
          const target = tabBtn.dataset.suiteTab;
          bar.querySelectorAll("[data-suite-tab]").forEach(function (b) {
            b.classList.toggle("is-active", b.dataset.suiteTab === target);
          });
          bar.querySelectorAll("[data-suite-panel]").forEach(function (p) {
            p.hidden = p.dataset.suitePanel !== target;
          });
        });
      });

      bar.querySelectorAll("[data-set-theme]").forEach(function (b) {
        b.addEventListener("click", function (e) {
          e.stopPropagation();
          themePref = b.dataset.setTheme || "pastel";
          applyTheme(true);
          syncThemeButtons();
        });
      });

      bar.querySelectorAll("[data-set-vision]").forEach(function (b) {
        b.addEventListener("click", function (e) {
          e.stopPropagation();
          visionMode = b.dataset.setVision || "standard";
          applyTheme(true);
          syncThemeButtons();
        });
      });

      if (menuBtn && suitePop) {
        menuBtn.addEventListener("click", function (e) {
          e.stopPropagation();
          const next = suitePop.hidden;
          suitePop.hidden = !next;
          menuBtn.setAttribute("aria-expanded", String(next));
        });
        document.addEventListener("click", function (e) {
          const path = typeof e.composedPath === "function" ? e.composedPath() : [];
          const inside =
            suitePop.contains(e.target) ||
            menuBtn.contains(e.target) ||
            path.includes(suitePop) ||
            path.includes(menuBtn);
          if (!suitePop.hidden && !inside) {
            suitePop.hidden = true;
            menuBtn.setAttribute("aria-expanded", "false");
          }
        });
        document.addEventListener("keydown", function (e) {
          if (e.key === "Escape" && !suitePop.hidden) {
            suitePop.hidden = true;
            menuBtn.setAttribute("aria-expanded", "false");
          }
        });
      }

      if (auth && suiteAuthMount) {
        auth.mountPanel(suiteAuthMount, { labelEl: suiteAcctTab });
      }
    }

    /* Also wire the inline Apollo nav Sign In popover on index.html */
    const btn = document.getElementById("apollo-account-btn");
    const pop = document.getElementById("apollo-account-popover");
    const panel = document.getElementById("apollo-account-panel");
    const labelEl = document.getElementById("apollo-account-label");
    if (auth && btn && pop && panel) {
      auth.mountPanel(panel, { labelEl });
      auth.subscribe(function (st) {
        if (labelEl) {
          labelEl.textContent = st.authenticated && st.user
            ? (st.user.displayName || st.user.email).split(" ")[0]
            : "Sign In";
        }
      });
      btn.addEventListener("click", function (e) {
        e.stopPropagation();
        const next = pop.hidden;
        pop.hidden = !next;
        btn.setAttribute("aria-expanded", String(next));
      });
      document.addEventListener("click", function (e) {
        const path = typeof e.composedPath === "function" ? e.composedPath() : [];
        const inside =
          pop.contains(e.target) ||
          btn.contains(e.target) ||
          path.includes(pop) ||
          path.includes(btn);
        if (!pop.hidden && !inside) {
          pop.hidden = true;
          btn.setAttribute("aria-expanded", "false");
        }
      });
      document.addEventListener("keydown", function (e) {
        if (e.key === "Escape" && !pop.hidden) {
          pop.hidden = true;
          btn.setAttribute("aria-expanded", "false");
        }
      });
    }

    if (auth) {
      auth.refreshSession();
    }

    /* Wire compact Apollo Page Chevron Switcher ([data-apollo-page-toggle]) */
    const chevronToggle = typeof document.querySelector === "function"
      ? document.querySelector("[data-apollo-page-toggle]")
      : null;
    const chevronMenu = typeof document.querySelector === "function"
      ? document.querySelector("[data-apollo-page-menu]")
      : null;
    if (chevronToggle && chevronMenu) {
      chevronToggle.addEventListener("click", function (e) {
        e.stopPropagation();
        const open = chevronMenu.hidden;
        chevronMenu.hidden = !open;
        chevronToggle.setAttribute("aria-expanded", String(open));
      });
      document.addEventListener("click", function (e) {
        const path = typeof e.composedPath === "function" ? e.composedPath() : [];
        const inside =
          chevronMenu.contains(e.target) ||
          chevronToggle.contains(e.target) ||
          path.includes(chevronMenu) ||
          path.includes(chevronToggle);
        if (!chevronMenu.hidden && !inside) {
          chevronMenu.hidden = true;
          chevronToggle.setAttribute("aria-expanded", "false");
        }
      });
      document.addEventListener("keydown", function (e) {
        if (e.key === "Escape" && !chevronMenu.hidden) {
          chevronMenu.hidden = true;
          chevronToggle.setAttribute("aria-expanded", "false");
        }
      });
      chevronMenu.querySelectorAll("a").forEach(function (link) {
        link.addEventListener("click", function () {
          chevronMenu.hidden = true;
          chevronToggle.setAttribute("aria-expanded", "false");
        });
      });
    }
  }

  /* ------------------------------------------------------------------------
     Apollo Radio & Community Charts
     ------------------------------------------------------------------------ */
  function initApolloRadio() {
    if (typeof document === "undefined" || typeof document.getElementById !== "function") return;
    const dialEl = document.getElementById("radio-channels-dial");
    const listEl = document.getElementById("radio-chart-list");
    const heroEl = document.getElementById("radio-featured-hero");
    if (!dialEl || !listEl) return;

    const RADIO_API =
      (window.APOLLO_CONFIG && window.APOLLO_CONFIG.radioApiBaseUrl) ||
      "https://radio-api.likulabs.com";
    let activeTab = "trending";
    let activeChannel = "";
    let channels = [];
    let tracks = [];
    let currentTrackIndex = -1;
    let currentTrack = null;

    const audio = typeof Audio === "function" ? new Audio() : null;
    if (audio) audio.preload = "metadata";
    window.APOLLO_RADIO_PAUSE = function () {
      if (audio && !audio.paused) audio.pause();
    };

    const miniEl = document.getElementById("radio-mini-player");
    const miniArt = document.getElementById("radio-mini-art");
    const miniTitle = document.getElementById("radio-mini-title");
    const miniSub = document.getElementById("radio-mini-sub");
    const miniPlayBtn = document.getElementById("radio-mini-play");
    const miniPrevBtn = document.getElementById("radio-mini-prev");
    const miniNextBtn = document.getElementById("radio-mini-next");
    const miniSeek = document.getElementById("radio-mini-seek");
    const miniTime = document.getElementById("radio-mini-time");
    const miniVoteBtn = document.getElementById("radio-mini-vote");
    const miniClose = document.getElementById("radio-mini-close");
    const metaEl = document.getElementById("radio-chart-meta");

    function esc(s) {
      return String(s == null ? "" : s)
        .replace(/&/g, "&amp;")
        .replace(/</g, "&lt;")
        .replace(/>/g, "&gt;")
        .replace(/"/g, "&quot;");
    }

    function fmtTime(sec) {
      const s = Math.max(0, Math.floor(sec || 0));
      const m = Math.floor(s / 60);
      const r = s % 60;
      return m + ":" + (r < 10 ? "0" : "") + r;
    }

    function openLoginMenu(opts) {
      const activeAuth = window.LIKULABS_ACTIVE_AUTH;
      if (activeAuth && typeof activeAuth.openAuthModal === "function") {
        activeAuth.openAuthModal(opts || {
          title: "Sign in to LikuLabs",
          subtitle: "Sign in or create a free account to vote, remix, and publish tracks on Apollo Radio."
        });
        return;
      }
      const suiteBtn = document.getElementById("liku-suite-menu-btn");
      const suitePop = document.getElementById("liku-suite-popover");
      const acctTab = document.getElementById("liku-suite-acct-tab");
      if (suiteBtn && suitePop && suitePop.hidden) suiteBtn.click();
      if (acctTab) acctTab.click();
    }

    function coverInnerHtml(track, big) {
      if (track.coverUrl) {
        return '<img src="' + esc(track.coverUrl) + '" alt="' + esc(track.title) + ' artwork" loading="lazy" />';
      }
      const size = big ? 76 : 34;
      return (
        '<svg width="' + size + '" height="' + size + '" viewBox="0 0 64 64" fill="none" aria-hidden="true">' +
        '<circle cx="32" cy="32" r="24" stroke="rgba(255,255,255,0.45)" stroke-width="1.8"/>' +
        '<circle cx="32" cy="32" r="14" stroke="rgba(255,255,255,0.6)" stroke-width="1.6"/>' +
        '<circle cx="32" cy="32" r="4.5" fill="rgba(255,255,255,0.9)"/>' +
        "</svg>"
      );
    }

    function updateMiniPlayer() {
      if (!miniEl || !currentTrack) return;
      miniEl.hidden = false;
      if (miniArt) {
        miniArt.className = "radio-mini-art art-" + (currentTrack.coverPalette || "sage");
        miniArt.innerHTML = coverInnerHtml(currentTrack, false);
      }
      if (miniTitle) miniTitle.textContent = currentTrack.title;
      if (miniSub) {
        miniSub.textContent =
          currentTrack.creatorName +
          " \u00B7 Ch. " +
          currentTrack.channelNumber +
          " " +
          currentTrack.channelName;
      }
      if (miniPlayBtn) {
        miniPlayBtn.textContent = audio && !audio.paused ? "\u23F8" : "\u25B6";
      }
      if (miniVoteBtn) {
        miniVoteBtn.classList.toggle("is-voted", Boolean(currentTrack.userVoted));
        miniVoteBtn.textContent = "\u25B2 " + currentTrack.voteCount;
      }
    }

    async function voteTrack(trackId) {
      try {
        const resp = await fetch(RADIO_API + "/v1/tracks/" + encodeURIComponent(trackId) + "/vote", {
          method: "POST",
          credentials: "include",
        });
        if (resp.status === 401) {
          openLoginMenu({
            title: "Sign in to vote on Apollo Radio",
            subtitle: "Create a free LikuLabs account or sign in — your vote will count right away.",
            onAuthenticated: function () {
              voteTrack(trackId);
            }
          });
          return;
        }
        if (resp.ok) {
          await loadChart();
          if (currentTrack) {
            const refreshed = tracks.find(function (t) { return t.id === currentTrack.id; });
            if (refreshed) currentTrack = refreshed;
            updateMiniPlayer();
          }
        }
      } catch (_) {
        /* ignore network error */
      }
    }

    function playTrackByIndex(idx) {
      if (!tracks.length) return;
      const safeIdx = ((idx % tracks.length) + tracks.length) % tracks.length;
      const trk = tracks[safeIdx];
      currentTrackIndex = safeIdx;
      currentTrack = trk;
      if (audio) {
        if (audio.src !== trk.streamUrl) {
          audio.src = trk.streamUrl;
        }
        audio.play().catch(function () { /* autoplay policy */ });
      }
      updateMiniPlayer();
      renderFeaturedHero();
      renderChart();
    }

    if (audio) {
      audio.addEventListener("play", function () { updateMiniPlayer(); renderFeaturedHero(); renderChart(); });
      audio.addEventListener("pause", function () { updateMiniPlayer(); renderFeaturedHero(); renderChart(); });
      audio.addEventListener("ended", function () { playTrackByIndex(currentTrackIndex + 1); });
      audio.addEventListener("timeupdate", function () {
        if (miniSeek && audio.duration) {
          miniSeek.value = String(Math.round((audio.currentTime / audio.duration) * 100));
        }
        if (miniTime) {
          miniTime.textContent = fmtTime(audio.currentTime) + " / " + fmtTime(audio.duration || (currentTrack && currentTrack.durationSec) || 45);
        }
      });
    }

    if (miniPlayBtn) {
      miniPlayBtn.addEventListener("click", function () {
        if (!audio || !currentTrack) return;
        if (audio.paused) audio.play().catch(function () {});
        else audio.pause();
      });
    }
    if (miniPrevBtn) miniPrevBtn.addEventListener("click", function () { playTrackByIndex(currentTrackIndex - 1); });
    if (miniNextBtn) miniNextBtn.addEventListener("click", function () { playTrackByIndex(currentTrackIndex + 1); });
    if (miniVoteBtn) {
      miniVoteBtn.addEventListener("click", function () {
        if (currentTrack) voteTrack(currentTrack.id);
      });
    }
    if (miniSeek && audio) {
      miniSeek.addEventListener("input", function () {
        if (audio.duration) audio.currentTime = (Number(miniSeek.value) / 100) * audio.duration;
      });
    }
    if (miniClose) {
      miniClose.addEventListener("click", function () {
        if (audio) audio.pause();
        if (miniEl) miniEl.hidden = true;
      });
    }

    function renderFeaturedHero() {
      if (!heroEl) return;
      const top = tracks[0];
      if (!top) {
        heroEl.hidden = true;
        return;
      }
      heroEl.hidden = false;
      const isPlaying = currentTrack && currentTrack.id === top.id && audio && !audio.paused;
      const tabLabel = activeTab === "rising" ? "Rising Spotlight" : activeTab === "alltime" ? "#1 All-Time Chart" : "#1 Trending Now";
      heroEl.innerHTML =
        '<div class="radio-featured-art art-' + esc(top.coverPalette || "sage") + '">' +
        coverInnerHtml(top, true) +
        "</div>" +
        '<div class="radio-featured-body">' +
        '<div style="display:flex;flex-wrap:wrap;gap:8px;align-items:center;">' +
        '<span class="pill pill-emerald"><span class="led-dot led-emerald" aria-hidden="true"></span>' + esc(tabLabel) + "</span>" +
        '<span class="radio-ch-tag">Ch. ' + esc(top.channelNumber) + " &middot; " + esc(top.channelName) + "</span>" +
        '<span class="mono" style="font-size:0.75rem;color:var(--text-muted);">' + esc(top.bpm) + " BPM &middot; " + esc(top.musicalKey) + " &middot; " + esc(top.playCount) + " plays</span>" +
        "</div>" +
        '<h2 class="radio-featured-title">' + esc(top.title) + "</h2>" +
        '<div style="font-size:0.9rem;font-weight:600;color:var(--text-secondary);">by ' + esc(top.creatorName) + "</div>" +
        '<p class="radio-featured-notes">' + esc(top.notes || "Original Apollo creator submission.") + "</p>" +
        '<div class="radio-featured-actions">' +
        '<button type="button" class="btn btn-primary btn-sm" id="radio-hero-play">' + (isPlaying ? "\u23F8 Pause #1 Track" : "\u25B6 Play #1 Track") + "</button>" +
        '<button type="button" class="btn btn-secondary btn-sm" id="radio-hero-remix">' + (top.hasStems || top.hasMidi ? "\u2699 Remix Stems &amp; MIDI" : "\u2699 Open Remix Studio") + "</button>" +
        '<button type="button" class="radio-vote-pill' + (top.userVoted ? " is-voted" : "") + '" id="radio-hero-vote">\u25B2 ' + esc(top.voteCount) + " Votes</button>" +
        (top.remixCount > 0 ? '<span class="radio-kit-badge">' + esc(top.remixCount) + ' remix' + (top.remixCount === 1 ? "" : "es") + "</span>" : "") +
        "</div>" +
        "</div>";

      const heroPlay = document.getElementById("radio-hero-play");
      if (heroPlay) {
        heroPlay.addEventListener("click", function () {
          if (currentTrack && currentTrack.id === top.id && audio) {
            if (audio.paused) audio.play().catch(function () {});
            else audio.pause();
          } else {
            playTrackByIndex(0);
          }
        });
      }
      const heroRemix = document.getElementById("radio-hero-remix");
      if (heroRemix) {
        heroRemix.addEventListener("click", function () {
          if (window.APOLLO_REMIX_WORKBENCH && typeof window.APOLLO_REMIX_WORKBENCH.openTrack === "function") {
            window.APOLLO_REMIX_WORKBENCH.openTrack(top.id, loadChart);
          }
        });
      }
      const heroVote = document.getElementById("radio-hero-vote");
      if (heroVote) heroVote.addEventListener("click", function () { voteTrack(top.id); });
    }

    function renderDial() {
      const totalTracks = channels.reduce(function (acc, c) { return acc + Number(c.track_count || 0); }, 0);
      const totalPlays = channels.reduce(function (acc, c) { return acc + Number(c.total_plays || 0); }, 0);
      const allBtn =
        '<button type="button" class="radio-channel-card' +
        (!activeChannel ? " is-active" : "") +
        '" data-radio-ch="">' +
        '<div class="radio-ch-top"><span class="radio-ch-num">ALL STATIONS</span><span class="radio-onair-dot">LIVE</span></div>' +
        '<span class="radio-ch-name">Global Top Chart</span>' +
        '<span class="radio-ch-sub">All community channels ranked together</span>' +
        '<span class="radio-ch-stats">' + esc(totalTracks) + " tracks &middot; " + esc(totalPlays) + " plays</span>" +
        "</button>";
      dialEl.innerHTML =
        allBtn +
        channels
          .map(function (c) {
            return (
              '<button type="button" class="radio-channel-card' +
              (activeChannel === c.slug ? " is-active" : "") +
              '" data-radio-ch="' +
              esc(c.slug) +
              '">' +
              '<div class="radio-ch-top"><span class="radio-ch-num">CH. ' +
              esc(c.channel_number) +
              '</span><span class="radio-onair-dot">ON AIR</span></div>' +
              '<span class="radio-ch-name">' +
              esc(c.name) +
              "</span>" +
              '<span class="radio-ch-sub">' +
              esc(c.tagline) +
              "</span>" +
              '<span class="radio-ch-stats">' +
              esc(c.track_count) +
              " tracks &middot; " +
              esc(c.total_plays) +
              " plays</span>" +
              "</button>"
            );
          })
          .join("");

      dialEl.querySelectorAll("[data-radio-ch]").forEach(function (btn) {
        btn.addEventListener("click", async function () {
          activeChannel = btn.dataset.radioCh || "";
          renderDial();
          await loadChart();
        });
      });
    }

    function renderChart() {
      if (!tracks.length) {
        listEl.innerHTML = '<div class="radio-track-pod"><span class="radio-rank">&mdash;</span><div></div><div class="radio-track-info"><div class="radio-track-title">No tracks in this channel yet</div><div class="radio-track-meta">Submit the first track above!</div></div><div></div></div>';
        return;
      }
      listEl.innerHTML = tracks
        .map(function (t, idx) {
          const isCurrent = currentTrack && currentTrack.id === t.id;
          const isPlaying = isCurrent && audio && !audio.paused;
          return (
            '<article class="radio-track-pod' +
            (idx < 3 ? " is-top3" : "") +
            (isCurrent ? " is-playing" : "") +
            '">' +
            '<div class="radio-rank">' +
            esc(t.rank) +
            "</div>" +
            '<button type="button" class="radio-art-btn art-' +
            esc(t.coverPalette || "sage") +
            '" data-play-idx="' +
            idx +
            '" aria-label="' +
            (isPlaying ? "Pause " : "Play ") +
            esc(t.title) +
            '">' +
            coverInnerHtml(t, false) +
            '<span class="radio-art-overlay">' +
            (isPlaying ? "\u23F8" : "\u25B6") +
            "</span></button>" +
            '<div class="radio-track-info">' +
            '<div class="radio-track-title-row">' +
            '<div class="radio-track-title">' +
            esc(t.title) +
            "</div>" +
            (isPlaying ? '<span class="radio-eq-bars" aria-label="Playing"><span></span><span></span><span></span></span>' : "") +
            (t.hasStems && t.hasMidi
              ? '<span class="radio-kit-badge">4 Stems + MIDI</span>'
              : t.hasStems
                ? '<span class="radio-kit-badge">' + esc(t.stemCount) + ' Stems</span>'
                : t.hasMidi
                  ? '<span class="radio-kit-badge">MIDI</span>'
                  : "") +
            (t.parentTrackTitle ? '<span class="radio-remix-origin">Remix of ' + esc(t.parentTrackTitle) + "</span>" : "") +
            "</div>" +
            '<div class="radio-track-meta">' +
            "<strong>" +
            esc(t.creatorName) +
            "</strong>" +
            '<span class="radio-ch-tag">Ch. ' +
            esc(t.channelNumber) +
            " &middot; " +
            esc(t.channelName) +
            "</span>" +
            '<span class="mono" style="font-size:0.72rem;">' +
            esc(t.bpm) +
            " BPM &middot; " +
            esc(t.musicalKey) +
            " &middot; " +
            fmtTime(t.durationSec || 45) +
            "</span>" +
            "</div>" +
            (t.notes ? '<p class="radio-track-notes">' + esc(t.notes) + "</p>" : "") +
            '<div class="radio-card-actions">' +
            '<button type="button" class="radio-remix-btn" data-remix-track="' + esc(t.id) + '">' +
            (t.hasStems || t.hasMidi ? "\u2699 Remix Stems &amp; Notes" : "\u2699 Remix &amp; Download") +
            (t.remixCount > 0 ? " (" + esc(t.remixCount) + ")" : "") +
            "</button>" +
            "</div>" +
            "</div>" +
            '<div class="radio-vote-col">' +
            '<button type="button" class="radio-vote-pill' +
            (t.userVoted ? " is-voted" : "") +
            '" data-vote-track="' +
            esc(t.id) +
            '" aria-pressed="' +
            String(Boolean(t.userVoted)) +
            '">' +
            '<span aria-hidden="true">&#9650;</span>' +
            "<span>" +
            esc(t.voteCount) +
            "</span>" +
            "</button>" +
            '<span class="radio-plays-tag">' + esc(t.playCount) + " plays</span>" +
            "</div>" +
            "</article>"
          );
        })
        .join("");

      listEl.querySelectorAll("[data-play-idx]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          const idx = Number(btn.dataset.playIdx);
          if (currentTrack && tracks[idx] && currentTrack.id === tracks[idx].id && audio) {
            if (audio.paused) audio.play().catch(function () {});
            else audio.pause();
          } else {
            playTrackByIndex(idx);
          }
        });
      });

      listEl.querySelectorAll("[data-vote-track]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          voteTrack(btn.dataset.voteTrack);
        });
      });

      listEl.querySelectorAll("[data-remix-track]").forEach(function (btn) {
        btn.addEventListener("click", function () {
          if (window.APOLLO_REMIX_WORKBENCH && typeof window.APOLLO_REMIX_WORKBENCH.openTrack === "function") {
            window.APOLLO_REMIX_WORKBENCH.openTrack(btn.dataset.remixTrack, loadChart);
          }
        });
      });
    }

    async function loadChannels() {
      try {
        const res = await fetch(RADIO_API + "/v1/channels", { credentials: "include" });
        if (!res.ok) return;
        const data = await res.json();
        channels = data.channels || [];
        renderDial();
      } catch (_) {
        /* ignore */
      }
    }

    async function loadChart() {
      try {
        const qs = "?tab=" + encodeURIComponent(activeTab) + (activeChannel ? "&channel=" + encodeURIComponent(activeChannel) : "");
        const res = await fetch(RADIO_API + "/v1/charts" + qs, { credentials: "include" });
        if (!res.ok) throw new Error("Chart HTTP " + res.status);
        const data = await res.json();
        tracks = data.tracks || [];
        if (metaEl) {
          metaEl.textContent = "Live Charts \u00B7 " + tracks.length + " track" + (tracks.length === 1 ? "" : "s") + " ranked";
        }
        renderFeaturedHero();
        renderChart();
      } catch (_) {
        if (metaEl) metaEl.textContent = "Radio stream reconnecting...";
      }
    }

    document.querySelectorAll("[data-radio-tab]").forEach(function (btn) {
      btn.addEventListener("click", function () {
        activeTab = btn.dataset.radioTab || "trending";
        document.querySelectorAll("[data-radio-tab]").forEach(function (b) {
          const act = b.dataset.radioTab === activeTab;
          b.classList.toggle("is-active", act);
          b.setAttribute("aria-selected", String(act));
        });
        loadChart();
      });
    });

    const tuneBtn = document.getElementById("radio-tune-btn");
    if (tuneBtn) {
      tuneBtn.addEventListener("click", function () {
        if (tracks.length) playTrackByIndex(0);
      });
    }

    const submitToggle = document.getElementById("radio-toggle-submit-btn");
    const submitDrawer = document.getElementById("radio-submit-drawer");
    const submitClose = document.getElementById("radio-close-submit-btn");
    const submitForm = document.getElementById("radio-submit-form");
    const submitStatus = document.getElementById("radio-submit-status");

    if (submitToggle && submitDrawer) {
      submitToggle.addEventListener("click", function () {
        const next = submitDrawer.hidden;
        submitDrawer.hidden = !next;
        submitToggle.setAttribute("aria-expanded", String(next));
      });
    }
    if (submitClose && submitDrawer) {
      submitClose.addEventListener("click", function () {
        submitDrawer.hidden = true;
        if (submitToggle) submitToggle.setAttribute("aria-expanded", "false");
      });
    }
    const submitSigninBtn = document.getElementById("radio-submit-signin-btn");
    function syncSubmitAuthButton() {
      if (!submitSigninBtn) return;
      const activeAuth = window.LIKULABS_ACTIVE_AUTH;
      const st = activeAuth && typeof activeAuth.getState === "function" ? activeAuth.getState() : null;
      submitSigninBtn.hidden = Boolean(st && st.authenticated);
    }
    if (submitSigninBtn) {
      submitSigninBtn.addEventListener("click", function () {
        openLoginMenu({
          title: "Sign in to publish to Apollo Radio",
          subtitle: "Sign in or create a free LikuLabs account — your upload form stays open and ready.",
          onAuthenticated: syncSubmitAuthButton
        });
      });
      if (window.LIKULABS_ACTIVE_AUTH && typeof window.LIKULABS_ACTIVE_AUTH.subscribe === "function") {
        window.LIKULABS_ACTIVE_AUTH.subscribe(syncSubmitAuthButton);
      }
      syncSubmitAuthButton();
    }

    async function performTrackUpload() {
      if (!submitForm) return;
      if (submitStatus) submitStatus.textContent = "Uploading audio & artwork to Apollo Radio...";
      try {
        const fd = new FormData(submitForm);
        const res = await fetch(RADIO_API + "/v1/tracks", {
          method: "POST",
          credentials: "include",
          body: fd,
        });
        const data = await res.json().catch(function () { return {}; });
        if (res.status === 401) {
          if (submitStatus) submitStatus.textContent = "Please sign in or create an account to publish your track.";
          openLoginMenu({
            title: "Sign in to publish your track",
            subtitle: "Sign in or create a free LikuLabs account — once signed in, we'll publish your track automatically.",
            onAuthenticated: function () {
              performTrackUpload();
            }
          });
          return;
        }
        if (!res.ok) {
          if (submitStatus) submitStatus.textContent = data.error || "Upload failed.";
          return;
        }
        submitForm.reset();
        if (submitStatus) submitStatus.textContent = "Published \"" + data.title + "\" to Apollo Radio! Switching to Rising chart...";
        activeTab = "rising";
        document.querySelectorAll("[data-radio-tab]").forEach(function (b) {
          const act = b.dataset.radioTab === "rising";
          b.classList.toggle("is-active", act);
          b.setAttribute("aria-selected", String(act));
        });
        await loadChannels();
        await loadChart();
      } catch (_) {
        if (submitStatus) submitStatus.textContent = "Could not reach Apollo Radio right now.";
      }
    }

    if (submitForm) {
      submitForm.addEventListener("submit", function (e) {
        e.preventDefault();
        performTrackUpload();
      });
    }

    loadChannels();
    loadChart();
  }

  /* ------------------------------------------------------------------------
     Boot
     ------------------------------------------------------------------------ */
  function boot() {
    initMobileNav();
    initBillingToggle();
    initCheckoutButtons();
    initWaitlistForms();
    initReleaseManifest();
    initCopyButtons();
    initSupportPortalForm();
    initSuccessPortal();
    initUnifiedThemeAndAccount();
    initApolloRadio();
  }

  if (typeof document !== "undefined") {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", boot);
    } else {
      boot();
    }
  }
})();
