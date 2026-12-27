#!/usr/bin/env node
/**
 * Cleanly stage and deploy LikuLabs static Cloudflare Pages projects
 * without leaking local `test_*.mjs` files into production deployments.
 *
 * Usage:
 *   node scripts/deploy_likulabs_pages.mjs --dry-run
 *   node scripts/deploy_likulabs_pages.mjs
 *   node scripts/deploy_likulabs_pages.mjs --only hub,showoff
 */

import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath } from "node:url";

const __filename = fileURLToPath(import.meta.url);
const __dirname = path.dirname(__filename);
const REPO_ROOT = path.resolve(__dirname, "..");

const TARGETS = [
  { key: "hub", dir: "web/hub", project: "likulabs-hub", url: "https://www.likulabs.com" },
  { key: "apollo", dir: "web/site", project: "likulabs-apollo", url: "https://apollo.likulabs.com" },
  { key: "showoff", dir: "web/showoff", project: "likulabs-showoff", url: "https://showoff.likulabs.com" },
  { key: "civicbrief", dir: "web/civicbrief", project: "likulabs-civicbrief", url: "https://civicbrief.likulabs.com" },
];

const EXCLUDE_PATTERNS = [
  /^test_.*\.mjs$/i,
  /\.test\.(m?js|ts)$/i,
  /^\.DS_Store$/,
  /^Thumbs\.db$/,
];

function shouldExclude(name) {
  return EXCLUDE_PATTERNS.some((re) => re.test(name));
}

function copyFiltered(srcDir, dstDir) {
  fs.mkdirSync(dstDir, { recursive: true });
  let files = 0;
  let bytes = 0;
  for (const entry of fs.readdirSync(srcDir, { withFileTypes: true })) {
    if (shouldExclude(entry.name)) continue;
    const srcPath = path.join(srcDir, entry.name);
    const dstPath = path.join(dstDir, entry.name);
    if (entry.isDirectory()) {
      const sub = copyFiltered(srcPath, dstPath);
      files += sub.files;
      bytes += sub.bytes;
    } else if (entry.isFile()) {
      fs.copyFileSync(srcPath, dstPath);
      files += 1;
      bytes += fs.statSync(srcPath).size;
    }
  }
  return { files, bytes };
}

function parseArgs(argv) {
  const opts = { dryRun: false, only: null };
  for (let i = 0; i < argv.length; i += 1) {
    const arg = argv[i];
    if (arg === "--dry-run") {
      opts.dryRun = true;
    } else if (arg === "--only" && argv[i + 1]) {
      opts.only = new Set(argv[i + 1].split(",").map((s) => s.trim().toLowerCase()).filter(Boolean));
      i += 1;
    } else if (arg === "-h" || arg === "--help") {
      console.log("Usage: node scripts/deploy_likulabs_pages.mjs [--dry-run] [--only hub,apollo,showoff,civicbrief]");
      process.exit(0);
    } else {
      console.error(`Unknown argument: ${arg}`);
      process.exit(2);
    }
  }
  return opts;
}

function main() {
  const opts = parseArgs(process.argv.slice(2));
  const selected = opts.only
    ? TARGETS.filter((t) => opts.only.has(t.key) || opts.only.has(t.project))
    : TARGETS;

  if (selected.length === 0) {
    console.error("No matching targets selected. Valid keys: hub, apollo, showoff, civicbrief");
    process.exit(2);
  }

  // Stage inside repo-local gitignored .wrangler/ so paths have no spaces
  // and Wrangler's project-root walk never creates %USERPROFILE%\.wrangler.
  const stageBase = path.join(REPO_ROOT, ".wrangler");
  fs.mkdirSync(stageBase, { recursive: true });
  const stageRoot = fs.mkdtempSync(path.join(stageBase, "pages-stage-"));
  try {
    for (const target of selected) {
      const srcDir = path.join(REPO_ROOT, target.dir);
      if (!fs.existsSync(srcDir)) {
        throw new Error(`Missing source directory: ${srcDir}`);
      }
      const dstDir = path.join(stageRoot, target.key);
      const relDst = path.relative(REPO_ROOT, dstDir);
      const { files, bytes } = copyFiltered(srcDir, dstDir);
      console.log(
        `[${target.project}] staged ${files} files (${(bytes / 1024).toFixed(1)} KB) from ${target.dir} -> ${target.url}`
      );
      if (opts.dryRun) continue;

      const res = spawnSync(
        "npx",
        [
          "wrangler",
          "pages",
          "deploy",
          relDst,
          `--project-name=${target.project}`,
          "--branch=main",
          "--commit-dirty=true",
        ],
        { stdio: "inherit", cwd: REPO_ROOT, shell: process.platform === "win32" }
      );
      if (res.error || res.status !== 0) {
        const detail = res.error ? res.error.message : `exit ${res.status ?? "unknown"}`;
        throw new Error(`wrangler pages deploy failed for ${target.project} (${detail})`);
      }
    }
  } finally {
    fs.rmSync(stageRoot, { recursive: true, force: true });
  }
}

main();
