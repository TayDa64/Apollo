/* ==========================================================================
   Apollo by LikuLabs — Commercial Launch Website Controller
   Pure browser ES/DOM script — zero frameworks, zero trackers.
   ========================================================================== */
(function () {
  "use strict";

  // Cleanly configurable runtime configuration.
  // Override via window.APOLLO_CONFIG before app.js loads (e.g., to flip
  // apiBaseUrl from Cloudflare Workers default to https://api.likulabs.cloud).
  const DEFAULT_CONFIG = {
    apiBaseUrl: "https://apollo-license-api.liku408.workers.dev",
    customApiBaseUrl: "https://api.likulabs.cloud",
    downloadsBaseUrl: "https://downloads.likulabs.cloud",
    coreInstallerPath: "/releases/v1.0.0/ApolloSetup-v1.0.0.exe",
    coreInstallerFilename: "ApolloSetup-v1.0.0.exe",
    manifestUrl: "manifest.json",
    supportEmail: "support@likulabs.cloud",
    plans: {
      apollo_pro_monthly: {
        lookupKey: "apollo_pro_monthly",
        stripePriceId: "price_1UnnerRV6rqYeqQEZ7Mk8DPT",
        amount: "$9",
        interval: "/month",
        billingNote: "Billed monthly via Stripe. Cancel anytime."
      },
      apollo_pro_annual: {
        lookupKey: "apollo_pro_annual",
        stripePriceId: "price_1UnnerRV6rqYeqQEI1KciYnV",
        amount: "$79",
        interval: "/year",
        billingNote: "Save 27% vs monthly ($6.58/mo effective). Cancel anytime."
      },
      apollo_founder_lifetime: {
        lookupKey: "apollo_founder_lifetime",
        stripePriceId: "price_1UnnerRV6rqYeqQEGhZSJJKa",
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

  const config = Object.assign({}, DEFAULT_CONFIG, userConfig, {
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
    const base = String(config.downloadsBaseUrl || "").replace(/\/+$/, "");
    const rel = String(config.coreInstallerPath || "/releases/v1.0.0/ApolloSetup-v1.0.0.exe");
    return base + (rel.startsWith("/") ? rel : "/" + rel);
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
     ------------------------------------------------------------------------ */
  async function initReleaseManifest() {
    const coreLinks = document.querySelectorAll("[data-core-download]");
    const versionEls = document.querySelectorAll("[data-release-version]");
    const coreHashEl = document.querySelector("[data-core-sha256]");
    const coreFilenameEl = document.querySelector("[data-core-filename]");
    const hashCmdEl = document.querySelector("[data-hash-cmd]");

    // Set default hrefs immediately so links work even if manifest fetch fails offline
    const fallbackUrl = coreDownloadUrl(null);
    coreLinks.forEach(function (link) {
      link.setAttribute("href", fallbackUrl);
    });

    try {
      const res = await fetch(config.manifestUrl, { headers: { Accept: "application/json" } });
      if (!res.ok) return;
      const manifest = await res.json();
      const core = manifest && manifest.bundles ? manifest.bundles.core : null;

      if (manifest && manifest.version) {
        versionEls.forEach(function (el) {
          el.textContent = "v" + manifest.version;
        });
      }

      if (core) {
        const resolvedUrl = coreDownloadUrl(core.url);
        coreLinks.forEach(function (link) {
          link.setAttribute("href", resolvedUrl);
        });
        if (coreFilenameEl && core.filename) {
          coreFilenameEl.textContent = core.filename;
        }
        if (coreHashEl && core.sha256) {
          coreHashEl.textContent = core.sha256;
        }
        if (hashCmdEl && core.filename) {
          hashCmdEl.textContent = "Get-FileHash .\\" + core.filename + " -Algorithm SHA256";
        }
      }
    } catch (_err) {
      // Static fallbacks remain intact
    }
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
        setFeedback(portalFeedbackEl, "Validating license with LikuLabs R2 download endpoint...", "info");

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
                "License verified against Bundle 2 manifest! Copy the resumable curl.exe command below (or use Apollo Desktop -> Settings) to download the 8.3 GB pack.",
                "ok"
              );
            }
          } else {
            setFeedback(
              portalFeedbackEl,
              "Model Pack endpoint is live! For reliable 8.3 GB resumable downloads, run the curl.exe command below or trigger download inside Apollo Desktop.",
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
            billingPortalBtn.title = "One-time purchase — contact support@likulabs.cloud for receipts or refunds.";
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
  }

  if (typeof document !== "undefined") {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", boot);
    } else {
      boot();
    }
  }
})();
