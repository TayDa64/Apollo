/**
 * LikuLabs Open Graph (1200x630) & Homepage Revolving Card Asset Generator
 * Uses sharp (from web/worker/node_modules/sharp) with pure SVG/PNG compositing.
 */
import fs from "node:fs";
import path from "node:path";
import { createRequire } from "node:module";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const APOLLO_ROOT = path.resolve(__dirname, "..");
const SHOWOFF_ROOT = process.env.SHOWOFF_REPO_DIR || path.resolve(APOLLO_ROOT, "../showoff");
const CIVICPULSE_ROOT = process.env.CIVICPULSE_REPO_DIR || path.resolve(APOLLO_ROOT, "../CivicPulse");

const require = createRequire(import.meta.url);
const sharp = require(path.join(APOLLO_ROOT, "web/worker/node_modules/sharp"));
const CAPTURES = path.join(APOLLO_ROOT, ".wrangler/live-captures");
const SITE_DOCS = path.join(APOLLO_ROOT, "web/site/assets/docs");
const HUB_PREVIEWS = path.join(APOLLO_ROOT, "web/hub/assets/previews");
const SITE_OG = path.join(APOLLO_ROOT, "web/site/assets/og");
const HUB_OG = path.join(APOLLO_ROOT, "web/hub/assets/og");

for (const dir of [HUB_PREVIEWS, SITE_OG, HUB_OG]) {
  fs.mkdirSync(dir, { recursive: true });
}

function escapeXml(str) {
  return String(str)
    .replace(/&/g, "&amp;")
    .replace(/</g, "&lt;")
    .replace(/>/g, "&gt;")
    .replace(/"/g, "&quot;");
}

function roundedMaskSvg(w, h, r) {
  return Buffer.from(
    `<svg width="${w}" height="${h}" xmlns="http://www.w3.org/2000/svg"><rect x="0" y="0" width="${w}" height="${h}" rx="${r}" ry="${r}" fill="#fff"/></svg>`
  );
}

/**
 * Generates a refined Apple-style 1200x630 Open Graph PNG card:
 * Left editorial copy column (430px) + Right floating window-framed live app capture (710x490)
 */
async function buildFeatureOgCard({
  outPath,
  screenshotPath,
  bgStart,
  bgEnd,
  orbA,
  orbB,
  accent,
  pillBg,
  pillText,
  inkPrimary,
  inkSecondary,
  pillLabel,
  titleLines,
  subtitle,
  footerLabel,
  badgeTag,
  windowBorder = "rgba(255,255,255,0.75)",
  darkMode = false
}) {
  const W = 1200;
  const H = 630;
  const shotW = 700;
  const shotH = 448;
  const shotX = 466;
  const shotY = 91;

  // Prepare crisp rounded screenshot
  const rawShot = await sharp(screenshotPath)
    .resize(shotW, shotH, { fit: "cover", position: "north" })
    .png()
    .toBuffer();

  const roundedShot = await sharp(rawShot)
    .composite([{ input: roundedMaskSvg(shotW, shotH, 20), blend: "dest-in" }])
    .png()
    .toBuffer();

  // Build SVG backdrop + typography + window frame + soft elevation shadow
  const titleSvg = titleLines
    .map(
      (line, idx) =>
        `<text x="54" y="${214 + idx * 54}" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, sans-serif" font-size="44" font-weight="700" letter-spacing="-1.1" fill="${inkPrimary}">${escapeXml(line)}</text>`
    )
    .join("\n");

  const subtitleY = 214 + titleLines.length * 54 + 14;
  // Wrap subtitle cleanly at ~34 chars per line
  const words = subtitle.split(/\s+/);
  const subLines = [];
  let cur = "";
  for (const w of words) {
    if ((cur + " " + w).trim().length > 34) {
      subLines.push(cur.trim());
      cur = w;
    } else {
      cur = (cur + " " + w).trim();
    }
  }
  if (cur.trim()) subLines.push(cur.trim());

  const subSvg = subLines
    .slice(0, 4)
    .map(
      (line, idx) =>
        `<text x="54" y="${subtitleY + idx * 29}" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, sans-serif" font-size="20" font-weight="400" fill="${inkSecondary}">${escapeXml(line)}</text>`
    )
    .join("\n");

  const shadowColor = darkMode ? "rgba(0,0,0,0.62)" : "rgba(15,23,42,0.22)";
  const chipBg = darkMode ? "rgba(255,255,255,0.10)" : "rgba(255,255,255,0.86)";
  const chipStroke = darkMode ? "rgba(255,255,255,0.22)" : "rgba(15,23,42,0.12)";

  const bgSvg = Buffer.from(`<svg width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <linearGradient id="bg" x1="0" y1="0" x2="1" y2="1">
        <stop offset="0%" stop-color="${bgStart}" />
        <stop offset="100%" stop-color="${bgEnd}" />
      </linearGradient>
      <radialGradient id="orb1" cx="0.18" cy="0.16" r="0.6">
        <stop offset="0%" stop-color="${orbA}" stop-opacity="0.72" />
        <stop offset="100%" stop-color="${orbA}" stop-opacity="0" />
      </radialGradient>
      <radialGradient id="orb2" cx="0.86" cy="0.88" r="0.58">
        <stop offset="0%" stop-color="${orbB}" stop-opacity="0.65" />
        <stop offset="100%" stop-color="${orbB}" stop-opacity="0" />
      </radialGradient>
      <filter id="winShadow" x="-10%" y="-10%" width="124%" height="128%">
        <feDropShadow dx="0" dy="18" stdDeviation="18" flood-color="${shadowColor}" />
      </filter>
    </defs>

    <rect width="${W}" height="${H}" fill="url(#bg)" />
    <rect width="${W}" height="${H}" fill="url(#orb1)" />
    <rect width="${W}" height="${H}" fill="url(#orb2)" />

    <!-- Brand mark + LikuLabs wordmark -->
    <g transform="translate(54, 48)">
      <rect x="0" y="0" width="38" height="38" rx="11" fill="${pillBg}" stroke="${chipStroke}" stroke-width="1.2" />
      <rect x="9" y="9" width="8.5" height="8.5" rx="2.3" fill="${accent}" />
      <rect x="20.5" y="9" width="8.5" height="8.5" rx="2.3" fill="${accent}" opacity="0.72" />
      <rect x="9" y="20.5" width="8.5" height="8.5" rx="2.3" fill="${accent}" opacity="0.72" />
      <rect x="20.5" y="20.5" width="8.5" height="8.5" rx="2.3" fill="${accent}" opacity="0.42" />
      <text x="50" y="26" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, sans-serif" font-size="22" font-weight="700" letter-spacing="-0.4" fill="${inkPrimary}">LikuLabs</text>
    </g>

    <!-- Feature pill -->
    <g transform="translate(54, 118)">
      <rect x="0" y="0" width="${Math.min(370, pillLabel.length * 10.2 + 44)}" height="36" rx="18" fill="${pillBg}" stroke="${chipStroke}" stroke-width="1.2" />
      <circle cx="19" cy="18" r="4.5" fill="${accent}" />
      <text x="33" y="23.5" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, sans-serif" font-size="14.5" font-weight="700" letter-spacing="0.4" fill="${pillText}">${escapeXml(pillLabel)}</text>
    </g>

    ${titleSvg}
    ${subSvg}

    <!-- Bottom domain & view badge -->
    <g transform="translate(54, 536)">
      <rect x="0" y="0" width="${Math.min(380, footerLabel.length * 9.8 + 36)}" height="40" rx="20" fill="${chipBg}" stroke="${chipStroke}" stroke-width="1.2" />
      <text x="18" y="25.5" font-family="Consolas, ui-monospace, monospace" font-size="15.5" font-weight="600" fill="${inkPrimary}">${escapeXml(footerLabel)}</text>
    </g>

    <!-- Elevated window frame backing for screenshot -->
    <rect x="${shotX - 6}" y="${shotY - 6}" width="${shotW + 12}" height="${shotH + 12}" rx="25" fill="${windowBorder}" filter="url(#winShadow)" />
    <rect x="${shotX - 1}" y="${shotY - 1}" width="${shotW + 2}" height="${shotH + 2}" rx="21" fill="none" stroke="${chipStroke}" stroke-width="1.5" />

    <!-- Top-right floating view chip above screenshot -->
    <g transform="translate(${shotX}, 40)">
      <rect x="0" y="0" width="${Math.min(420, badgeTag.length * 9.4 + 34)}" height="32" rx="16" fill="${chipBg}" stroke="${chipStroke}" stroke-width="1.2" />
      <text x="17" y="21" font-family="Segoe UI, -apple-system, BlinkMacSystemFont, sans-serif" font-size="13.5" font-weight="600" fill="${inkSecondary}">${escapeXml(badgeTag)}</text>
    </g>
  </svg>`);

  await sharp(bgSvg)
    .composite([{ input: roundedShot, left: shotX, top: shotY }])
    .png({ compressionLevel: 9, palette: false })
    .toFile(outPath);

  const size = fs.statSync(outPath).size;
  console.log(`  [OG] ${path.relative(APOLLO_ROOT, outPath)} (${Math.round(size / 1024)} KB)`);
}

/**
 * Generates the LikuLabs Suite composite 1200x630 Open Graph PNG featuring
 * all three real app interfaces (Apollo + Showoff + CivicBrief).
 */
async function buildHubSuiteOgCard(outPath, apolloShot, showoffShot, civicShot) {
  const W = 1200;
  const H = 630;
  const cardW = 354;
  const cardH = 236;
  const topY = 304;
  const xs = [46, 423, 800];

  const shots = await Promise.all(
    [apolloShot, showoffShot, civicShot].map(async (p) => {
      const resized = await sharp(p).resize(cardW, cardH, { fit: "cover", position: "north" }).png().toBuffer();
      return sharp(resized)
        .composite([{ input: roundedMaskSvg(cardW, cardH, 16), blend: "dest-in" }])
        .png()
        .toBuffer();
    })
  );

  const labels = [
    { name: "Apollo", sub: "apollo.likulabs.com", accent: "#145C56", pill: "#DCF1EC" },
    { name: "Showoff", sub: "showoff.likulabs.com", accent: "#7A480B", pill: "#FAECD5" },
    { name: "CivicBrief", sub: "civicbrief.likulabs.com", accent: "#483686", pill: "#EAE6FA" }
  ];

  const frameSvg = labels
    .map((lb, idx) => {
      const x = xs[idx];
      return `
        <rect x="${x - 5}" y="${topY - 5}" width="${cardW + 10}" height="${cardH + 64}" rx="20" fill="rgba(255,255,255,0.88)" filter="url(#cardShadow)" stroke="rgba(27,36,50,0.12)" stroke-width="1.2" />
        <text x="${x + 12}" y="${topY + cardH + 26}" font-family="Segoe UI, -apple-system, sans-serif" font-size="18" font-weight="700" fill="#182230">${lb.name}</text>
        <text x="${x + 12}" y="${topY + cardH + 46}" font-family="Consolas, ui-monospace, monospace" font-size="13" fill="#475569">${lb.sub}</text>
        <rect x="${x + cardW - 92}" y="${topY + cardH + 12}" width="80" height="24" rx="12" fill="${lb.pill}" />
        <text x="${x + cardW - 52}" y="${topY + cardH + 28.5}" text-anchor="middle" font-family="Segoe UI, sans-serif" font-size="12" font-weight="700" fill="${lb.accent}">Live</text>
      `;
    })
    .join("\n");

  const svg = Buffer.from(`<svg width="${W}" height="${H}" viewBox="0 0 ${W} ${H}" xmlns="http://www.w3.org/2000/svg">
    <defs>
      <linearGradient id="hubBg" x1="0" y1="0" x2="1" y2="1">
        <stop offset="0%" stop-color="#F2F6FC" />
        <stop offset="50%" stop-color="#F5F3FB" />
        <stop offset="100%" stop-color="#EEF7F4" />
      </linearGradient>
      <filter id="cardShadow" x="-10%" y="-10%" width="124%" height="128%">
        <feDropShadow dx="0" dy="14" stdDeviation="14" flood-color="rgba(15,23,42,0.16)" />
      </filter>
    </defs>
    <rect width="${W}" height="${H}" fill="url(#hubBg)" />

    <g transform="translate(46, 44)">
      <rect x="0" y="0" width="42" height="42" rx="12" fill="#E5EEFC" stroke="rgba(29,75,143,0.22)" stroke-width="1.2" />
      <rect x="10" y="10" width="9.5" height="9.5" rx="2.5" fill="#1D4B8F" />
      <rect x="22.5" y="10" width="9.5" height="9.5" rx="2.5" fill="#1D4B8F" opacity="0.72" />
      <rect x="10" y="22.5" width="9.5" height="9.5" rx="2.5" fill="#1D4B8F" opacity="0.72" />
      <rect x="22.5" y="22.5" width="9.5" height="9.5" rx="2.5" fill="#1D4B8F" opacity="0.42" />
      <text x="56" y="29" font-family="Segoe UI, -apple-system, sans-serif" font-size="26" font-weight="700" letter-spacing="-0.4" fill="#182230">LikuLabs</text>
      <rect x="180" y="6" width="236" height="30" rx="15" fill="#E5EEFC" stroke="rgba(29,75,143,0.22)" stroke-width="1" />
      <text x="298" y="26" text-anchor="middle" font-family="Segoe UI, sans-serif" font-size="13.5" font-weight="700" fill="#1D4B8F">Independent Creative Software</text>
    </g>

    <text x="46" y="156" font-family="Segoe UI, -apple-system, sans-serif" font-size="50" font-weight="700" letter-spacing="-1.3" fill="#182230">Quiet, human-centered software</text>
    <text x="46" y="212" font-family="Segoe UI, -apple-system, sans-serif" font-size="50" font-weight="700" letter-spacing="-1.3" fill="#182230">across creative worlds.</text>
    <text x="46" y="256" font-family="Segoe UI, -apple-system, sans-serif" font-size="21" fill="#475569">Local-first Windows music studio, hands-free presenting, and California civic intelligence — unified on likulabs.com.</text>

    ${frameSvg}
  </svg>`);

  await sharp(svg)
    .composite(shots.map((input, idx) => ({ input, left: xs[idx], top: topY })))
    .png({ compressionLevel: 9 })
    .toFile(outPath);

  console.log(`  [OG] ${path.relative(APOLLO_ROOT, outPath)} (${Math.round(fs.statSync(outPath).size / 1024)} KB)`);
}

async function main() {
  console.log("1. Writing optimized 960x600 homepage revolving preview PNGs...");
  const previewJobs = [
    ["apollo-radio-live.png", "apollo-radio-charts.png"],
    ["showoff-live-studio.png", "showoff-dual-studio.png"],
    ["civicbrief-map-live.png", "civicbrief-map-hub.png"],
    ["civicbrief-311-live.png", "civicbrief-311-boundary.png"]
  ];
  for (const [srcName, dstName] of previewJobs) {
    const out = path.join(HUB_PREVIEWS, dstName);
    await sharp(path.join(CAPTURES, srcName))
      .resize(960, 600, { fit: "cover", position: "north" })
      .png({ compressionLevel: 9, palette: true, quality: 90 })
      .toFile(out);
    console.log(`  [PREVIEW] web/hub/assets/previews/${dstName} (${Math.round(fs.statSync(out).size / 1024)} KB)`);
  }

  console.log("\n2. Generating 5 rotating Apollo Desktop DAW 1200x630 OG PNGs...");
  const apolloViews = [
    {
      file: "apollo-daw-1.png",
      shot: path.join(SITE_DOCS, "01-arrange-workspace.png"),
      badge: "Studio View 1/5 · Multi-Track Arrange & Producer Agent",
      titleLines: ["Apollo Studio", "Neural-First", "Windows DAW"],
      subtitle: "Multi-track Arrange & Mixer, 16-Pad Stem Chopper, local Gemma 4 Agent, and ACE-Step neural stems."
    },
    {
      file: "apollo-daw-2.png",
      shot: path.join(SITE_DOCS, "02-mixer-console.png"),
      badge: "Studio View 2/5 · Pro Studio Mixer Console",
      titleLines: ["Apollo Studio", "Pro Mixer &", "Live Mix Engine"],
      subtitle: "Precision dB faders, Aux Sends, FluidR3_GM realism, and zero-pop stem rendering on Windows."
    },
    {
      file: "apollo-daw-3.png",
      shot: path.join(SITE_DOCS, "04-stem-studio-chopper.png"),
      badge: "Studio View 3/5 · 16-Pad Live Stem Chopper",
      titleLines: ["Apollo Studio", "16-Pad Stem", "Live Chopper"],
      subtitle: "Slice audio stems across 16 velocity pads with zero-pop loops, Note Repeat, and USB MIDI pad support."
    },
    {
      file: "apollo-daw-4.png",
      shot: path.join(SITE_DOCS, "03-piano-roll-midi.png"),
      badge: "Studio View 4/5 · Piano Roll & MIDI Sculptor",
      titleLines: ["Apollo Studio", "Editable MIDI", "& Piano Roll"],
      subtitle: "Compose and refine full arrangements with real editable MIDI clips, humanization, and chord voicing."
    },
    {
      file: "apollo-daw-5.png",
      shot: path.join(SITE_DOCS, "05-synth-fx-rack.png"),
      badge: "Studio View 5/5 · 5-Engine Synth & Live-13 FX",
      titleLines: ["Apollo Studio", "Multi-Engine", "Synth & FX Rack"],
      subtitle: "Layer Apollo Analog Synth, SF2/SFZ SoundFonts, VST3 instruments, and the Live-13 studio FX rack."
    }
  ];

  for (const v of apolloViews) {
    await buildFeatureOgCard({
      outPath: path.join(SITE_OG, v.file),
      screenshotPath: v.shot,
      bgStart: "#0C1417",
      bgEnd: "#132327",
      orbA: "#1B6B63",
      orbB: "#3A5A8C",
      accent: "#5ED3C6",
      pillBg: "rgba(94, 211, 198, 0.16)",
      pillText: "#8BE7DC",
      inkPrimary: "#F4F9F8",
      inkSecondary: "#B6CAC8",
      pillLabel: "APOLLO DESKTOP · FREE CORE v1.0.1",
      titleLines: v.titleLines,
      subtitle: v.subtitle,
      footerLabel: "apollo.likulabs.com",
      badgeTag: v.badge,
      windowBorder: "rgba(125, 211, 200, 0.28)",
      darkMode: true
    });
  }

  console.log("\n3. Generating distinct Apollo Radio, Apollo Docs, Hub, Showoff, and CivicBrief OG cards...");
  await buildFeatureOgCard({
    outPath: path.join(SITE_OG, "apollo-radio.png"),
    screenshotPath: path.join(CAPTURES, "apollo-radio-live.png"),
    bgStart: "#EEF7F4",
    bgEnd: "#E6F1F8",
    orbA: "#B8E8DD",
    orbB: "#EBDDB8",
    accent: "#145C56",
    pillBg: "#D7F0E9",
    pillText: "#145C56",
    inkPrimary: "#182230",
    inkSecondary: "#475569",
    pillLabel: "APOLLO RADIO · LIVE CHARTS",
    titleLines: ["Stream Tracks.", "Vote to #1.", "Remix Stems."],
    subtitle: "Tune live creator genre channels, vote songs up the community charts, and remix original stems & MIDI.",
    footerLabel: "apollo.likulabs.com/radio",
    badgeTag: "Live Community Charts & Stem Remix Workbench",
    windowBorder: "rgba(255,255,255,0.92)",
    darkMode: false
  });

  await buildFeatureOgCard({
    outPath: path.join(SITE_OG, "apollo-docs.png"),
    screenshotPath: path.join(SITE_DOCS, "01-arrange-workspace.png"),
    bgStart: "#EEF6F4",
    bgEnd: "#EDF2FA",
    orbA: "#C5E8DF",
    orbB: "#C9DCF7",
    accent: "#145C56",
    pillBg: "#DCF1EC",
    pillText: "#145C56",
    inkPrimary: "#182230",
    inkSecondary: "#475569",
    pillLabel: "APOLLO DOCS & FAQ · v1.0.1",
    titleLines: ["Apollo Studio", "Visual Manual", "& Shortcuts"],
    subtitle: "8-chapter walkthrough covering verified setup, Bundle 2 local AI models, mixing, chopping, and FAQ.",
    footerLabel: "apollo.likulabs.com/docs",
    badgeTag: "8-Chapter Visual Guide & Technical FAQ",
    windowBorder: "rgba(255,255,255,0.92)",
    darkMode: false
  });

  await buildHubSuiteOgCard(
    path.join(HUB_OG, "likulabs-hub.png"),
    path.join(SITE_DOCS, "01-arrange-workspace.png"),
    path.join(CAPTURES, "showoff-live-studio.png"),
    path.join(CAPTURES, "civicbrief-map-live.png")
  );

  await buildFeatureOgCard({
    outPath: path.join(SHOWOFF_ROOT, "public/og-showoff.png"),
    screenshotPath: path.join(CAPTURES, "showoff-live-studio.png"),
    bgStart: "#FBF6EE",
    bgEnd: "#F6EFE6",
    orbA: "#F7DFBA",
    orbB: "#F0D5C8",
    accent: "#7A480B",
    pillBg: "#FAECD5",
    pillText: "#7A480B",
    inkPrimary: "#1F1B16",
    inkSecondary: "#5A4E40",
    pillLabel: "SHOWOFF · DUAL-MODE STUDIO",
    titleLines: ["Showoff", "Hands-Free", "Live Presenting"],
    subtitle: "Build slide decks with AI outline generation, present without clickers, and run live audience AI Q&A.",
    footerLabel: "showoff.likulabs.com",
    badgeTag: "Build Deck · Go Live · Audience Dual-Channel AI",
    windowBorder: "rgba(255,255,255,0.94)",
    darkMode: false
  });

  await buildFeatureOgCard({
    outPath: path.join(CIVICPULSE_ROOT, "public/og-civicbrief.png"),
    screenshotPath: path.join(CAPTURES, "civicbrief-map-live.png"),
    bgStart: "#F5F3FC",
    bgEnd: "#EEF4FB",
    orbA: "#D9D2F8",
    orbB: "#CBE2F7",
    accent: "#483686",
    pillBg: "#EAE6FA",
    pillText: "#483686",
    inkPrimary: "#1B2432",
    inkSecondary: "#465368",
    pillLabel: "CIVICBRIEF · CALIFORNIA HUB",
    titleLines: ["CivicBrief", "Map-First Civic", "Intelligence"],
    subtitle: "Explore 176 California cities and 35 counties with live Legistar agendas, 311 boundaries, and cited AI.",
    footerLabel: "civicbrief.likulabs.com",
    badgeTag: "176 CA Cities · 35 Counties · Live Civic Records",
    windowBorder: "rgba(255,255,255,0.94)",
    darkMode: false
  });

  console.log("\nAll preview & OG assets generated cleanly.");
}

main().catch((err) => {
  console.error(err);
  process.exit(1);
});
