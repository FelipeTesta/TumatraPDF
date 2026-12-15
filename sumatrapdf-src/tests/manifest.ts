// manifest.ts — TumatraPDF test manifest
// Single source of truth for all test files, kinds, suites, and metadata.
// DO NOT IMPORT TEST FILES HERE — metadata only, reads filenames via fs/glob.

import { readdirSync } from "node:fs";
import { basename, extname } from "node:path";

export type Kind = "static" | "unit" | "component" | "ui" | "perf" | "tool" | "legacy";

export interface TestEntry {
  file: string;
  kind: Kind;
  tags: string[];
  issue?: number;
  timeoutMs?: number;
  skip?: { reason: string; until: string };
}

const TESTS_DIR = import.meta.dirname;

function readDirSync(dir: string) {
  return readdirSync(dir, { withFileTypes: true });
}

// Files to exclude from ENTRIES (internal, generated, or harness)
const EXCLUDE_FILES = new Set([
  "manifest.ts",
  "lint-manifest.ts",
  "run.ts",
  "harness/expect.ts",
  "harness/app.ts",
  "tmp/",
]);

// OVERRIDES: explicit classification for edge cases, feature candidates, and scratch files.
// Key = filename (without .ts), Value = partial TestEntry to merge over auto-classification.
const OVERRIDES: Record<string, Partial<TestEntry>> = {
  // Tool/runner files (no testit, or not meant for suites)
  util: { kind: "tool", tags: ["tool"] },
  winapi: { kind: "tool", tags: ["tool"] },
  "win-automation": { kind: "tool", tags: ["tool"] },
  "check-deps": { kind: "tool", tags: ["tool"] },
  "print-util": { kind: "tool", tags: ["tool"] },
  "run-freeze-multiple": { kind: "tool", tags: ["tool"] },
  all: { kind: "tool", tags: ["tool", "runner"] },
  "before-release": { kind: "tool", tags: ["tool", "runner"] },
  latex: { kind: "tool", tags: ["tool", "runner", "latex"] },
  "lint-command-ids": { kind: "tool", tags: ["tool", "lint"] },
  "lint-fz-try": { kind: "tool", tags: ["tool", "lint"] },
  "lint-mingw-sources": { kind: "tool", tags: ["tool", "lint"] },

  // Make-fixture helpers
  "issue-1201-make-fixture": { kind: "tool", tags: ["tool", "fixture"] },
  "issue-3219-make": { kind: "tool", tags: ["tool", "fixture"] },
  "issue-5404-make": { kind: "tool", tags: ["tool", "fixture"] },
  "issue-chm-lzx-make": { kind: "tool", tags: ["tool", "fixture"] },
  "gen-autoroller-grid": { kind: "tool", tags: ["tool", "fixture"] },

  // Non-prefixed test files (component by default)
  "combining-mark-first": { kind: "component", tags: ["component"] },
  "find-results-sorted": { kind: "component", tags: ["component"] },
  "parse-tip-brackets": { kind: "component", tags: ["component"] },
  "rect-selection-drag": { kind: "component", tags: ["component"] },
  "reload-debounce": { kind: "component", tags: ["component"] },
  "ai-chat": { kind: "component", tags: ["component", "ai"] },
  "ai-chat-replay": { kind: "component", tags: ["component", "ai"] },

  // Scratch/debug probes → legacy (explicitly marked)
  "ad-hoc-button-test": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-capture-test": { kind: "component", tags: ["component", "capture"] },
  "ad-hoc-comprehensive": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-config-iso": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-debug-pixels": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-rect": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-windows": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-windows2": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-windows3": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-windows4": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-debug-windows5": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-edit-direct": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-edit-toolbar-visible": { kind: "legacy", tags: ["legacy", "scratch", "visible"] },
  "ad-hoc-edit-toolbar-visible2": { kind: "legacy", tags: ["legacy", "scratch", "visible"] },
  "ad-hoc-edit-toolbar-visible3": { kind: "legacy", tags: ["legacy", "scratch", "visible"] },
  "ad-hoc-edit-toolbar-visible4": { kind: "legacy", tags: ["legacy", "scratch", "visible"] },
  "ad-hoc-enum-all": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-eta-debug": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-issue-5766": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-list-windows": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-list-windows2": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-list-windows3": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-list-windows4": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-list-windows5": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-main-toolbar": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-manual-show": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-md-eta": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-md-find": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-md-fullscreen": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-pa2-strip-scroll": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-png-optimize": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-probe": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-scan-comicinfo-from-list": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-toolbar-click": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-toolbar-click2": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-toolbar-fix": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-toolbar-fix2": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-toolbar-fix3": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-toolbar-fix4": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-toolbar-fix5": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },
  "ad-hoc-toolbar-visible": { kind: "legacy", tags: ["legacy", "scratch", "visible"] },
  "ad-hoc-toolbar-visual": { kind: "legacy", tags: ["legacy", "scratch", "visual"] },
  "ad-hoc-visibility-test": { kind: "legacy", tags: ["legacy", "scratch", "visibility"] },
  "ad-hoc-visibility-timing": { kind: "legacy", tags: ["legacy", "scratch", "visibility", "timing"] },
  "ad-hoc-visual-confirm": { kind: "legacy", tags: ["legacy", "scratch", "visual"] },
  "ad-hoc-visual-verify": { kind: "legacy", tags: ["legacy", "scratch", "visual"] },
  "ad-hoc-window-info": { kind: "legacy", tags: ["legacy", "scratch", "debug"] },

  // UI tests (visual/pixel/progress/theme)
  "ad-hoc-frame-vis": { kind: "ui", tags: ["ui", "visual"] },
  "ad-hoc-home-geometry": { kind: "ui", tags: ["ui", "geometry"] },
  "ad-hoc-home-verify": { kind: "ui", tags: ["ui", "verify"] },
  "ad-hoc-pixel-detail": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan2": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan3": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan4": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan5": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan6": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan7": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan8": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan9": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan10": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan11": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan12": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan13": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan14": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-pixel-scan15": { kind: "ui", tags: ["ui", "pixel"] },
  "ad-hoc-profile-sync-visual": { kind: "legacy", tags: ["legacy", "scratch", "visual"] },

  // Perf tests (perf/latency/timing)
  "ad-hoc-perf-cache-behavior": { kind: "perf", tags: ["perf", "cache"] },
  "ad-hoc-perf-startup": { kind: "perf", tags: ["perf", "startup"] },
  "ad-hoc-perf-toggle-latency": { kind: "perf", tags: ["perf", "latency"] },
  "ad-hoc-save-timing": { kind: "legacy", tags: ["legacy", "scratch", "timing"] },

  // Feature candidates (component) — real tests that should be in suites
  "ad-hoc-adv-settings-reopen": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-align-deskew": { kind: "component", tags: ["component", "align"] },
  "ad-hoc-align-save": { kind: "component", tags: ["component", "align"] },
  "ad-hoc-annot-save-integrity": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-b4-coordinate-invariants": { kind: "component", tags: ["component", "coords"] },
  "ad-hoc-bookmark-edit": { kind: "component", tags: ["component", "bookmark"] },
  "ad-hoc-bookmark-persist": { kind: "component", tags: ["component", "bookmark"] },
  "ad-hoc-bookmark-reorder": { kind: "component", tags: ["component", "bookmark"] },
  "ad-hoc-chm-dump-all": { kind: "component", tags: ["component", "chm"] },
  "ad-hoc-exif": { kind: "component", tags: ["component", "exif"] },
  "ad-hoc-fc-chapter-label": { kind: "component", tags: ["component", "flashcard", "chapter"] },
  "ad-hoc-fc-filter-session-docs": { kind: "component", tags: ["component", "flashcard", "filter"] },
  "ad-hoc-fc-focus-button": { kind: "component", tags: ["component", "flashcard", "toolbar"] },
  "ad-hoc-fc-invariant-hermetic": { kind: "component", tags: ["component", "flashcard", "invariant"] },
  "ad-hoc-fc-prewarm-cross-tab": { kind: "component", tags: ["component", "flashcard", "prewarm"] },
  "ad-hoc-fc-prewarm-latency": { kind: "perf", tags: ["perf", "flashcard", "prewarm", "latency"] },
  "ad-hoc-fc-toolbar": { kind: "component", tags: ["component", "flashcard", "toolbar"] },
  "ad-hoc-find-comicinfo": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-find-whole-word": { kind: "component", tags: ["component", "find"] },
  "ad-hoc-flashcard-cloze": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-crosspage": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-filter": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-filter-bookmarks": { kind: "component", tags: ["component", "flashcard", "filter"] },
  "ad-hoc-flashcard-lista": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-mask": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-multiselect": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-flashcard-nav-stutter": { kind: "component", tags: ["component", "flashcard", "nav"] },
  "ad-hoc-flashcard-study-freeze": { kind: "component", tags: ["component", "flashcard", "study"] },
  "ad-hoc-jpeg-decode": { kind: "component", tags: ["component", "jpeg"] },
  "ad-hoc-page-hold": { kind: "component", tags: ["component", "pagehold"] },
  "ad-hoc-paste-image-annot": { kind: "component", tags: ["component", "annot", "image"] },
  "ad-hoc-profile-backups-open": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-profile-checksum": { kind: "legacy", tags: ["legacy", "scratch"] },
  "ad-hoc-profile-live-writes": { kind: "component", tags: ["component", "profile"] },
  "ad-hoc-repair-replace": { kind: "component", tags: ["component", "repair"] },
  "ad-hoc-restore-no-filestates": { kind: "component", tags: ["component", "restore"] },
  "ad-hoc-save-existing-pdf": { kind: "component", tags: ["component", "save", "pdf"] },
  "ad-hoc-selection-translate": { kind: "component", tags: ["component", "selection"] },
  "ad-hoc-session-window-stats": { kind: "component", tags: ["component", "session", "stats"] },
  "ad-hoc-sidecar-container": { kind: "component", tags: ["component", "sidecar", "container"] },
  "ad-hoc-settings-migration": { kind: "component", tags: ["component", "settings"] },
  "ad-hoc-synctex-chinese": { kind: "component", tags: ["component", "synctex"] },
  "ad-hoc-synctex-wsl": { kind: "component", tags: ["component", "synctex", "wsl"] },
  "ad-hoc-tab-menu": { kind: "component", tags: ["component", "tab"] },
  "ad-hoc-tab-session": { kind: "component", tags: ["component", "tab", "session"] },
  "ad-hoc-tab-session-e2e": { kind: "component", tags: ["component", "tab", "session", "e2e"] },
  "ad-hoc-tab-session-sync": { kind: "component", tags: ["component", "tab", "session", "sync"] },
  "ad-hoc-tab-session-sync2": { kind: "component", tags: ["component", "tab", "session", "sync"] },
  "ad-hoc-toc-palette-sync": { kind: "component", tags: ["component", "toc"] },
  "ad-hoc-toc-reorder-crash": { kind: "component", tags: ["component", "toc"] },
  "ad-hoc-triple-click-line": { kind: "component", tags: ["component", "selection"] },
  "ad-hoc-uia": { kind: "component", tags: ["component", "uia"] },
  "ad-hoc-update": { kind: "component", tags: ["component", "update"] },
  "ad-hoc-update-dialog": { kind: "component", tags: ["component", "update", "dialog"] },
  "ad-hoc-eta-vs-chapter-overlay": { kind: "component", tags: ["component", "autoscroll", "chapter"] },
  "ad-hoc-toolbar-wrap": { kind: "component", tags: ["component", "toolbar", "wrap"] },

  // Issue tests that need explicit registration in regression (not in all.ts currently)
  "issue-5064": { kind: "component", tags: ["component", "issue"], issue: 5064 },
  "issue-5697": { kind: "component", tags: ["component", "issue"], issue: 5697 },
  "issue-5733": { kind: "component", tags: ["component", "issue"], issue: 5733 },
};

function autoClassify(file: string): Partial<TestEntry> {
  const name = basename(file, ".ts");

  // issue-* -> component, tag issue, parse issue number
  if (name.startsWith("issue-")) {
    const m = name.match(/^issue-(\d+)/);
    if (m) {
      return { kind: "component", tags: ["component", "issue"], issue: parseInt(m[1], 10) };
    }
    return { kind: "component", tags: ["component", "issue"] };
  }

  // security-ghsa-* -> component
  if (name.startsWith("security-ghsa-")) {
    return { kind: "component", tags: ["component", "security"] };
  }

  // lint-* -> static
  if (name.startsWith("lint-")) {
    return { kind: "static", tags: ["static", "lint"] };
  }

  // ad-hoc-* classification
  if (name.startsWith("ad-hoc-")) {
    // UI patterns
    if (/-visual$|-pixel|-progress|-theme|-verify$|-geometry$|-confirm$|-visual-/.test(name)) {
      return { kind: "ui", tags: ["component", "ui"] };
    }
    // Perf patterns
    if (/-perf|-latency|-timing/.test(name)) {
      return { kind: "perf", tags: ["component", "perf"] };
    }
    // Scratch/debug patterns
    if (
      /^ad-hoc-(button-test|capture-test|comprehensive|config-iso|debug|edit-direct|edit-toolbar-visible|enum-all|eta-debug|issue-5766|list-windows|main-toolbar|manual-show|md-eta|md-find|md-fullscreen|pa2-strip-scroll|png-optimize|probe|scan-comicinfo|toolbar-click|toolbar-fix|toolbar-visible|toolbar-visual|visibility-test|visibility-timing|visual-confirm|visual-verify|window-info)/.test(
        name,
      )
    ) {
      return { kind: "legacy", tags: ["legacy", "scratch"] };
    }
    // Default ad-hoc -> component
    return { kind: "component", tags: ["component"] };
  }

  // Default fallback
  return { kind: "component", tags: ["component"] };
}

function collectEntries(): TestEntry[] {
  const files = readDirSync(TESTS_DIR)
    .filter((d) => d.isFile() && d.name.endsWith(".ts"))
    .map((d) => d.name);

  const entries: TestEntry[] = [];

  for (const file of files) {
    const name = basename(file, ".ts");

    // Skip excluded
    if (EXCLUDE_FILES.has(file) || EXCLUDE_FILES.has(name) || file.startsWith("tmp/")) {
      continue;
    }

    const auto = autoClassify(file);
    const override = OVERRIDES[name] ?? {};

    const entry: TestEntry = {
      file,
      kind: override.kind ?? auto.kind ?? "component",
      tags: [...new Set([...(auto.tags ?? []), ...(override.tags ?? [])])],
      issue: override.issue ?? auto.issue,
      timeoutMs: override.timeoutMs,
      skip: override.skip,
    };

    entries.push(entry);
  }

  // Sort by file name for determinism
  entries.sort((a, b) => a.file.localeCompare(b.file));
  return entries;
}

export const ENTRIES = collectEntries();

// SUITES: curated test groups
export const SUITES = {
  // Smoke: 5-8 fast component tests from gate, no external tools
  smoke: [
    "ad-hoc-fc-invariant-hermetic.ts",
    "ad-hoc-tab-session.ts",
    "ad-hoc-tab-menu.ts",
    "issue-tc2-annot-page.ts",
    "ad-hoc-fc-toolbar.ts",
    "ad-hoc-update-dialog.ts",
    "ad-hoc-save-existing-pdf.ts",
  ].sort(),

  // Regression: all tests currently in all.ts (78 tests)
  regression: [
    "lint-command-ids.ts",
    "lint-fz-try.ts",
    "lint-mingw-sources.ts",
    "combining-mark-first.ts",
    "issue-1106.ts",
    "issue-1136.ts",
    "issue-1699.ts",
    "issue-1998.ts",
    "issue-2199.ts",
    "issue-2693.ts",
    "issue-906.ts",
    "issue-933.ts",
    "issue-3219.ts",
    "issue-3591.ts",
    "issue-3731.ts",
    "issue-3744.ts",
    "issue-4967.ts",
    "issue-5065.ts",
    "issue-5353.ts",
    "issue-5404.ts",
    "issue-5537.ts",
    "issue-5597.ts",
    "issue-5642.ts",
    "issue-5665.ts",
    "issue-5677.ts",
    "issue-5681.ts",
    "issue-1678.ts",
    "issue-5718.ts",
    "issue-5734.ts",
    "issue-5736.ts",
    "issue-5751.ts",
    "issue-5780.ts",
    "issue-5529.ts",
    "issue-2629.ts",
    "issue-4684.ts",
    "issue-5922.ts",
    "issue-5924.ts",
    "issue-5926.ts",
    "issue-5040.ts",
    "issue-1914.ts",
    "issue-2799.ts",
    "issue-find-match-select.ts",
    "find-results-sorted.ts",
    "issue-5874.ts",
    "issue-2252.ts",
    "issue-2254.ts",
    "issue-1201.ts",
    "issue-1189.ts",
    "issue-5792.ts",
    "issue-4576.ts",
    "issue-5840.ts",
    "issue-5842.ts",
    "issue-5845.ts",
    "issue-5846.ts",
    "issue-5850.ts",
    "issue-5865.ts",
    "issue-5866.ts",
    "issue-5867.ts",
    "issue-5868.ts",
    "issue-5870.ts",
    "issue-5870-list-dirs.ts",
    "issue-5869.ts",
    "issue-5871.ts",
    "issue-5873.ts",
    "issue-5875.ts",
    "issue-5881.ts",
    "rect-selection-drag.ts",
    "issue-5882.ts",
    "issue-5899.ts",
    "issue-5907.ts",
    "issue-5917.ts",
    "issue-5918.ts",
    "reload-debounce.ts",
    "parse-tip-brackets.ts",
    "security-ghsa-p2ph-2rvm-q37m.ts",
    "security-ghsa-crhm-w5qr-wjj4.ts",
    "security-ghsa-jf4v-rw66-j4w2.ts",
    "issue-tc2-annot-page.ts",
    // The 3 unregistered issue tests (add to regression)
    "issue-5064.ts",
    "issue-5697.ts",
    "issue-5733.ts",
  ].sort(),

  // Release: regression + before-release ad-hoc + latex
  release: [
    // ...regression (deduplicated below)
    "ad-hoc-exif.ts",
    "ad-hoc-selection-translate.ts",
    "ad-hoc-triple-click-line.ts",
    "ad-hoc-toc-palette-sync.ts",
    "ad-hoc-jpeg-decode.ts",
    "ad-hoc-paste-image-annot.ts",
    "ad-hoc-uia.ts",
    "ad-hoc-update.ts",
    "ad-hoc-b4-coordinate-invariants.ts",
    "issue-chm-lzx.ts",
    "ad-hoc-settings-migration.ts",
    "ad-hoc-profile-live-writes.ts",
    "ad-hoc-tab-session.ts",
    "ad-hoc-tab-menu.ts",
    "ad-hoc-tab-session-e2e.ts",
    "ad-hoc-page-hold.ts",
    "ad-hoc-restore-no-filestates.ts",
    "ad-hoc-perf-startup.ts",
    "ad-hoc-perf-cache-behavior.ts",
    "ad-hoc-perf-toggle-latency.ts",
    "ad-hoc-capture-test.ts",
    "ad-hoc-repair-replace.ts",
    "ad-hoc-bookmark-edit.ts",
    "ad-hoc-bookmark-persist.ts",
    "ad-hoc-bookmark-reorder.ts",
    "ad-hoc-align-save.ts",
    "ad-hoc-align-deskew.ts",
    "ad-hoc-tab-session-sync.ts",
    "ad-hoc-tab-session-sync2.ts",
    "ad-hoc-fc-invariant-hermetic.ts",
    "ad-hoc-home-geometry.ts",
    "ad-hoc-home-verify.ts",
    "ad-hoc-flashcard-filter-bookmarks.ts",
    "ad-hoc-flashcard-study-freeze.ts",
    "ad-hoc-flashcard-nav-stutter.ts",
    "ad-hoc-update-dialog.ts",
    // latex tests
    "issue-5633.ts",
    "ad-hoc-synctex-chinese.ts",
    "ad-hoc-synctex-wsl.ts",
  ].sort(),

  // Gate: the 15 from verify-batch.ts DEFAULT_SUITE (deduplicated)
  gate: [
    "ad-hoc-fc-invariant-hermetic.ts",
    "ad-hoc-tab-session.ts",
    "ad-hoc-tab-session-e2e.ts",
    "ad-hoc-tab-menu.ts",
    "ad-hoc-update-dialog.ts",
    "issue-tc2-annot-page.ts",
    "ad-hoc-fc-toolbar.ts",
    "ad-hoc-session-window-stats.ts",
    "ad-hoc-sidecar-container.ts",
    "ad-hoc-fc-prewarm-cross-tab.ts",
    "ad-hoc-fc-prewarm-latency.ts",
    "ad-hoc-toolbar-wrap.ts",
    "ad-hoc-fc-filter-session-docs.ts",
    "ad-hoc-fc-chapter-label.ts",
    "ad-hoc-fc-focus-button.ts",
    "ad-hoc-save-existing-pdf.ts",
    "ad-hoc-eta-vs-chapter-overlay.ts",
  ].sort(),

  // Nightly: ui + perf + external-tool tests
  nightly: [
    // UI tests
    "ad-hoc-frame-vis.ts",
    "ad-hoc-home-geometry.ts",
    "ad-hoc-home-verify.ts",
    "ad-hoc-pixel-detail.ts",
    "ad-hoc-pixel-scan.ts",
    "ad-hoc-pixel-scan2.ts",
    "ad-hoc-pixel-scan3.ts",
    "ad-hoc-pixel-scan4.ts",
    "ad-hoc-pixel-scan5.ts",
    "ad-hoc-pixel-scan6.ts",
    "ad-hoc-pixel-scan7.ts",
    "ad-hoc-pixel-scan8.ts",
    "ad-hoc-pixel-scan9.ts",
    "ad-hoc-pixel-scan10.ts",
    "ad-hoc-pixel-scan11.ts",
    "ad-hoc-pixel-scan12.ts",
    "ad-hoc-pixel-scan13.ts",
    "ad-hoc-pixel-scan14.ts",
    "ad-hoc-pixel-scan15.ts",
    // Perf tests
    "ad-hoc-perf-cache-behavior.ts",
    "ad-hoc-perf-startup.ts",
    "ad-hoc-perf-toggle-latency.ts",
    // External tool tests (latex/synctex)
    "ad-hoc-synctex-chinese.ts",
    "ad-hoc-synctex-wsl.ts",
    "issue-5633.ts",
  ].sort(),
};

// Deduplicate all suites
for (const key of Object.keys(SUITES) as Array<keyof typeof SUITES>) {
  SUITES[key] = [...new Set(SUITES[key])].sort();
}

// Ensure regression includes the 3 issue tests
const REGRESSION_SET = new Set(SUITES.regression);
for (const f of ["issue-5064.ts", "issue-5697.ts", "issue-5733.ts"]) {
  REGRESSION_SET.add(f);
}
SUITES.regression = [...REGRESSION_SET].sort();

// Ensure release includes regression
const RELEASE_SET = new Set([...SUITES.regression, ...SUITES.release]);
SUITES.release = [...RELEASE_SET].sort();

if (import.meta.main) {
  console.log(`manifest: ${ENTRIES.length} entries`);
  const kindCounts = new Map<Kind, number>();
  for (const e of ENTRIES) {
    kindCounts.set(e.kind, (kindCounts.get(e.kind) ?? 0) + 1);
  }
  console.log("kinds:", [...kindCounts.entries()].map(([k, v]) => `${k}=${v}`).join(", "));
  console.log(
    "suites:",
    Object.entries(SUITES)
      .map(([k, v]) => `${k}=${v.length}`)
      .join(", "),
  );
}
