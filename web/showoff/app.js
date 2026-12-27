/* ==========================================================================
   Showoff — Live Presentations, Classroom Lessons & Livestream Stage
   Connects live to https://showoff-api.likulabs.com (D1 + ShowoffRoomDO WebSockets)
   and shares unified LikuLabs SSO & Theme Sync via auth.js.
   ========================================================================== */
(function () {
  "use strict";

  const API_BASE =
    (typeof window !== "undefined" && window.SHOWOFF_API_BASE) ||
    "https://showoff-api.likulabs.com";
  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";

  const PALETTES = {
    pastel: {
      base: "#FBF7F2",
      orbA: [248, 224, 198],
      orbB: [244, 218, 226],
      orbC: [232, 232, 248],
      tint: "#F8ECDF",
      tintBorder: "rgba(130, 78, 18, 0.22)",
      ink: "#7A480B",
      inkSolid: "#6E4008",
    },
    light: {
      base: "#FAF8F6",
      orbA: [248, 236, 222],
      orbB: [244, 232, 236],
      orbC: [238, 238, 246],
      tint: "#FAF1E6",
      tintBorder: "rgba(130, 78, 18, 0.20)",
      ink: "#7A480B",
      inkSolid: "#7A480B",
    },
    dark: {
      base: "#171412",
      orbA: [110, 72, 34],
      orbB: [94, 52, 66],
      orbC: [56, 62, 102],
      tint: "rgba(245, 192, 128, 0.16)",
      tintBorder: "rgba(252, 211, 148, 0.30)",
      ink: "#FCD394",
      inkSolid: "#FCD394",
    },
  };

  /* Fallback starter beats preserve offline/unit-test parity while live rooms load from D1 */
  const SIM_SLIDES = [
    {
      title: "Look Ma, No Clickers",
      subtitle: "Structured beat pacing for live demos & keynotes",
      cue: "Keep eye contact with the room while beats advance cleanly.",
    },
    {
      title: "Semantic Slide Parsing",
      subtitle: "Contextual teaching cues, drill-downs & instant polls",
      cue: "Surface one focused cue per slide without cluttered walls of text.",
    },
    {
      title: "Interactive Classroom Lessons",
      subtitle: "Comprehension polls, raised hands & student Q&A",
      cue: "Students join via 6-character room code with zero downloads.",
    },
    {
      title: "Creator Livestream Stage",
      subtitle: "Live reactions, pinned questions & real-time captions",
      cue: "Broadcast live captions and reactions in sync via Durable Objects.",
    },
  ];

  const SCREENS = [
    {
      id: "builder",
      shortLabel: "01 Builder",
      title: "Presenter Builder Workspace",
      src: "assets/screenshots/presenter-builder-overview.png",
      alt: "Showoff presenter builder workspace with live stage and side dock.",
      caption: "Presenter workspace uniting live slide stage, deck editor, and rehearsal controls.",
      hotspots: [
        { x: 20, y: 42, label: "Workspace Tool Dock", detail: "Switch cleanly between Scene, Controls, Session, Semantic, and Deck views." },
        { x: 64, y: 46, label: "Live Rehearsal Stage", detail: "Preview beat transitions before opening the room to students or attendees." },
      ],
    },
    {
      id: "semantic",
      shortLabel: "02 Semantic",
      title: "Semantic Slide Parsing & Poll Drafts",
      src: "assets/screenshots/semantic-parse-workflow.png",
      alt: "Semantic slide analysis surfacing regions, poll drafts, and speaker hints.",
      caption: "Analyze any slide to extract semantic regions, speaker hints, and audience poll drafts.",
      hotspots: [
        { x: 46, y: 26, label: "Detected Semantic Regions", detail: "Identifies key concepts so speakers stay anchored without reading scripts." },
        { x: 52, y: 66, label: "One-Click Live Actions", detail: "Publish suggested polls and Q&A prompts straight into the active room." },
      ],
    },
    {
      id: "deck",
      shortLabel: "03 Deck Authoring",
      title: "Beat-First Deck & Lesson Authoring",
      src: "assets/screenshots/deck-authoring-workflow.png",
      alt: "Deck authoring workflow organizing slide beats and teaching cues.",
      caption: "Author structured presentations and classroom lessons with per-slide speaker cues.",
      hotspots: [
        { x: 35, y: 32, label: "Ordered Beat Outline", detail: "Reorder lesson checkpoints or keynote beats cleanly." },
        { x: 62, y: 58, label: "Speaker & Teacher Notes", detail: "Private notes stay visible to the host while audience sees crisp slides." },
      ],
    },
    {
      id: "live",
      shortLabel: "04 Live Session",
      title: "Live Room Launch & Join Controls",
      src: "assets/screenshots/live-session-started.png",
      alt: "Live Showoff session started with shareable audience link and controls.",
      caption: "Start a hosted room with a shareable join code and synchronized audience link.",
      hotspots: [
        { x: 42, y: 34, label: "Shareable Room Link", detail: "Students and audience members join directly in any browser." },
        { x: 58, y: 68, label: "Live Moderation Guardrails", detail: "Control Q&A pinning, hand queue, and caption publishing." },
      ],
    },
    {
      id: "audience",
      shortLabel: "05 Audience Polls",
      title: "Audience Companion Polls & Q&A",
      src: "assets/screenshots/audience-poll-and-questions.png",
      alt: "Audience view displaying live polls and upvotable questions.",
      caption: "Lightweight audience companion for instant poll voting and upvoted Q&A.",
      hotspots: [
        { x: 46, y: 36, label: "Real-Time Poll Tallies", detail: "Votes persist in D1 and update across connected viewers immediately." },
        { x: 52, y: 70, label: "Upvoted Q&A Queue", detail: "Best student and audience questions rise naturally to the top." },
      ],
    },
    {
      id: "captions",
      shortLabel: "06 Live Captions",
      title: "Accessible Live Captions & Transcript",
      src: "assets/screenshots/audience-captions.png",
      alt: "Audience companion showing live accessible transcript captions.",
      caption: "Real-time captions keep lectures, town halls, and livestreams inclusive.",
      hotspots: [
        { x: 48, y: 40, label: "Rolling Caption Stream", detail: "Clean high-contrast caption lines follow every speaker transition." },
        { x: 54, y: 74, label: "Saved Room Transcript", detail: "Captions persist in the room history for review during the session." },
      ],
    },
    {
      id: "enterprise",
      shortLabel: "07 Host Sign-In",
      title: "Unified Host Authentication",
      src: "assets/screenshots/presenter-auth-enterprise.png",
      alt: "Presenter sign-in screen gating host controls.",
      caption: "Presenters and teachers sign in seamlessly with their unified LikuLabs Account.",
      hotspots: [
        { x: 50, y: 44, label: "LikuLabs SSO Session", detail: "One account persists across Showoff, Apollo, CivicBrief, and www.likulabs.com." },
        { x: 50, y: 72, label: "Role-Separated Controls", detail: "Hosts control slide pacing & deck storage while audiences join friction-free." },
      ],
    },
  ];

  if (typeof window !== "undefined") {
    window.LIKULABS_SHOWOFF = { API_BASE, SIM_SLIDES, SCREENS };
  }

  function escapeHtml(s) {
    return String(s ?? "")
      .replace(/&/g, "&amp;")
      .replace(/</g, "&lt;")
      .replace(/>/g, "&gt;")
      .replace(/"/g, "&quot;");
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
    let activeScreen = 0;
    let activeHotspot = 0;
    let showSpeakerCue = false;
    let handRaised = false;
    let currentAuthState = { authenticated: false, user: null };
    const participantId = "p_" + Math.random().toString(36).slice(2, 10);

    const urlParams = new URLSearchParams(window.location.search || "");
    let activeRoomCode = (urlParams.get("room") || "DEMO01").trim().toUpperCase();
    let roomState = null;
    let ws = null;

    const auth = authApi ? authApi.createAuthClient() : null;
    if (auth) {
      auth.mountPanel(document.getElementById("panel-login"), {
        badgeEl: document.getElementById("menu-login-badge"),
        labelEl: document.getElementById("menu-login-label"),
      });
      auth.subscribe((st) => {
        currentAuthState = st;
        loadDecks();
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
      shell.style.filter = visionMode === "none" || visionMode === "standard" ? "none" : "url(#cvd-" + visionMode + ")";
      const badge = document.getElementById("menu-settings-badge");
      if (badge) {
        const cap = themePref.charAt(0).toUpperCase() + themePref.slice(1);
        badge.textContent = cap + " \u00B7 " + (isImmersive ? "Immersive" : "Window");
      }
      document.querySelectorAll("[data-theme-mode]").forEach((b) => b.classList.toggle("is-active", b.dataset.themeMode === themePref));
      document.querySelectorAll("[data-vision-mode]").forEach((b) => b.classList.toggle("is-active", b.dataset.visionMode === visionMode));
      try {
        window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
      } catch (_) {
        /* ignore */
      }
      if (authApi) authApi.writeSharedTheme({ themePref, visionMode });
    }

    /* Header menu & settings wiring */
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
    document.querySelectorAll("[data-theme-mode]").forEach((btn) => btn.addEventListener("click", (e) => { e.stopPropagation(); themePref = btn.dataset.themeMode || "pastel"; applyTheme(); }));
    document.querySelectorAll("[data-vision-mode]").forEach((btn) => btn.addEventListener("click", (e) => { e.stopPropagation(); visionMode = btn.dataset.visionMode || "standard"; applyTheme(); }));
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
    if (exitImmBtn) exitImmBtn.addEventListener("click", () => { isImmersive = false; shell.dataset.immersion = "window"; exitImmBtn.hidden = true; applyTheme(); });

    /* Workspace Tabs */
    document.querySelectorAll("[data-so-tab]").forEach((btn) => {
      btn.addEventListener("click", () => {
        const tab = btn.dataset.soTab;
        document.querySelectorAll("[data-so-tab]").forEach((b) => {
          const act = b.dataset.soTab === tab;
          b.classList.toggle("is-active", act);
          b.setAttribute("aria-selected", String(act));
        });
        document.querySelectorAll("[data-so-panel]").forEach((p) => { p.hidden = p.dataset.soPanel !== tab; });
      });
    });

    async function apiFetch(path, opts) {
      const res = await fetch(API_BASE + path, Object.assign({ credentials: "include" }, opts || {}));
      const data = await res.json().catch(() => ({}));
      return { ok: res.ok, status: res.status, data };
    }

    function connectWebSocket(code) {
      if (ws) {
        try { ws.close(); } catch (_) { /* ignore */ }
        ws = null;
      }
      if (typeof WebSocket !== "function") return;
      try {
        const wsUrl = API_BASE.replace(/^http/, "ws") + "/v1/rooms/" + encodeURIComponent(code) + "/ws";
        ws = new WebSocket(wsUrl);
        ws.addEventListener("open", () => {
          const b = document.getElementById("so-ws-badge");
          if (b) b.textContent = "\u25CF Live WebSocket";
        });
        ws.addEventListener("message", (evt) => {
          try {
            const msg = JSON.parse(evt.data);
            if (msg.viewers) {
              const p = document.getElementById("so-presence-badge");
              if (p) p.textContent = msg.viewers + " connected";
            }
            if (msg.type === "hands_updated" || msg.type === "reaction" || msg.type === "room_snapshot") {
              renderRealtime(msg);
            } else {
              loadRoom(activeRoomCode, false);
            }
          } catch (_) {
            /* ignore */
          }
        });
      } catch (_) {
        /* graceful fallback to HTTP polling/refresh */
      }
    }

    function renderRealtime(rt) {
      if (!rt) return;
      const rx = rt.reactions || {};
      document.querySelectorAll("[data-rx-count]").forEach((el) => {
        const emoji = el.dataset.rxCount;
        el.textContent = String(rx[emoji] || 0);
      });
      const hands = Array.isArray(rt.hands) ? rt.hands : [];
      const hsEl = document.getElementById("so-hands-summary");
      if (hsEl) {
        hsEl.textContent = hands.length ? "\u270B " + hands.length + " raised (" + hands.map((h) => h.displayName).slice(0, 3).join(", ") + ")" : "";
      }
      if (rt.viewers) {
        const p = document.getElementById("so-presence-badge");
        if (p) p.textContent = rt.viewers + " connected";
      }
    }

    function renderRoom() {
      if (!roomState || !roomState.room) return;
      const r = roomState.room;
      const slides = r.slides && r.slides.length ? r.slides : SIM_SLIDES;
      const idx = Math.max(0, Math.min(r.activeSlideIndex || 0, slides.length - 1));
      const slide = slides[idx];

      const pill = document.getElementById("so-live-pill");
      const meta = document.getElementById("so-room-meta");
      const badge = document.getElementById("sim-slide-badge");
      const kicker = document.getElementById("sim-slide-kicker");
      const title = document.getElementById("sim-slide-title");
      const body = document.getElementById("sim-slide-body");
      const cueBox = document.getElementById("sim-semantic-box");
      const streamBox = document.getElementById("so-stream-banner");

      if (pill) pill.textContent = "ROOM " + r.roomCode;
      if (meta) meta.textContent = r.title + " \u00B7 " + r.mode.toUpperCase() + " \u00B7 Host: " + r.hostName;
      if (badge) badge.textContent = "Slide " + (idx + 1) + " / " + slides.length;
      if (kicker) kicker.textContent = (r.subjectTag || r.mode).toUpperCase() + " \u00B7 BEAT 0" + (idx + 1);
      if (title) title.textContent = slide.title || "Untitled Slide";
      if (body) body.textContent = slide.subtitle || "";
      if (streamBox) {
        if (r.streamUrl) {
          streamBox.hidden = false;
          streamBox.innerHTML =
            '<p class="setting-label" style="margin:0 0 4px;">Livestream Feed Connected</p>' +
            '<a href="' + escapeHtml(r.streamUrl) + '" target="_blank" rel="noopener">' + escapeHtml(r.streamUrl) + " &rarr;</a>";
        } else {
          streamBox.hidden = true;
        }
      }
      if (cueBox) {
        cueBox.hidden = !showSpeakerCue;
        if (showSpeakerCue) {
          cueBox.innerHTML =
            '<p class="setting-label" style="margin:0 0 4px;">Presenter / Teacher Cue</p>' +
            '<p class="so-item-sub" style="margin:0;">' + escapeHtml(slide.cue || slide.notes || "Stay focused on audience questions for this beat.") + "</p>";
        }
      }

      /* Polls */
      const polls = roomState.polls || [];
      const pollQ = document.getElementById("so-poll-question");
      const pollList = document.getElementById("sim-poll-list");
      if (polls.length > 0 && pollList) {
        const poll = polls[0];
        if (pollQ) pollQ.textContent = "Live Poll: " + poll.question;
        const total = (poll.votes || []).reduce((a, b) => a + b, 0) || 1;
        pollList.innerHTML = (poll.options || [])
          .map((opt, i) => {
            const v = (poll.votes || [])[i] || 0;
            const pct = Math.round((v / total) * 100);
            return (
              '<button type="button" class="poll-option-btn" data-vote-poll="' +
              escapeHtml(poll.id) +
              '" data-vote-idx="' +
              i +
              '"><span>' +
              escapeHtml(opt) +
              '</span><span class="mono">' +
              pct +
              "% (" +
              v +
              ")</span></button>"
            );
          })
          .join("");
        pollList.querySelectorAll("[data-vote-poll]").forEach((btn) => {
          btn.addEventListener("click", async () => {
            await apiFetch(
              "/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/polls/" + encodeURIComponent(btn.dataset.votePoll) + "/vote",
              {
                method: "POST",
                headers: { "Content-Type": "application/json" },
                body: JSON.stringify({ optionIndex: Number(btn.dataset.voteIdx) }),
              }
            );
            loadRoom(activeRoomCode, false);
          });
        });
      } else if (pollList) {
        if (pollQ) pollQ.textContent = "No active poll in this room yet";
        pollList.innerHTML = "";
      }

      /* Questions */
      const qaEl = document.getElementById("so-qa-list");
      const qs = roomState.questions || [];
      if (qaEl) {
        qaEl.innerHTML = qs.length
          ? qs
              .slice(0, 6)
              .map(
                (q) =>
                  '<div class="so-item"><div><div class="so-item-title">' +
                  (q.status === "pinned" ? "\uD83D\uDCCC " : "") +
                  escapeHtml(q.body) +
                  '</div><div class="so-item-sub">' +
                  escapeHtml(q.author_name) +
                  '</div></div><button type="button" class="btn btn-secondary btn-sm mono" data-up-q="' +
                  escapeHtml(q.id) +
                  '">\u25B2 ' +
                  escapeHtml(q.upvotes) +
                  "</button></div>"
              )
              .join("")
          : '<p class="so-item-sub" style="margin:0;">No audience questions yet &mdash; ask the first one below.</p>';
        qaEl.querySelectorAll("[data-up-q]").forEach((btn) => {
          btn.addEventListener("click", async () => {
            await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/questions/" + encodeURIComponent(btn.dataset.upQ) + "/upvote", {
              method: "POST",
            });
            loadRoom(activeRoomCode, false);
          });
        });
      }

      /* Captions */
      const caps = roomState.captions || [];
      const capBar = document.getElementById("sim-caption-bar");
      const txEl = document.getElementById("sim-transcript");
      if (capBar) {
        const latest = caps[caps.length - 1];
        capBar.textContent = latest ? "Live Caption (" + latest.speaker_name + "): " + latest.text : "Live Caption: Ready for live speech or host caption lines.";
      }
      if (txEl) {
        txEl.innerHTML = caps
          .slice(-4)
          .map((c) => "<div><strong>" + escapeHtml(c.speaker_name) + ":</strong> " + escapeHtml(c.text) + "</div>")
          .join("");
      }

      renderRealtime(roomState.realtime);
    }

    async function loadRoom(code, reconnectWs) {
      activeRoomCode = String(code || "DEMO01").trim().toUpperCase();
      const inp = document.getElementById("so-room-code-input");
      if (inp) inp.value = activeRoomCode;
      const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode));
      if (!res.ok) {
        const meta = document.getElementById("so-room-meta");
        if (meta) meta.textContent = "Room " + activeRoomCode + " not found — try DEMO01 or CLASS1.";
        return;
      }
      roomState = res.data;
      renderRoom();
      if (reconnectWs) connectWebSocket(activeRoomCode);
    }

    async function loadDecks() {
      const list = document.getElementById("so-decks-list");
      if (!list) return;
      const res = await apiFetch("/v1/decks");
      if (!res.ok) return;
      const decks = res.data.decks || [];
      list.innerHTML = decks
        .map(
          (d) =>
            '<div class="so-item"><div><div class="so-item-title">' +
            escapeHtml(d.title) +
            '</div><div class="so-item-sub">' +
            escapeHtml(d.mode.toUpperCase()) +
            " \u00B7 " +
            escapeHtml(d.subject_tag) +
            " \u00B7 " +
            (d.slides ? d.slides.length : 0) +
            " slides \u00B7 by " +
            escapeHtml(d.owner_name) +
            '</div></div><button type="button" class="btn btn-primary btn-sm" data-launch-deck="' +
            escapeHtml(d.id) +
            '">Go Live</button></div>'
        )
        .join("");
      list.querySelectorAll("[data-launch-deck]").forEach((btn) => {
        btn.addEventListener("click", async () => {
          if (!currentAuthState.authenticated) {
            if (menuBtn) menuBtn.click();
            const lt = document.querySelector('[data-menu-panel="login"]');
            if (lt) lt.click();
            return;
          }
          const r = await apiFetch("/v1/rooms", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ deckId: btn.dataset.launchDeck }),
          });
          if (r.ok && r.data.roomCode) {
            await loadRoom(r.data.roomCode, true);
            await loadActiveRooms();
            const liveTab = document.querySelector('[data-so-tab="live"]');
            if (liveTab) liveTab.click();
          }
        });
      });
    }

    async function loadActiveRooms() {
      const list = document.getElementById("so-rooms-list");
      if (!list) return;
      const res = await apiFetch("/v1/rooms");
      if (!res.ok) return;
      const rooms = res.data.rooms || [];
      list.innerHTML = rooms
        .map(
          (r) =>
            '<div class="so-item"><div><div class="so-item-title">' +
            escapeHtml(r.title) +
            '</div><div class="so-item-sub mono">' +
            escapeHtml(r.room_code) +
            " \u00B7 " +
            escapeHtml(r.mode.toUpperCase()) +
            " \u00B7 Host: " +
            escapeHtml(r.host_name) +
            '</div></div><button type="button" class="btn btn-secondary btn-sm" data-join-code="' +
            escapeHtml(r.room_code) +
            '">Enter Room</button></div>'
        )
        .join("");
      list.querySelectorAll("[data-join-code]").forEach((btn) => {
        btn.addEventListener("click", () => {
          loadRoom(btn.dataset.joinCode, true);
          const liveTab = document.querySelector('[data-so-tab="live"]');
          if (liveTab) liveTab.click();
        });
      });
    }

    /* Controls wiring */
    const joinForm = document.getElementById("so-join-form");
    if (joinForm) {
      joinForm.addEventListener("submit", (e) => {
        e.preventDefault();
        const code = document.getElementById("so-room-code-input").value.trim().toUpperCase();
        if (code) loadRoom(code, true);
      });
    }
    const quickClass = document.getElementById("so-quick-class-btn");
    if (quickClass) quickClass.addEventListener("click", () => loadRoom("CLASS1", true));
    const copyLinkBtn = document.getElementById("so-copy-link-btn");
    if (copyLinkBtn) {
      copyLinkBtn.addEventListener("click", () => {
        const shareUrl = window.location.origin + "/?room=" + encodeURIComponent(activeRoomCode);
        if (navigator.clipboard && navigator.clipboard.writeText) navigator.clipboard.writeText(shareUrl);
        copyLinkBtn.textContent = "Copied ?room=" + activeRoomCode;
        setTimeout(() => { copyLinkBtn.textContent = "Copy Invite Link"; }, 1800);
      });
    }

    async function stepSlide(delta) {
      if (!roomState || !roomState.room) return;
      const len = (roomState.room.slides || []).length || 1;
      const next = ((roomState.room.activeSlideIndex + delta) % len + len) % len;
      const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/slide", {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify({ slideIndex: next }),
      });
      if (res.ok) loadRoom(activeRoomCode, false);
    }

    const prevBtn = document.getElementById("sim-prev-btn");
    const nextBtn = document.getElementById("sim-next-btn");
    const analyzeBtn = document.getElementById("sim-analyze-btn");
    if (prevBtn) prevBtn.addEventListener("click", () => stepSlide(-1));
    if (nextBtn) nextBtn.addEventListener("click", () => stepSlide(1));
    if (analyzeBtn) {
      analyzeBtn.addEventListener("click", () => {
        showSpeakerCue = !showSpeakerCue;
        renderRoom();
      });
    }

    const handBtn = document.getElementById("so-hand-btn");
    if (handBtn) {
      handBtn.addEventListener("click", async () => {
        handRaised = !handRaised;
        handBtn.setAttribute("aria-pressed", String(handRaised));
        handBtn.textContent = handRaised ? "\u270B Lower Hand" : "\u270B Raise Hand";
        const displayName =
          currentAuthState.authenticated && currentAuthState.user
            ? currentAuthState.user.displayName
            : "Student / Guest";
        const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/hands", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ participantId, displayName, raised: handRaised }),
        });
        if (res.ok) renderRealtime(res.data);
      });
    }

    document.querySelectorAll("[data-rx]").forEach((btn) => {
      btn.addEventListener("click", async () => {
        const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/reactions", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ emoji: btn.dataset.rx }),
        });
        if (res.ok) renderRealtime(res.data);
      });
    });

    const qaForm = document.getElementById("so-qa-form");
    if (qaForm) {
      qaForm.addEventListener("submit", async (e) => {
        e.preventDefault();
        const inp = document.getElementById("so-qa-input");
        const body = inp ? inp.value.trim() : "";
        if (!body) return;
        const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/questions", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ body }),
        });
        if (res.ok) {
          inp.value = "";
          loadRoom(activeRoomCode, false);
        }
      });
    }

    const capForm = document.getElementById("sim-caption-form");
    if (capForm) {
      capForm.addEventListener("submit", async (e) => {
        e.preventDefault();
        const inp = document.getElementById("sim-caption-input");
        const text = inp ? inp.value.trim() : "";
        if (!text) return;
        const res = await apiFetch("/v1/rooms/" + encodeURIComponent(activeRoomCode) + "/captions", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ text }),
        });
        if (res.ok) {
          inp.value = "";
          loadRoom(activeRoomCode, false);
        }
      });
    }

    /* Create Deck / Lesson & Launch Live Room */
    const deckForm = document.getElementById("so-deck-form");
    if (deckForm) {
      deckForm.addEventListener("submit", async (e) => {
        e.preventDefault();
        const fb = document.getElementById("so-deck-feedback");
        if (!currentAuthState.authenticated) {
          if (fb) fb.textContent = "Sign in via LikuLabs \u25BE -> Login to create and host decks/lessons.";
          return;
        }
        const rawLines = document.getElementById("so-deck-slides").value.split(/\r?\n/).map((l) => l.trim()).filter(Boolean);
        const slides = rawLines.map((line) => {
          const parts = line.split("|");
          return { title: parts[0].trim(), subtitle: (parts[1] || "").trim(), cue: "Focus on live audience questions." };
        });
        const payload = {
          title: document.getElementById("so-deck-title").value.trim(),
          mode: document.getElementById("so-deck-mode").value,
          subjectTag: document.getElementById("so-deck-tag").value.trim() || "General",
          streamUrl: document.getElementById("so-deck-stream").value.trim() || null,
          slides,
        };
        const created = await apiFetch("/v1/decks", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify(payload),
        });
        if (!created.ok) {
          if (fb) fb.textContent = created.data.error || "Could not create deck.";
          return;
        }
        const launched = await apiFetch("/v1/rooms", {
          method: "POST",
          headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ deckId: created.data.id }),
        });
        deckForm.reset();
        if (launched.ok && launched.data.roomCode) {
          if (fb) fb.textContent = "Room " + launched.data.roomCode + " is live!";
          await loadDecks();
          await loadActiveRooms();
          await loadRoom(launched.data.roomCode, true);
          const liveTab = document.querySelector('[data-so-tab="live"]');
          if (liveTab) liveTab.click();
        }
      });
    }

    /* Reference Gallery + Lightbox */
    function renderGallery() {
      const tabsEl = document.getElementById("showoff-gallery-tabs");
      const stageEl = document.getElementById("showoff-gallery-stage");
      const inspEl = document.getElementById("showoff-gallery-inspector");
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
        '</div><h3 class="detail-card-title">' + hs.label + '</h3><p class="detail-card-copy" style="margin-top:4px;">' + hs.detail + '</p></div><span class="app-pill">' + scr.shortLabel + " \u00B7 " + (activeScreen + 1) + "/7</span>";
      tabsEl.querySelectorAll("[data-screen-idx]").forEach((b) => b.addEventListener("click", () => { activeScreen = Number(b.dataset.screenIdx); activeHotspot = 0; renderGallery(); }));
      stageEl.querySelectorAll("[data-hs-idx]").forEach((b) => b.addEventListener("click", () => { activeHotspot = Number(b.dataset.hsIdx); renderGallery(); }));
      inspEl.querySelectorAll("[data-hs-idx]").forEach((b) => b.addEventListener("click", () => { activeHotspot = Number(b.dataset.hsIdx); renderGallery(); }));
    }
    const lb = document.getElementById("interface-lightbox");
    function openLightbox(idx) {
      activeScreen = ((idx % SCREENS.length) + SCREENS.length) % SCREENS.length;
      const scr = SCREENS[activeScreen];
      document.getElementById("lightbox-kicker").textContent = scr.shortLabel + " \u00B7 " + (activeScreen + 1) + " / 7";
      document.getElementById("lightbox-title").textContent = scr.title;
      const img = document.getElementById("lightbox-img");
      img.src = scr.src;
      img.alt = scr.alt;
      document.getElementById("lightbox-caption").textContent = scr.caption;
      if (lb) lb.hidden = false;
    }
    const expBtn = document.getElementById("showoff-expand-btn");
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
    loadRoom(activeRoomCode, true);
    loadDecks();
    loadActiveRooms();
  }

  if (typeof document !== "undefined") {
    if (document.readyState === "loading") {
      document.addEventListener("DOMContentLoaded", boot);
    } else {
      boot();
    }
  }
})();
