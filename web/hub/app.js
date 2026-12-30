/* ==========================================================================
   LikuLabs — Company Hub Interactive Controller
   Zero build step, zero external dependencies, zero trackers.
   Includes:
   - Real 4-stem synchronized Web Audio playback (genuine Apollo FluidSynth render)
   - Interactive 7-screen Apollo Interface Explorer with hotspots & lightbox
   - Live Showoff (showoff.likulabs.com) & CivicBrief (civicbrief.likulabs.com) previews
   - Unified LikuLabs cross-subdomain Account & Theme Sync (auth.js)
   ========================================================================== */
(function () {
  "use strict";

  const STORAGE_KEY_THEME = "likulabs_hub_theme_v1";
  const DEFAULT_MANIFEST_URL = "https://api.likulabs.com/v1/manifest";
  const DEFAULT_CORE_DOWNLOAD_URL = "https://api.likulabs.com/v1/downloads/core";
  const LOOP_BPM = 84;
  const LOOP_BARS = 4;
  const LOOP_DURATION_SEC = (LOOP_BARS * 4 * 60) / LOOP_BPM; /* 11.428571s exact */

  const APPS = [
    {
      id: "studio",
      name: "LikuLabs",
      shortLabel: "LikuLabs",
      tagline: "Independent Creative Software",
      status: "Studio Hub",
      statusGlyph: "\u25C6",
      domain: "www.likulabs.com",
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
        "LikuLabs builds focused, craft-driven applications spanning local-first music production, hands-free presenting, and calm civic clarity. Explore any application card below or glide across the Liquid Glass switcher above."
    },
    {
      id: "apollo",
      name: "Apollo",
      shortLabel: "Apollo",
      tagline: "Local-First Neural DAW",
      cardSummary:
        "Native Windows DAW with 16-pad stem chopping, multi-engine synths, local AI stems, and live community radio.",
      cardPreviews: [
        { src: "assets/apollo/01-arrange-workspace.png", label: "Arrange & Producer Agent" },
        { src: "assets/apollo/02-mixer-console.png", label: "Pro Studio Mixer" },
        { src: "assets/apollo/04-stem-studio-chopper.png", label: "16-Pad Stem Chopper" },
        { src: "assets/apollo/05-synth-fx-rack.png", label: "5-Engine Synth & FX" },
        { src: "assets/previews/apollo-radio-charts.png", label: "Apollo Radio & Charts" }
      ],
      status: "Live \u00B7 v1.0.1",
      statusGlyph: "\u25CF",
      domain: "apollo.likulabs.com",
      subdomainUrl: "https://apollo.likulabs.com",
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
        "Native C++/JUCE studio architecture combining multi-track Arrange & Mixer, 16-Pad Live Sampler, a 5-engine synth suite, local Gemma 4 Producer Agent, and on-device ACE-Step neural stems \u2014 audition real Apollo stems and inspect the studio below.",
      primaryCta: { label: "Visit apollo.likulabs.com \u2192", href: "https://apollo.likulabs.com" },
      secondaryCta: { label: "Download Core (Free \u00B7 163 MB)", href: DEFAULT_CORE_DOWNLOAD_URL, id: "apollo-core-cta" }
    },
    {
      id: "showoff",
      name: "Showoff",
      shortLabel: "Showoff",
      tagline: "Look ma, no clickers.",
      cardSummary:
        "Keynote deck studio with PowerPoint import, 3-window Speaker View, hands-free gestures, and live audience AI Q&A.",
      cardPreviews: [
        { src: "assets/previews/presenter-builder-overview.png", label: "3-Window Speaker View" },
        { src: "assets/previews/showoff-dual-studio.png", label: "Keynote Deck Studio" },
        { src: "assets/previews/audience-poll-and-questions.png", label: "Audience Polls & AI Q&A" }
      ],
      status: "Live Subdomain",
      statusGlyph: "\u25A3",
      domain: "showoff.likulabs.com",
      subdomainUrl: "https://showoff.likulabs.com",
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
        "Presentation-first workspace combining a calm builder stage, semantic slide parsing, deck authoring, hands-free cueing, and an interactive audience companion for polls, Q&A, and live captions.",
      primaryCta: { label: "Open showoff.likulabs.com \u2192", href: "https://showoff.likulabs.com" },
      secondaryCta: { label: "Step Through Flow", action: "focus-showoff-stage" }
    },
    {
      id: "civicbrief",
      name: "CivicBrief",
      shortLabel: "CivicBrief",
      tagline: "CivicPulse \u00B7 Calm Civic Clarity",
      cardSummary:
        "Map-first civic intelligence across 176 California cities & 35 counties with live Legistar agendas and cited AI.",
      cardPreviews: [
        { src: "assets/previews/civicbrief-map-hub.png", label: "California Map-First Hub" },
        { src: "assets/previews/civicbrief-311-boundary.png", label: "311 Reports & Boundary" },
        { src: "assets/previews/benefit-passport-los-altos.png", label: "Benefits & Rent Screening" }
      ],
      status: "Live Subdomain",
      statusGlyph: "\u25D0",
      domain: "civicbrief.likulabs.com",
      subdomainUrl: "https://civicbrief.likulabs.com",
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
        "Powered by CivicPulse across 176 California cities and 35 counties \u2014 uniting map-first municipal agendas, autonomous Cloudflare updates, anonymous multi-benefit & rent-protection screening, and EXIF-scrubbed 311 civic notes.",
      primaryCta: { label: "Open civicbrief.likulabs.com \u2192", href: "https://civicbrief.likulabs.com" },
      secondaryCta: { label: "Inspect Brief Lenses", action: "focus-civic-stage" }
    }
  ];

  const APOLLO_STEM_CONFIG = [
    {
      key: "drums",
      label: "Studio Acoustic Drums",
      url: "assets/audio/apollo-drums.mp3?v=20261227b",
      pattern: [82, 68, 84, 63, 81, 73, 77, 66, 81, 77, 76, 62, 83, 69, 87, 95]
    },
    {
      key: "bass",
      label: "Electric Fingered Bass",
      url: "assets/audio/apollo-bass.mp3?v=20261227b",
      pattern: [86, 71, 76, 67, 95, 80, 67, 70, 92, 68, 65, 71, 95, 82, 74, 74]
    },
    {
      key: "keys",
      label: "Rhodes Mk1 Keys",
      url: "assets/audio/apollo-keys.mp3?v=20261227b",
      pattern: [63, 32, 67, 95, 66, 41, 87, 94, 85, 67, 37, 86, 56, 33, 66, 94]
    },
    {
      key: "lead",
      label: "Warm Strings & Pad",
      url: "assets/audio/apollo-lead.mp3?v=20261227b",
      pattern: [20, 95, 33, 55, 31, 79, 76, 57, 32, 81, 54, 70, 53, 20, 63, 52]
    }
  ];

  const APOLLO_SCREENS = [
    {
      id: "arrange",
      shortLabel: "01 Arrange",
      title: "Apollo Desktop Studio Arrange Workspace",
      src: "assets/apollo/01-arrange-workspace.png",
      alt: "Apollo Desktop Arrange view showing transport at 84 BPM, Producer Agent sidebar, five color-coded MIDI tracks plus Neural Brass stem, and bottom Analog synth strip.",
      caption:
        "Full native C++/JUCE Arrange workspace at 84 BPM with Producer Agent sidebar, multi-track MIDI & Neural Stem arrangement lanes, Master WAV/Follow toggles, and the live bottom Analog Synth Strip.",
      hotspots: [
        {
          x: 13,
          y: 44,
          label: "Producer Agent Sidebar",
          detail: "Describe a groove, iterate with natural-language refinements, switch between local Gemma 4 or BYOK models, and trigger New Variation or Use in Composer in one click."
        },
        {
          x: 64,
          y: 44,
          label: "Multi-Track MIDI + Neural Stem Lanes",
          detail: "Color-coded instrument lanes for Drums, Bass, Rhodes Mk1, Strings, Analog Pad, and rendered Neural Brass audio stems — all locked to bar-grid sections."
        },
        {
          x: 48,
          y: 90,
          label: "Inline Analog Synth Strip",
          detail: "Shape Tone, Bite, Drive, Attack, Release, Glide, Breath, and Space directly below the timeline without leaving Arrange view."
        }
      ]
    },
    {
      id: "mixer",
      shortLabel: "02 Mixer",
      title: "Pro Studio Mixer Console (Live Mix)",
      src: "assets/apollo/02-mixer-console.png",
      alt: "Apollo Pro Studio Mixer open in Live Mix mode showing five MIDI channel strips, Neural Brass audio strip, AUX reverb/delay returns, and Master Bus metering.",
      caption:
        "Docked Pro Studio Mixer in Live Mix mode with per-track faders, PAN/WID/REV/DLY sends, Mute & Solo toggles, RET A Reverb / RET B Delay aux returns, and Master Bus metering.",
      hotspots: [
        {
          x: 38,
          y: 77,
          label: "Per-Track Live Mix Strips",
          detail: "Dedicated volume faders, stereo pan/width controls, reverb/delay sends, and instant Mute/Solo buttons across every MIDI and neural audio channel."
        },
        {
          x: 91,
          y: 77,
          label: "Aux Returns & Master Bus",
          detail: "Shared RET A Reverb and RET B Delay buses feed directly into the Master stereo meter with peak headroom monitoring."
        }
      ]
    },
    {
      id: "pianoroll",
      shortLabel: "03 Piano Roll",
      title: "Piano Roll & Multi-Track MIDI Editor",
      src: "assets/apollo/03-piano-roll-midi.png",
      alt: "Apollo Piano Roll editing Studio Rhodes Mk1 Keys with octave keys, MIDI chord blocks, multi-track Ghost Notes overlay, and 16 Pads toggle.",
      caption:
        "Piano Roll & MIDI Editor on Studio Rhodes Mk1 (Keys) featuring labeled octave keys, 1/8 grid snap, multi-track Ghost Notes overlay, and quick 16 Pads handoff.",
      hotspots: [
        {
          x: 56,
          y: 48,
          label: "Chord Voicings & Ghost Notes",
          detail: "Edit Neo-Soul chord voicings and melodies against faint Ghost Notes from companion bass and string tracks to keep harmony tight."
        },
        {
          x: 84,
          y: 16,
          label: "Grid Snap & 16-Pad Handoff",
          detail: "Switch snap resolution, lock Follow playhead, or hand patterns directly to the 16-Pad sampler without breaking flow."
        }
      ]
    },
    {
      id: "chopper",
      shortLabel: "04 Stem Chopper",
      title: "Neural Stem Studio & 16-Pad Stem Chopper",
      src: "assets/apollo/04-stem-studio-chopper.png",
      alt: "Apollo Neural Stem Studio displaying the Neural Brass waveform sliced into 16 numbered chop regions with LUFS readout and GAIN/NORM/HPF/LPF/Z-Snap controls.",
      caption:
        "Neural Stem Studio & 16-Pad Chopper displaying the Neural Brass waveform sliced into 16 numbered regions with LUFS metering, zero-crossing Z-Snap loop boundaries, and one-click -> 16 Pads slicing.",
      hotspots: [
        {
          x: 58,
          y: 46,
          label: "16 Numbered Chop Slices",
          detail: "Inspect transient markers across the stereo waveform with live LUFS and peak loudness telemetry right in the stem header."
        },
        {
          x: 90,
          y: 18,
          label: "One-Click -> 16 Pads",
          detail: "Send all 16 zero-crossing stem chops straight onto Apollo's MPC-style performance pads for immediate live resampling."
        },
        {
          x: 52,
          y: 88,
          label: "NORM -16, Filters & Z-Snap",
          detail: "Normalize loudness to -16 LUFS, carve low/high-pass filters, and snap loop endpoints to clean zero crossings."
        }
      ]
    },
    {
      id: "synthfx",
      shortLabel: "05 Synth & FX",
      title: "Multi-Engine Synth Suite & Master FX Chain Rack",
      src: "assets/apollo/05-synth-fx-rack.png",
      alt: "Apollo Multi-Engine Synth Suite paired with docked Master Bus FX Chain Rack showing EQ, Comp, Limiter inserts and real-time atomic DSP EQ Curve Inspector.",
      caption:
        "Built-in Multi-Engine Synth Suite (Basic, Analog, FM-Tine, Pluck, Drums, Ensemble) paired with the docked Master Bus FX Chain Rack (EQ -> Comp -> Limiter) and real-time atomic DSP EQ Curve Inspector.",
      hotspots: [
        {
          x: 50,
          y: 52,
          label: "6-Engine Built-In Synth Suite",
          detail: "Switch between Basic, Analog, FM-Tine, Pluck, Drums, and Ensemble engines with immediate tactile macro knobs."
        },
        {
          x: 50,
          y: 73,
          label: "Live Master FX Insert Chain",
          detail: "Chain EQ -> Comp -> Limiter across Master, Drums, Bass, or Melodic buses with per-slot bypass and drag-reorderable routing."
        },
        {
          x: 68,
          y: 89,
          label: "Atomic DSP EQ Curve Inspector",
          detail: "Visualizes real-time frequency response while you dial low/mid/high gain and crossover frequencies."
        }
      ]
    },
    {
      id: "settings",
      shortLabel: "06 Licensing",
      title: "Producer Agent Settings: License, Updater & BYOK",
      src: "assets/apollo/06-settings-license-updater.png",
      alt: "Apollo Producer Agent Settings displaying Pro license activation, 3-PC seat management with 30-day offline grace, SHA-256 auto-updater, and BYOK slots.",
      caption:
        "Apollo Producer Agent Settings (Providers & Auth) showing Pro/Founder key activation, 3-PC seat management with 30-day offline grace, built-in SHA-256 auto-updater, and OS Credential Manager BYOK slots.",
      hotspots: [
        {
          x: 50,
          y: 34,
          label: "Offline-First 3-PC Licensing",
          detail: "Activate or deactivate seats directly inside Apollo with an automatic 30-day offline grace window and zero always-online DRM."
        },
        {
          x: 50,
          y: 66,
          label: "SHA-256 Verified Auto-Updater",
          detail: "Checks https://api.likulabs.com/v1/manifest and verifies every installer SHA-256 digest before installing."
        }
      ]
    },
    {
      id: "gpu",
      shortLabel: "07 Local GPU",
      title: "Local GPU (ACE-Step) Neural Stems & VRAM Controls",
      src: "assets/apollo/07-neural-gpu-settings.png",
      alt: "Apollo Local GPU ACE-Step configuration card showing Connected ace-step-v1 Apache-2.0 badge, Start GPU, Free VRAM, Stop, and 7 min VRAM Idle Offload timer.",
      caption:
        "On-device Local GPU (ACE-Step v1 Apache-2.0) Neural Stem configuration with live connection status, Start GPU / Free VRAM / Stop lifecycle buttons, and automatic VRAM Idle Offload timer.",
      hotspots: [
        {
          x: 50,
          y: 42,
          label: "On-Device ACE-Step v1 Sidecar",
          detail: "Runs locally on NVIDIA RTX GPUs (Apache-2.0 weights) with one-click Start GPU, Free VRAM, and Stop controls."
        },
        {
          x: 50,
          y: 74,
          label: "Automatic VRAM Idle Offload",
          detail: "Automatically releases GPU memory after your chosen idle window so Apollo stays considerate of other creative apps."
        }
      ]
    }
  ];

  const SHOWOFF_BEATS = [
    {
      code: "01",
      title: "Keynote Deck Studio",
      summary: "Build slides inline with 6 visual themes, 8 layouts, pure-SVG charts, AI outlining, and direct PowerPoint (.pptx), PDF, or Keynote import.",
      meta: "showoff.likulabs.com",
      previewSrc: "assets/previews/showoff-dual-studio.png",
      previewCaption: "Showoff Keynote Deck Studio with slide filmstrip, inline editing, theme picker, and typography controls."
    },
    {
      code: "02",
      title: "3-Window Speaker View & Gestures",
      summary: "Hold Peace to expand Slides, Private Notes, and Live Q&A simultaneously \u2014 raise 1, 2, or 3 fingers to focus a window, swipe to pace slides, and summon Q&A/Poll LEDs with 100% local in-browser hand tracking.",
      meta: "Smart Privacy Split",
      previewSrc: "assets/previews/presenter-builder-overview.png",
      previewCaption: "3-Window Speaker View with 21-landmark local hand gestures, passive notification LEDs, and Clean Broadcast Output."
    },
    {
      code: "03",
      title: "Audience Companion & AI Q&A",
      summary: "Attendees join via anonymous 6-character room codes or QR to follow slides live, vote in polls, raise hands, and ask Subject AI or escalate questions directly to the stage.",
      meta: "Dedicated Subdomain",
      previewSrc: "assets/previews/audience-poll-and-questions.png",
      previewCaption: "Live audience companion synchronized via WebSockets with polls, Q&A, reactions, and Subject AI."
    }
  ];

  const CIVIC_LENSES = {
    brief: {
      label: "California Map-First Hub",
      glyph: "\u25CF",
      headline: "Map-first civic intelligence across 176 California cities and 35 counties.",
      note: "Filter counties and cities hierarchically, track official council agendas and budgets refreshed via autonomous Cloudflare workflows, and ask the cited Civic AI Advisor.",
      previewSrc: "assets/previews/civicbrief-map-hub.png",
      previewCaption: "CivicBrief map-first workspace across 176 California cities with cascading county/city switcher and official links."
    },
    signals: {
      label: "Benefits & Rent Protection",
      glyph: "\u25C6",
      headline: "Browser-local multi-benefit screening and 13 California local Rent Stabilization Ordinances.",
      note: "Calculates preliminary assistance matches anonymously in your browser with official municipal Rent Board pointers and zero ad tracking.",
      previewSrc: "assets/previews/benefit-passport-los-altos.png",
      previewCaption: "Anonymous presumptive eligibility passport and California local rent stabilization coverage."
    },
    preview: {
      label: "311 Notes & Spatial Boundary",
      glyph: "\u25D0",
      headline: "EXIF-scrubbed civic incident notes paired with approximate municipal boundary inspection.",
      note: "Uploaded civic photos are stripped of GPS and camera EXIF metadata client-side, keeping personal civic notes strictly separate from official public records.",
      previewSrc: "assets/previews/civicbrief-311-boundary.png",
      previewCaption: "CivicBrief 311 workspace with client-side EXIF scrubbing and spatial boundary context."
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

  /* Export deterministic state & helpers for test_hub.mjs */
  const hubApi = {
    APPS,
    APOLLO_STEM_CONFIG,
    APOLLO_SCREENS,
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
    const menuLoginLabel = document.getElementById("menu-login-label");
    const menuLoginBadge = document.getElementById("menu-login-badge");
    const menuImmersiveBtn = document.getElementById("menu-immersive-btn");
    const menuImmersiveLabel = document.getElementById("menu-immersive-label");
    const menuImmersiveBadge = document.getElementById("menu-immersive-badge");
    const panelLogin = document.getElementById("panel-login");
    const btnExitImmersive = document.getElementById("btn-exit-immersive");
    const btnWindow = document.getElementById("btn-mode-window");
    const btnImmersive = document.getElementById("btn-mode-immersive");
    const toggleReducedTransparency = document.getElementById("toggle-reduced-transparency");
    const toggleReducedMotion = document.getElementById("toggle-reduced-motion");

    const lightboxBackdrop = document.getElementById("interface-lightbox");
    const lightboxKicker = document.getElementById("lightbox-kicker");
    const lightboxTitle = document.getElementById("lightbox-title");
    const lightboxImg = document.getElementById("lightbox-img");
    const lightboxCaption = document.getElementById("lightbox-caption");
    const lightboxPrev = document.getElementById("lightbox-prev");
    const lightboxNext = document.getElementById("lightbox-next");
    const lightboxClose = document.getElementById("lightbox-close");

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
    let themePref =
      window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.readSharedTheme === "function"
        ? window.LIKULABS_AUTH.readSharedTheme("pastel")
        : "pastel";
    let isImmersive = false;
    let reducedMotion = Boolean(systemReducedMotionQuery && systemReducedMotionQuery.matches);
    let reducedTransparency = Boolean(
      systemReducedTransparencyQuery && systemReducedTransparencyQuery.matches
    );
    let cvdMode = "normal";
    let hintDismissed = false;
    let activeShowoffBeat = 0;
    let activeCivicLens = "brief";
    let activeApolloScreen = 0;
    let activeApolloHotspot = 0;
    const suitePreviewIndices = { apollo: 0, showoff: 0, civicbrief: 0 };
    const suitePreviewPaused = { apollo: false, showoff: false, civicbrief: false };
    let suiteRevolverTimer = null;
    let suiteRevolverTick = 0;

    const apolloMeta = {
      version: "v1.0.1",
      coreSize: "163 MB",
      modelPackSize: "12.7 GB",
      coreDownloadUrl: DEFAULT_CORE_DOWNLOAD_URL
    };

    /* ======================================================================
       Real 4-Stem Synchronized Web Audio Engine (Genuine Apollo FluidSynth MP3s)
       ====================================================================== */
    const stemState = {};
    APOLLO_STEM_CONFIG.forEach((cfg) => {
      stemState[cfg.key] = {
        key: cfg.key,
        label: cfg.label,
        url: cfg.url,
        pattern: cfg.pattern,
        active: true,
        solo: false
      };
    });

    const audioEngine = {
      ctx: null,
      buffers: {},
      sources: {},
      gains: {},
      analysers: {},
      freqData: {},
      loading: false,
      loaded: false,
      playing: false,
      error: "",
      startedAt: 0,
      pausedOffset: 0
    };

    function isStemAudible(key) {
      const anySolo = Object.values(stemState).some((s) => s.solo);
      if (anySolo) return Boolean(stemState[key] && stemState[key].solo);
      return Boolean(stemState[key] && stemState[key].active);
    }

    function applyAudioGains() {
      if (!audioEngine.ctx) return;
      const now = audioEngine.ctx.currentTime;
      const anySolo = Object.values(stemState).some((s) => s.solo);
      APOLLO_STEM_CONFIG.forEach((cfg) => {
        const gNode = audioEngine.gains[cfg.key];
        if (!gNode) return;
        const audible = isStemAudible(cfg.key);
        const target = audible ? (anySolo ? 1.15 : 0.95) : 0.0001;
        try {
          gNode.gain.cancelScheduledValues(now);
          gNode.gain.setTargetAtTime(target, now, 0.018);
        } catch (_) {
          gNode.gain.value = audible ? 0.95 : 0;
        }
      });
    }

    async function ensureAudioLoaded() {
      if (audioEngine.loaded) return true;
      if (audioEngine.loading) return false;
      const AudioCtx = window.AudioContext || window.webkitAudioContext;
      if (!AudioCtx) {
        audioEngine.error = "Web Audio API is unavailable in this browser.";
        updateAudioDomState();
        return false;
      }
      audioEngine.loading = true;
      audioEngine.error = "";
      updateAudioDomState();
      try {
        if (!audioEngine.ctx) {
          audioEngine.ctx = new AudioCtx();
        }
        if (audioEngine.ctx.state === "suspended") {
          await audioEngine.ctx.resume();
        }
        await Promise.all(
          APOLLO_STEM_CONFIG.map(async (cfg) => {
            const resp = await fetch(cfg.url);
            if (!resp.ok) throw new Error("Failed to load " + cfg.url);
            const arr = await resp.arrayBuffer();
            audioEngine.buffers[cfg.key] = await audioEngine.ctx.decodeAudioData(arr.slice(0));
          })
        );
        audioEngine.loaded = true;
        audioEngine.loading = false;
        return true;
      } catch (err) {
        audioEngine.loading = false;
        audioEngine.error = "Could not load Apollo stem audio. Click Play to retry.";
        updateAudioDomState();
        return false;
      }
    }

    function stopAudioNodes(saveOffset) {
      if (audioEngine.ctx && audioEngine.playing && saveOffset) {
        const elapsed = audioEngine.ctx.currentTime - audioEngine.startedAt;
        audioEngine.pausedOffset = ((elapsed % LOOP_DURATION_SEC) + LOOP_DURATION_SEC) % LOOP_DURATION_SEC;
      }
      APOLLO_STEM_CONFIG.forEach((cfg) => {
        const src = audioEngine.sources[cfg.key];
        if (src) {
          try {
            src.stop();
            src.disconnect();
          } catch (_) {
            /* already stopped */
          }
          delete audioEngine.sources[cfg.key];
        }
      });
      audioEngine.playing = false;
      updateAudioDomState();
    }

    async function startStemPlayback() {
      const ok = await ensureAudioLoaded();
      if (!ok || !audioEngine.ctx) return;
      if (audioEngine.ctx.state === "suspended") {
        await audioEngine.ctx.resume();
      }
      stopAudioNodes(false);

      const startTime = audioEngine.ctx.currentTime + 0.03;
      const offset = audioEngine.pausedOffset % LOOP_DURATION_SEC;
      const anySolo = Object.values(stemState).some((s) => s.solo);

      if (!audioEngine.masterComp && typeof audioEngine.ctx.createDynamicsCompressor === "function") {
        const comp = audioEngine.ctx.createDynamicsCompressor();
        comp.threshold.value = -10;
        comp.knee.value = 14;
        comp.ratio.value = 2.4;
        comp.attack.value = 0.008;
        comp.release.value = 0.18;
        comp.connect(audioEngine.ctx.destination);
        audioEngine.masterComp = comp;
      }
      const masterDest = audioEngine.masterComp || audioEngine.ctx.destination;

      APOLLO_STEM_CONFIG.forEach((cfg) => {
        const buf = audioEngine.buffers[cfg.key];
        if (!buf) return;
        const src = audioEngine.ctx.createBufferSource();
        src.buffer = buf;
        src.loop = true;
        src.loopStart = 0;
        src.loopEnd = Math.min(LOOP_DURATION_SEC, buf.duration);

        const gain = audioEngine.ctx.createGain();
        gain.gain.value = isStemAudible(cfg.key) ? (anySolo ? 1.15 : 0.98) : 0.0001;

        const analyser = audioEngine.ctx.createAnalyser();
        analyser.fftSize = 64;
        analyser.smoothingTimeConstant = 0.78;

        src.connect(gain);
        gain.connect(analyser);
        analyser.connect(masterDest);

        src.start(startTime, offset);
        audioEngine.sources[cfg.key] = src;
        audioEngine.gains[cfg.key] = gain;
        audioEngine.analysers[cfg.key] = analyser;
        audioEngine.freqData[cfg.key] = new Uint8Array(analyser.frequencyBinCount);
      });

      audioEngine.startedAt = startTime - offset;
      audioEngine.playing = true;
      updateAudioDomState();
    }

    function toggleStemPlayback() {
      if (audioEngine.playing) {
        stopAudioNodes(true);
      } else {
        startStemPlayback();
      }
    }

    function resetFullMix() {
      APOLLO_STEM_CONFIG.forEach((cfg) => {
        stemState[cfg.key].active = true;
        stemState[cfg.key].solo = false;
      });
      applyAudioGains();
      updateAudioDomState();
    }

    function updateAudioDomState() {
      const playBtn = document.getElementById("apollo-play-btn");
      const statusNote = document.getElementById("apollo-audio-status");
      if (playBtn) {
        if (audioEngine.loading) {
          playBtn.textContent = "Loading 4 Stems\u2026";
          playBtn.disabled = true;
        } else if (audioEngine.playing) {
          playBtn.textContent = "\u23F8 Pause Mix";
          playBtn.disabled = false;
        } else {
          playBtn.textContent = "\u25B6 Play 4-Stem Mix";
          playBtn.disabled = false;
        }
        playBtn.setAttribute("aria-pressed", String(audioEngine.playing));
      }
      if (statusNote) {
        if (audioEngine.error) {
          statusNote.textContent = audioEngine.error;
        } else if (audioEngine.playing) {
          const soloKeys = Object.values(stemState).filter((s) => s.solo).map((s) => s.label);
          statusNote.textContent = soloKeys.length
            ? "Soloing " + soloKeys.join(" + ") + " \u00B7 real Apollo FluidSynth stems"
            : "Playing synchronized 4-stem Apollo FluidSynth render (84 BPM \u00B7 Fm)";
        } else {
          statusNote.textContent =
            "Press Play or click any stem lane / S (Solo) to audition genuine Apollo FluidSynth stems.";
        }
      }

      const stemPalettes = [
        getPalette(APPS[1]),
        getPalette(APPS[0]),
        getPalette(APPS[2]),
        getPalette(APPS[3])
      ];
      const anySolo = Object.values(stemState).some((s) => s.solo);

      APOLLO_STEM_CONFIG.forEach((cfg, idx) => {
        const lane = stageContent.querySelector('[data-stem-lane="' + cfg.key + '"]');
        if (!lane) return;
        const sc = stemPalettes[idx];
        const st = stemState[cfg.key];
        const audible = isStemAudible(cfg.key);

        lane.style.background = audible ? sc.tint : "var(--surface-recessed)";
        lane.style.borderColor = audible ? sc.tintBorder : "var(--hairline)";

        const toggleBtn = lane.querySelector("[data-toggle-stem]");
        if (toggleBtn) toggleBtn.setAttribute("aria-pressed", String(audible));

        const check = lane.querySelector(".stem-check");
        if (check) {
          check.style.background = audible ? sc.inkSolid : "var(--hairline-strong)";
          check.textContent = st.solo ? "S" : audible ? "\u2713" : "\u00B7";
        }

        const stateEl = lane.querySelector(".stem-state");
        if (stateEl) {
          stateEl.textContent = st.solo
            ? "Soloed"
            : anySolo
              ? "Dimmed (Solo)"
              : st.active
                ? "Active in Mix"
                : "Muted";
        }

        const soloBtn = lane.querySelector("[data-solo-stem]");
        if (soloBtn) {
          soloBtn.classList.toggle("is-solo", st.solo);
          soloBtn.setAttribute("aria-pressed", String(st.solo));
        }

        if (!audioEngine.playing) {
          const bars = lane.querySelectorAll(".stem-bar");
          bars.forEach((bar, bIdx) => {
            const h = audible ? cfg.pattern[bIdx % cfg.pattern.length] : 16;
            bar.style.height = h + "%";
            bar.style.opacity = audible ? "0.82" : "0.20";
          });
        }
      });
    }

    function animateAudioMeters() {
      if (audioEngine.playing && audioEngine.ctx && activeIndex === 1) {
        const elapsed =
          (((audioEngine.ctx.currentTime - audioEngine.startedAt) % LOOP_DURATION_SEC) +
            LOOP_DURATION_SEC) %
          LOOP_DURATION_SEC;
        const pct = (elapsed / LOOP_DURATION_SEC) * 100;
        const fill = document.getElementById("apollo-progress-fill");
        const clock = document.getElementById("apollo-beat-clock");
        if (fill) fill.style.width = pct.toFixed(2) + "%";
        if (clock) {
          const totalBeats = (elapsed / LOOP_DURATION_SEC) * (LOOP_BARS * 4);
          const barNum = Math.floor(totalBeats / 4) + 1;
          const beatNum = Math.floor(totalBeats % 4) + 1;
          clock.textContent = "Bar " + barNum + " \u00B7 Beat " + beatNum;
        }

        APOLLO_STEM_CONFIG.forEach((cfg) => {
          const lane = stageContent.querySelector('[data-stem-lane="' + cfg.key + '"]');
          const analyser = audioEngine.analysers[cfg.key];
          const data = audioEngine.freqData[cfg.key];
          if (!lane || !analyser || !data) return;
          const audible = isStemAudible(cfg.key);
          const bars = lane.querySelectorAll(".stem-bar");
          if (!audible) {
            bars.forEach((bar) => {
              bar.style.height = "14%";
              bar.style.opacity = "0.18";
            });
            return;
          }
          if (reducedMotion) {
            bars.forEach((bar, bIdx) => {
              bar.style.height = cfg.pattern[bIdx % cfg.pattern.length] + "%";
              bar.style.opacity = "0.86";
            });
            return;
          }
          analyser.getByteFrequencyData(data);
          bars.forEach((bar, bIdx) => {
            const bin = data[Math.min(data.length - 1, Math.floor((bIdx / bars.length) * 18))] || 0;
            const base = cfg.pattern[bIdx % cfg.pattern.length] * 0.25;
            const live = Math.max(18, Math.min(98, Math.round(base + (bin / 255) * 82)));
            bar.style.height = live + "%";
            bar.style.opacity = "0.92";
          });
        });
      }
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
      animateAudioMeters();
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

    /* Lightbox Controls */
    function openLightbox(screenIdx) {
      if (!lightboxBackdrop) return;
      activeApolloScreen = ((screenIdx % APOLLO_SCREENS.length) + APOLLO_SCREENS.length) % APOLLO_SCREENS.length;
      const scr = APOLLO_SCREENS[activeApolloScreen];
      if (lightboxKicker) lightboxKicker.textContent = "Apollo Studio \u00B7 " + scr.shortLabel + " (" + (activeApolloScreen + 1) + "/" + APOLLO_SCREENS.length + ")";
      if (lightboxTitle) lightboxTitle.textContent = scr.title;
      if (lightboxImg) {
        lightboxImg.src = scr.src;
        lightboxImg.alt = scr.alt;
      }
      if (lightboxCaption) lightboxCaption.textContent = scr.caption;
      lightboxBackdrop.hidden = false;
    }

    function closeLightbox() {
      if (lightboxBackdrop) lightboxBackdrop.hidden = true;
    }

    if (lightboxClose) lightboxClose.addEventListener("click", closeLightbox);
    if (lightboxPrev) {
      lightboxPrev.addEventListener("click", () => {
        openLightbox(activeApolloScreen - 1);
        activeApolloHotspot = 0;
        if (activeIndex === 1) renderStage(APPS[1]);
      });
    }
    if (lightboxNext) {
      lightboxNext.addEventListener("click", () => {
        openLightbox(activeApolloScreen + 1);
        activeApolloHotspot = 0;
        if (activeIndex === 1) renderStage(APPS[1]);
      });
    }
    if (lightboxBackdrop) {
      lightboxBackdrop.addEventListener("click", (e) => {
        if (e.target === lightboxBackdrop) closeLightbox();
      });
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
      if (lightboxBackdrop && !lightboxBackdrop.hidden) {
        if (e.key === "Escape") {
          e.preventDefault();
          closeLightbox();
        } else if (e.key === "ArrowLeft") {
          e.preventDefault();
          openLightbox(activeApolloScreen - 1);
        } else if (e.key === "ArrowRight") {
          e.preventDefault();
          openLightbox(activeApolloScreen + 1);
        }
        return;
      }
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
        const seenSuiteIds = new Set();
        const uniqueSuiteApps = APPS.slice(1).filter((item) => {
          if (!item || !item.id || seenSuiteIds.has(item.id)) return false;
          seenSuiteIds.add(item.id);
          return true;
        });
        const cards = uniqueSuiteApps
          .map((item, offset) => {
            const p = getPalette(item);
            const statusText =
              item.id === "apollo" ? "Live \u00B7 " + apolloMeta.version : item.status;
            const previews = Array.isArray(item.cardPreviews) ? item.cardPreviews : [];
            const activeSlide =
              previews.length > 0 ? (suitePreviewIndices[item.id] || 0) % previews.length : 0;
            const slidesHtml = previews
              .map(
                (prev, sIdx) =>
                  '<img class="suite-card-slide' +
                  (sIdx === activeSlide ? " is-active" : "") +
                  '" src="' +
                  prev.src +
                  '" alt="' +
                  item.name +
                  " \u2014 " +
                  prev.label +
                  '" loading="' +
                  (sIdx === 0 ? "eager" : "lazy") +
                  '" />'
              )
              .join("");
            const pipsHtml =
              previews.length > 1
                ? '<span class="suite-card-pips" style="color:' +
                  p.ink +
                  ';" aria-hidden="true">' +
                  previews
                    .map(
                      (_, sIdx) =>
                        '<span class="suite-card-pip' +
                        (sIdx === activeSlide ? " is-active" : "") +
                        '"></span>'
                    )
                    .join("") +
                  "</span>"
                : "";
            const activeLabel = previews[activeSlide] ? previews[activeSlide].label : "";

            return (
              '<button type="button" data-jump-app="' +
              (offset + 1) +
              '" data-suite-card="' +
              item.id +
              '" class="stage-card suite-card">' +
              '<div class="suite-card-media" aria-hidden="true">' +
              slidesHtml +
              '<div class="suite-card-scrim"></div>' +
              "</div>" +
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
              '<span class="suite-card-top-right">' +
              pipsHtml +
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
              "</span>" +
              "</div>" +
              '<div class="suite-card-overlay">' +
              '<div class="suite-card-body">' +
              '<div class="suite-card-head-row">' +
              '<h3 class="suite-card-title">' +
              item.name +
              "</h3>" +
              '<span class="suite-card-view-tag" data-suite-caption="' +
              item.id +
              '">' +
              activeLabel +
              "</span>" +
              "</div>" +
              '<p class="suite-card-desc">' +
              (item.cardSummary || item.tagline) +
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
          '<span class="section-caption">3 dedicated subdomains \u00B7 unified LikuLabs sign-in</span>' +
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
          '<p class="pillar-title">03 \u00B7 Unified Identity</p>' +
          '<p class="pillar-copy">One LikuLabs account persists smoothly across www, Apollo, Showoff, and CivicBrief.</p>' +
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
        const stemRows = APOLLO_STEM_CONFIG.map((cfg, i) => {
          const sc = stemPalettes[i];
          const st = stemState[cfg.key];
          const audible = isStemAudible(cfg.key);
          const bars = cfg.pattern
            .map(
              (h) =>
                '<span class="stem-bar" style="height:' +
                (audible ? h : 16) +
                "%; background:" +
                sc.ink +
                "; opacity:" +
                (audible ? 0.82 : 0.20) +
                ';"></span>'
            )
            .join("");
          return (
            '<div class="stem-lane" data-stem-lane="' +
            cfg.key +
            '" style="background:' +
            (audible ? sc.tint : "var(--surface-recessed)") +
            "; border-color:" +
            (audible ? sc.tintBorder : "var(--hairline)") +
            ';">' +
            '<button type="button" data-toggle-stem="' +
            cfg.key +
            '" aria-pressed="' +
            audible +
            '" class="stem-toggle-btn">' +
            '<span class="stem-check" style="background:' +
            (audible ? sc.inkSolid : "var(--hairline-strong)") +
            '; color:var(--btn-primary-text);">' +
            (st.solo ? "S" : audible ? "\u2713" : "\u00B7") +
            "</span>" +
            '<span class="stem-meta"><span class="stem-name">' +
            cfg.label +
            '</span><span class="stem-state">' +
            (st.solo ? "Soloed" : audible ? "Active in Mix" : "Muted") +
            "</span></span>" +
            '<span class="stem-bars" aria-hidden="true">' +
            bars +
            "</span>" +
            "</button>" +
            '<button type="button" data-solo-stem="' +
            cfg.key +
            '" class="stem-solo-btn' +
            (st.solo ? " is-solo" : "") +
            '" aria-pressed="' +
            st.solo +
            '" title="Solo ' +
            cfg.label +
            '" aria-label="Solo ' +
            cfg.label +
            '">S</button>' +
            "</div>"
          );
        }).join("");

        const scr = APOLLO_SCREENS[activeApolloScreen] || APOLLO_SCREENS[0];
        const hsIdx = Math.min(activeApolloHotspot, scr.hotspots.length - 1);
        const hs = scr.hotspots[hsIdx] || scr.hotspots[0];

        const screenTabs = APOLLO_SCREENS.map(
          (item, idx) =>
            '<button type="button" data-apollo-screen="' +
            idx +
            '" class="gallery-tab-btn' +
            (idx === activeApolloScreen ? " is-active" : "") +
            '" aria-pressed="' +
            String(idx === activeApolloScreen) +
            '">' +
            item.shortLabel +
            "</button>"
        ).join("");

        const hotspotPins = scr.hotspots
          .map(
            (pin, idx) =>
              '<button type="button" data-apollo-hotspot="' +
              idx +
              '" class="hotspot-pin' +
              (idx === hsIdx ? " is-active" : "") +
              '" style="left:' +
              pin.x +
              "%; top:" +
              pin.y +
              '%;" aria-label="Inspect ' +
              pin.label +
              '">' +
              (idx + 1) +
              "</button>"
          )
          .join("");

        const hotspotChips = scr.hotspots
          .map(
            (pin, idx) =>
              '<button type="button" data-apollo-hotspot="' +
              idx +
              '" class="hotspot-chip' +
              (idx === hsIdx ? " is-active" : "") +
              '">' +
              (idx + 1) +
              " \u00B7 " +
              pin.label +
              "</button>"
          )
          .join("");

        return (
          '<div class="split-grid">' +
          '<div class="stage-card stack-sm">' +
          '<div class="detail-card-head">' +
          '<div><h2 class="section-kicker" style="color:' +
          pal.ink +
          ';">Interactive Stem Focus (Live Audio)</h2><p class="section-caption" style="margin:2px 0 0;">Genuine 4-stem Apollo FluidSynth loop \u2014 click Play, mute lanes, or hit S to solo</p></div>' +
          '<span class="app-pill mono">84 BPM \u00B7 F MIN</span>' +
          "</div>" +
          '<div class="stem-transport">' +
          '<button type="button" id="apollo-play-btn" class="stem-play-btn" aria-pressed="' +
          String(audioEngine.playing) +
          '">' +
          (audioEngine.playing ? "\u23F8 Pause Mix" : "\u25B6 Play 4-Stem Mix") +
          "</button>" +
          '<div class="stem-progress-wrap">' +
          '<div class="stem-progress-meta"><span id="apollo-beat-clock" class="mono">Bar 1 \u00B7 Beat 1</span><span class="mono">4-Bar Loop</span></div>' +
          '<div class="stem-progress-track"><div id="apollo-progress-fill" class="stem-progress-fill"></div></div>' +
          "</div>" +
          '<button type="button" id="apollo-reset-mix-btn" class="stem-reset-btn">Full Mix</button>' +
          "</div>" +
          '<div class="stack-sm">' +
          stemRows +
          "</div>" +
          '<p id="apollo-audio-status" class="stem-status-note">Press Play or click any stem lane / S (Solo) to audition genuine Apollo FluidSynth stems.</p>' +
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
          '<a class="btn btn-secondary btn-sm" href="https://apollo.likulabs.com/docs.html">Full Technical Docs</a>' +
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
          "</div>" +
          '<div class="stage-card gallery-section" id="apollo-interface-explorer">' +
          '<div class="detail-card-head">' +
          '<div><h2 class="section-kicker" style="color:' +
          pal.ink +
          ';">Interactive Apollo Interface Tour</h2><p class="section-caption" style="margin:2px 0 0;">Inspect all 7 native desktop screens right inside the LikuLabs theme \u2014 click numbered pins or Expand View</p></div>' +
          '<button type="button" id="apollo-expand-btn" class="btn btn-secondary btn-sm">Expand View \u2922</button>' +
          "</div>" +
          '<div class="gallery-tabs" role="tablist" aria-label="Apollo desktop screens">' +
          screenTabs +
          "</div>" +
          '<div class="gallery-stage">' +
          '<img src="' +
          scr.src +
          '" alt="' +
          scr.alt +
          '" loading="lazy" />' +
          hotspotPins +
          "</div>" +
          '<div class="gallery-inspector">' +
          "<div>" +
          '<div class="hotspot-chips">' +
          hotspotChips +
          "</div>" +
          '<h3 class="detail-card-title">' +
          hs.label +
          "</h3>" +
          '<p class="detail-card-copy" style="margin-top:4px;">' +
          hs.detail +
          "</p>" +
          "</div>" +
          '<span class="app-pill">' +
          scr.shortLabel +
          " \u00B7 " +
          (activeApolloScreen + 1) +
          "/7</span>" +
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

        return (
          '<div class="split-grid split-grid-reverse">' +
          '<div class="stack-sm">' +
          '<h2 class="section-kicker" style="margin-bottom:4px;">Showoff Workflow</h2>' +
          selectorButtons +
          '<div class="stage-card" style="margin-top:6px;">' +
          '<p class="detail-card-copy" style="font-size:0.8125rem;">Showoff now lives on its own dedicated subdomain with an interactive 7-screen walkthrough and live clicker-free stage demo.</p>' +
          '<div style="margin-top:12px;"><a class="btn btn-primary btn-sm" href="https://showoff.likulabs.com">Launch showoff.likulabs.com \u2192</a></div>' +
          "</div>" +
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
          '<figure class="preview-figure">' +
          '<img src="' +
          beat.previewSrc +
          '" alt="' +
          beat.previewCaption +
          '" loading="lazy" />' +
          "<figcaption>" +
          beat.previewCaption +
          "</figcaption>" +
          "</figure>" +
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
        '<h2 class="section-kicker" style="margin-bottom:4px;">CivicBrief Modules</h2>' +
        lensButtons +
        '<div class="stage-card" style="margin-top:6px;">' +
        '<p class="detail-card-copy" style="font-size:0.8125rem;">CivicBrief now lives on its own dedicated subdomain featuring real CivicPulse portal views and a browser-local benefit &amp; rent-protection preview.</p>' +
        '<div style="margin-top:12px;"><a class="btn btn-primary btn-sm" href="https://civicbrief.likulabs.com">Launch civicbrief.likulabs.com \u2192</a></div>' +
        "</div>" +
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
        '<figure class="preview-figure">' +
        '<img src="' +
        lens.previewSrc +
        '" alt="' +
        lens.previewCaption +
        '" loading="lazy" />' +
        "<figcaption>" +
        lens.previewCaption +
        "</figcaption>" +
        "</figure>" +
        "</div>" +
        "</div>"
      );
    }

    function stopSuiteCardRevolver() {
      if (suiteRevolverTimer !== null) {
        if (typeof clearInterval === "function") {
          clearInterval(suiteRevolverTimer);
        }
        suiteRevolverTimer = null;
      }
    }

    function applySuiteCardSlide(appId, nextIdx) {
      const appObj = APPS.find((a) => a.id === appId);
      if (!appObj || !Array.isArray(appObj.cardPreviews) || appObj.cardPreviews.length < 2) return;
      const len = appObj.cardPreviews.length;
      const idx = ((nextIdx % len) + len) % len;
      suitePreviewIndices[appId] = idx;
      const cardEl = stageContent.querySelector('[data-suite-card="' + appId + '"]');
      if (!cardEl) return;
      cardEl.querySelectorAll(".suite-card-slide").forEach((img, i) => {
        img.classList.toggle("is-active", i === idx);
      });
      cardEl.querySelectorAll(".suite-card-pip").forEach((pip, i) => {
        pip.classList.toggle("is-active", i === idx);
      });
      const cap = cardEl.querySelector('[data-suite-caption="' + appId + '"]');
      if (cap && appObj.cardPreviews[idx]) {
        cap.textContent = appObj.cardPreviews[idx].label;
      }
    }

    function startSuiteCardRevolver() {
      stopSuiteCardRevolver();
      if (activeIndex !== 0 || reducedMotion || typeof setInterval !== "function") return;
      const order = ["apollo", "showoff", "civicbrief"];
      suiteRevolverTimer = setInterval(() => {
        if (activeIndex !== 0 || reducedMotion) {
          stopSuiteCardRevolver();
          return;
        }
        const targetId = order[suiteRevolverTick % order.length];
        suiteRevolverTick += 1;
        if (!suitePreviewPaused[targetId]) {
          applySuiteCardSlide(targetId, (suitePreviewIndices[targetId] || 0) + 1);
        }
      }, 2200);
    }

    function renderStage(app) {
      stopSuiteCardRevolver();
      const statusText =
        app.id === "apollo" ? "Live \u00B7 " + apolloMeta.version : app.status;
      const secondaryCta =
        app.id === "apollo" && app.secondaryCta
          ? Object.assign({}, app.secondaryCta, {
              label: "Download Core (Free \u00B7 " + apolloMeta.coreSize + ")",
              href: apolloMeta.coreDownloadUrl
            })
          : app.secondaryCta;
      const hasActions = Boolean(app.primaryCta || secondaryCta);
      const actionsHtml = hasActions
        ? '<div class="hero-actions">' +
          (app.primaryCta ? renderCta(app.primaryCta, "btn-primary") : "") +
          (secondaryCta ? renderCta(secondaryCta, "btn-secondary") : "") +
          "</div>"
        : "";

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
        actionsHtml +
        "</div>" +
        renderAppSpecificStage(app);

      wireStageEvents();
      if (app.id === "studio") {
        startSuiteCardRevolver();
      } else if (app.id === "apollo") {
        updateAudioDomState();
      }
    }

    function wireStageEvents() {
      stageContent.querySelectorAll("[data-jump-app]").forEach((btn) => {
        btn.addEventListener("click", () => selectApp(Number(btn.dataset.jumpApp)));
      });

      stageContent.querySelectorAll("[data-suite-card]").forEach((card) => {
        const cardId = card.dataset.suiteCard;
        card.addEventListener("mouseenter", () => {
          suitePreviewPaused[cardId] = true;
        });
        card.addEventListener("mouseleave", () => {
          suitePreviewPaused[cardId] = false;
        });
        card.addEventListener("focus", () => {
          suitePreviewPaused[cardId] = true;
        });
        card.addEventListener("blur", () => {
          suitePreviewPaused[cardId] = false;
        });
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

      const playBtn = document.getElementById("apollo-play-btn");
      if (playBtn) {
        playBtn.addEventListener("click", toggleStemPlayback);
      }

      const resetMixBtn = document.getElementById("apollo-reset-mix-btn");
      if (resetMixBtn) {
        resetMixBtn.addEventListener("click", () => {
          resetFullMix();
          if (!audioEngine.playing) startStemPlayback();
        });
      }

      stageContent.querySelectorAll("[data-toggle-stem]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const k = btn.dataset.toggleStem;
          if (!stemState[k]) return;
          if (Object.values(stemState).some((s) => s.solo)) {
            APOLLO_STEM_CONFIG.forEach((c) => {
              stemState[c.key].solo = false;
            });
            stemState[k].active = true;
          } else {
            stemState[k].active = !stemState[k].active;
          }
          applyAudioGains();
          updateAudioDomState();
          if (!audioEngine.playing) startStemPlayback();
        });
      });

      stageContent.querySelectorAll("[data-solo-stem]").forEach((btn) => {
        btn.addEventListener("click", () => {
          const k = btn.dataset.soloStem;
          if (!stemState[k]) return;
          const nextSolo = !stemState[k].solo;
          APOLLO_STEM_CONFIG.forEach((c) => {
            stemState[c.key].solo = c.key === k ? nextSolo : false;
          });
          applyAudioGains();
          updateAudioDomState();
          if (!audioEngine.playing) startStemPlayback();
        });
      });

      stageContent.querySelectorAll("[data-apollo-screen]").forEach((btn) => {
        btn.addEventListener("click", () => {
          activeApolloScreen = Number(btn.dataset.apolloScreen);
          activeApolloHotspot = 0;
          renderStage(APPS[activeIndex]);
        });
      });

      stageContent.querySelectorAll("[data-apollo-hotspot]").forEach((btn) => {
        btn.addEventListener("click", () => {
          activeApolloHotspot = Number(btn.dataset.apolloHotspot);
          renderStage(APPS[activeIndex]);
        });
      });

      const expandBtn = document.getElementById("apollo-expand-btn");
      if (expandBtn) {
        expandBtn.addEventListener("click", () => openLightbox(activeApolloScreen));
      }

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

      if (changed && activeIndex === 1 && audioEngine.playing) {
        stopAudioNodes(true);
      }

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
      if (menuImmersiveBtn) {
        menuImmersiveBtn.classList.toggle("is-immersive-on", isImmersive);
        menuImmersiveBtn.setAttribute("aria-pressed", String(isImmersive));
      }
      if (menuImmersiveLabel) {
        menuImmersiveLabel.textContent = isImmersive
          ? "Exit Immersive Stage"
          : "Enter Immersive Stage";
      }
      if (menuImmersiveBadge) {
        menuImmersiveBadge.textContent = isImmersive ? "Active \u00B7 Esc" : "Window";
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
        if (window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.writeSharedTheme === "function") {
          window.LIKULABS_AUTH.writeSharedTheme(themePref);
        } else {
          try {
            if (window.localStorage) window.localStorage.setItem(STORAGE_KEY_THEME, themePref);
          } catch (_) {
            /* ignore */
          }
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
    if (menuImmersiveBtn) {
      menuImmersiveBtn.addEventListener("click", () => {
        setImmersion(!isImmersive);
        setDropdownOpen(false);
      });
    }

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
        if (reducedMotion) {
          stopSuiteCardRevolver();
        } else if (activeIndex === 0) {
          startSuiteCardRevolver();
        }
      });
    }

    window.addEventListener("hashchange", () => {
      const idx = resolveAppIndexFromHash(window.location && window.location.hash);
      if (idx >= 0 && idx !== activeIndex) {
        selectApp(idx, { skipHash: true });
      }
    });

    /* Mount Unified Cross-Subdomain LikuLabs Account Panel */
    let authClient = null;
    if (window.LIKULABS_AUTH && typeof window.LIKULABS_AUTH.createAuthClient === "function") {
      authClient = window.LIKULABS_AUTH.createAuthClient({
        authOrigin: (window.LIKULABS_HUB && window.LIKULABS_HUB.authOrigin) || undefined
      });
      if (panelLogin) {
        authClient.mountPanel(panelLogin, {
          badgeEl: menuLoginBadge,
          labelEl: menuLoginLabel
        });
      }
      authClient.refreshSession();
    }

    /* Live Manifest Hydration for Apollo Card */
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
      audioPlaying: audioEngine.playing,
      audioLoaded: audioEngine.loaded,
      activeApolloScreen,
      activeApolloHotspot,
      overflowing: Boolean(dockCarousel && dockCarousel.dataset.overflow === "true")
    });
    window.LIKULABS_HUB.selectApp = selectApp;
    window.LIKULABS_HUB.syncDockMetrics = syncDockMetrics;
    window.LIKULABS_HUB.authClient = authClient;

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
