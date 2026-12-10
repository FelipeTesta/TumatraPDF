// run.ts — TumatraPDF test runner
// Runs a suite of tests from manifest.ts with dynamic imports, machine-readable output.

import { ENTRIES, SUITES, type TestEntry } from "./manifest.ts";
import { buildApp, runTest } from "./util.ts";

const TESTS_DIR = import.meta.dirname;

interface RunOptions {
  suite: string;
  noBuild: boolean;
  filter?: string;
  silent: boolean;
}

interface TestResult {
  name: string;
  status: "PASS" | "FAIL" | "SKIP";
  ms: number;
  error?: string;
}

interface SuiteResult {
  suite: string;
  startedAt: string;
  durationMs: number;
  results: TestResult[];
}

async function runSuiteImpl(name: string, opts: { noBuild?: boolean; silent?: boolean; filter?: string } = {}): Promise<SuiteResult> {
  const suiteFiles = SUITES[name as keyof typeof SUITES];
  if (!suiteFiles) {
    throw new Error(`Unknown suite: ${name}. Available: ${Object.keys(SUITES).join(", ")}`);
  }

  const suiteEntries = ENTRIES.filter((e) => suiteFiles.includes(e.file));

  if (opts.filter) {
    const f = opts.filter.toLowerCase();
    const filtered = suiteEntries.filter((e) => e.file.toLowerCase().includes(f));
    if (filtered.length !== suiteEntries.length) {
      console.log(`[filter] ${filtered.length}/${suiteEntries.length} tests match "${opts.filter}"`);
    }
  }

  // Build once unless --no-build
  const noBuild = opts.noBuild ?? process.argv.includes("--no-build");
  if (!noBuild) {
    buildApp({ silent: opts.silent });
  }

  const startedAt = new Date().toISOString();
  const t0 = performance.now();
  const results: TestResult[] = [];

  for (const entry of suiteEntries) {
    if (opts.filter && !entry.file.toLowerCase().includes(opts.filter.toLowerCase())) {
      continue;
    }

    // Check for declared skip
    if (entry.skip) {
      const until = new Date(entry.skip.until);
      if (until > new Date()) {
        const testName = entry.file.replace(/\.ts$/, "");
        results.push({ name: testName, status: "SKIP", ms: 0, error: entry.skip.reason });
        if (!opts.silent) {
          console.log(`⏭️ ${testName} (SKIP) - ${entry.skip.reason}`);
        }
        continue;
      }
      // Expired skip = run
    }

    const testName = entry.file.replace(/\.ts$/, "");
    const filePath = `${TESTS_DIR}/${entry.file}`;

    let status: "PASS" | "FAIL" | "SKIP" = "PASS";
    let error: string | undefined;
    const testT0 = performance.now();

    try {
      const mod = await import(filePath);
      if (!mod.testit || typeof mod.testit !== "function") {
        throw new Error("missing export async function testit()");
      }
      await runTest(testName, mod.testit, { silent: opts.silent });
    } catch (e) {
      status = "FAIL";
      error = (e as Error)?.message ?? String(e);
    }

    const ms = Math.round(performance.now() - testT0);
    results.push({ name: testName, status, ms, error });

    if (!opts.silent) {
      const icon = status === "PASS" ? "✅" : status === "SKIP" ? "⏭️" : "❌";
      console.log(`${icon} ${testName} (${ms}ms)${error ? ` - ${error}` : ""}`);
    }
  }

  const durationMs = Math.round(performance.now() - t0);

  if (!opts.silent) {
    const passed = results.filter((r) => r.status === "PASS").length;
    const failed = results.filter((r) => r.status === "FAIL").length;
    const skipped = results.filter((r) => r.status === "SKIP").length;
    console.log(`\n${passed} passed, ${failed} failed, ${skipped} skipped in ${durationMs}ms`);
  }

  return { suite: name, startedAt, durationMs, results };
}

async function main(): Promise<void> {
  const args = process.argv.slice(2);

  if (args.includes("--help") || args.includes("-h")) {
    console.log(`
Usage: bun tests/run.ts --suite <name> [--no-build] [--filter <substr>] [--silent]

Suites: ${Object.keys(SUITES).join(", ")}

Options:
  --suite <name>    Suite to run (required)
  --no-build        Skip building the app before running tests
  --filter <substr> Only run tests whose filename contains the substring
  --silent          Suppress per-test output (only summary)
`);
    process.exit(0);
  }

  let suite = "";
  let noBuild = false;
  let filter: string | undefined;
  let silent = false;

  for (let i = 0; i < args.length; i++) {
    const arg = args[i];
    if (arg === "--suite" && i + 1 < args.length) {
      suite = args[++i];
    } else if (arg === "--no-build") {
      noBuild = true;
    } else if (arg === "--filter" && i + 1 < args.length) {
      filter = args[++i];
    } else if (arg === "--silent" || arg === "-s") {
      silent = true;
    }
  }

  if (!suite) {
    console.error("ERROR: --suite is required");
    process.exit(1);
  }

  // Run lint-manifest first
  try {
    const lintMod = await import("./lint-manifest.ts");
    // lint-manifest runs main() on import, which exits on failure
  } catch {
    // lint-manifest exits with process.exit(), so we won't reach here on failure
  }

  const result = await runSuiteImpl(suite, { noBuild, silent, filter });

  // Write JSON result
  const { mkdirSync, writeFileSync } = await import("node:fs");
  const { join } = await import("node:path");
  const outDir = join(TESTS_DIR, "..", "out", "test-results");
  mkdirSync(outDir, { recursive: true });
  const outFile = join(outDir, `${result.suite}.json`);
  writeFileSync(outFile, JSON.stringify(result, null, 2), "utf8");
  console.log(`\nResults written to ${outFile}`);

  // Exit with failure if any FAIL
  const hasFail = result.results.some((r) => r.status === "FAIL");
  process.exit(hasFail ? 1 : 0);
}

// Export for use by all.ts, before-release.ts, verify-batch.ts
// Throws if any test in the suite fails
export async function runSuite(name: string, opts: { noBuild?: boolean; silent?: boolean; filter?: string } = {}): Promise<SuiteResult> {
  const result = await runSuiteImpl(name, opts);
  const failed = result.results.filter((r) => r.status === "FAIL").length;
  if (failed) {
    throw new Error(`${failed} test(s) failed in suite ${name}`);
  }
  return result;
}

if (import.meta.main) {
  main();
}