// lint-manifest.ts — validates manifest.ts completeness and correctness
// Exits 1 on any violation, prints PASS on success.

import { readdirSync, readFileSync } from "node:fs";
import { basename, join } from "node:path";
import { ENTRIES, SUITES, type TestEntry, type Kind } from "./manifest.ts";

const TESTS_DIR = import.meta.dirname;

function readDirSync(dir: string) {
  return readdirSync(dir, { withFileTypes: true });
}

async function main(): Promise<void> {
  let hasError = false;
  let hasWarn = false;

  function err(msg: string): void {
    console.error(`ERROR: ${msg}`);
    hasError = true;
  }

  function warn(msg: string): void {
    console.warn(`WARN: ${msg}`);
    hasWarn = true;
  }

  // 1. Collect all .ts files on disk (non-recursive, exclude tmp/, manifest.ts, lint-manifest.ts, run.ts, harness/*.ts)
  const diskFiles = readDirSync(TESTS_DIR)
    .filter((d) => d.isFile() && d.name.endsWith(".ts"))
    .map((d) => d.name)
    .filter((f) => {
      const name = basename(f, ".ts");
      return !["manifest", "lint-manifest", "run"].includes(name) && !f.startsWith("tmp/") && !f.startsWith("harness/");
    })
    .sort();

  // 2. Check: every disk file has an entry
  const entryFiles = new Set(ENTRIES.map((e) => e.file));
  for (const f of diskFiles) {
    if (!entryFiles.has(f)) {
      err(`File on disk missing from ENTRIES: ${f}`);
    }
  }

  // 3. Check: every entry has a file on disk
  for (const e of ENTRIES) {
    const found = readDirSync(TESTS_DIR).find((d) => d.name === e.file && d.isFile());
    if (!found) err(`ENTRY has no file on disk: ${e.file}`);
  }

  // 4. Check: no duplicate entries (same file twice)
  const seenFiles = new Set<string>();
  for (const e of ENTRIES) {
    if (seenFiles.has(e.file)) {
      err(`Duplicate entry for file: ${e.file}`);
    }
    seenFiles.add(e.file);
  }

  // 5. Check: every suite references only known files
  const allSuiteFiles = new Set<string>();
  for (const [suiteName, files] of Object.entries(SUITES)) {
    for (const f of files) {
      if (!entryFiles.has(f)) {
        err(`Suite "${suiteName}" references unknown file: ${f}`);
      }
      allSuiteFiles.add(f);
    }
    // Check for duplicates within suite
    const uniq = new Set(files);
    if (uniq.size !== files.length) {
      err(`Suite "${suiteName}" has duplicate entries`);
    }
  }

  // 6. Check: non-tool/legacy entries have testit export and import.meta.main block
  const validKinds: Kind[] = ["static", "unit", "component", "ui", "perf"];
  for (const e of ENTRIES) {
    if (!validKinds.includes(e.kind)) continue; // tool, legacy skipped

    const filePath = join(TESTS_DIR, e.file);
    let content: string;
    try {
      content = readFileSync(filePath, "utf8");
    } catch (e2) {
      err(`Cannot read ${e.file} for testit/main check: ${e2}`);
      continue;
    }

    // Check for export async function testit
    if (!/export\s+async\s+function\s+testit\s*\(/.test(content)) {
      err(`${e.file} (kind=${e.kind}) missing 'export async function testit()'`);
    }

    // Check for import.meta.main block with runStandalone
    if (!/import\.meta\.main/.test(content) || !/runStandalone\s*\(/.test(content)) {
      err(`${e.file} (kind=${e.kind}) missing 'import.meta.main' + 'runStandalone' block`);
    }
  }

  // 7. Check: no legacy entry referenced by any suite
  const legacyFiles = new Set(ENTRIES.filter((e) => e.kind === "legacy").map((e) => e.file));
  for (const [suiteName, files] of Object.entries(SUITES)) {
    for (const f of files) {
      if (legacyFiles.has(f)) {
        err(`Suite "${suiteName}" references legacy file: ${f}`);
      }
    }
  }

  // 8. Check: issue-* not legacy must be in at least one suite (WARN only in T1)
  const issueEntries = ENTRIES.filter((e) => e.kind !== "legacy" && e.kind !== "tool" && e.file.startsWith("issue-"));
  const suiteFilesSet = new Set(allSuiteFiles);
  for (const e of issueEntries) {
    if (!suiteFilesSet.has(e.file)) {
      warn(`issue-* test not in any suite: ${e.file}`);
    }
  }

  // Summary
  const kindCounts = new Map<Kind, number>();
  for (const e of ENTRIES) {
    kindCounts.set(e.kind, (kindCounts.get(e.kind) ?? 0) + 1);
  }
  const kindSummary = [...kindCounts.entries()].map(([k, v]) => `${k}=${v}`).join(", ");
  const suiteSummary = Object.entries(SUITES)
    .map(([k, v]) => `${k}=${v.length}`)
    .join(", ");

  console.log(`manifest: ${ENTRIES.length} entries (${kindSummary}), suites: ${suiteSummary}`);

  if (hasError) {
    console.error("FAIL");
    process.exit(1);
  }

  console.log("PASS");
  process.exit(0);
}

if (import.meta.main) {
  main();
}
