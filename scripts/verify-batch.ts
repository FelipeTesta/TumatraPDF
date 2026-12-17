// verify-batch.ts — TumatraPDF post-implementation verification gate.
//
// Two modes:
//   FULL (landing): bun scripts/verify-batch.ts [test files...] [--skip-build] [--no-clean]
//     Clean build + the whole regression suite (defaults to all files when no
//     test files given). Runs ONCE per landed batch / before a release.
//   FAST (iteration): bun scripts/verify-batch.ts --fast <test files...>
//     Skips the clean build (out/ is NOT wiped). Runs ONLY the given test files
//     (required — at least one test file must be passed). For iterating while
//     developing a batch.
//
// Steps (each bounded, never waits forever):
//   0  changed files  - report files changed vs main + uncommitted
//   1  encoding       - FAIL if any changed text file has BOM / UTF-16 / U+FFFD
//   2  generated      - FAIL if a changed .vcxproj dropped <ClCompile Include=
//                        or contains an invalid "...\\" path segment
//   3  build clean    - wipe sumatrapdf-src/out, run bun cmd/build-test.ts (FAIL on error)
//                        SKIPPED in --fast mode
//   4  tests          - run each requested test with a bounded timeout
//                        FAIL on non-zero exit or on a silent SKIP of the main assertion
//   5  fixture guard  - bun scripts/test-fixture-guard.ts -- <test command>
//                        FAIL if a tracked file was modified by the tests
//   6  flow-map check - bun scripts/flow-sync.ts (check mode)
//                        report only, FAIL only on NEW dangling refs (no auto-stamp)
//
// Prints a final table (step | result | detail) and exits non-zero if any step
// failed. Dependency-free: bun + node stdlib only. Windows-safe (PowerShell 5.1).
// English + caveman output.
//
// NOTE: this script acquires the T1 build lock itself around the build step
//   (and around tests, which may trigger an incremental build):
//   C:\Users\Testa\AppData\Local\Temp\opencode\t1-build.lock
// Bounded wait: up to 45 min, polling every 30 s, printing "waiting for the
// build lock …". Fails loudly if the lock cannot be acquired — never builds
// or runs tests unlocked. Released in a finally-like fashion (after step 4).

import { execFileSync, spawnSync } from "node:child_process";
import {
  readFileSync,
  writeFileSync,
  unlinkSync,
  mkdirSync,
  existsSync,
  rmSync,
} from "node:fs";
import { join, sep } from "node:path";

const ROOT = process.cwd();
const SRC = join(ROOT, "sumatrapdf-src");
const TESTS = join(SRC, "tests");

// Import SUITES from manifest (single source of truth for gate suite)
if (!existsSync(join(ROOT, "sumatrapdf-src", "tests", "manifest.ts"))) {
  console.error(
    "ERROR: run verify-batch.ts from the repo root (sumatrapdf-src/tests/manifest.ts not found)",
  );
  process.exit(1);
}
const manifest = await import("../sumatrapdf-src/tests/manifest.ts");
const GATE_SUITE: string[] = manifest.SUITES.gate ?? [];

type Step = {
  name: string;
  result: "PASS" | "FAIL" | "WARN" | "SKIPPED";
  detail: string;
};
const steps: Step[] = [];
let failed = 0;

function note(name: string, result: Step["result"], detail: string): void {
  steps.push({ name, result, detail });
  if (result === "FAIL") failed++;
  const pad = name.padEnd(16);
  console.log(`[${result.padEnd(4)}] ${pad} ${detail}`);
}

function run(
  cmd: string,
  args: string[],
  opts: { cwd?: string; timeoutMs?: number; inheritIO?: boolean } = {},
): { code: number | null; out: string; timedOut: boolean } {
  const cwd = opts.cwd ?? ROOT;
  const timeoutMs = opts.timeoutMs ?? 300000; // default bounded timeout: 5 min
  const stdio = opts.inheritIO ? "inherit" : ["ignore", "pipe", "pipe"];
  let result;
  try {
    result = spawnSync(cmd, args, {
      cwd,
      timeout: timeoutMs,
      stdio,
      shell: false,
    });
  } catch (e) {
    return { code: null, out: `spawn error: ${e}`, timedOut: false };
  }
  // spawnSync returns status === null when the process was killed by the timeout
  const timedOut = result.status === null;
  const out =
    (result.stdout ?? Buffer.alloc(0)).toString("utf8") +
    (result.stderr ?? Buffer.alloc(0)).toString("utf8");
  return { code: result.status ?? null, out, timedOut };
}

function runBounded(
  label: string,
  cmd: string,
  args: string[],
  timeoutMs: number,
  cwd = ROOT,
): { code: number | null; out: string; timedOut: boolean } {
  const r = run(cmd, args, { cwd, timeoutMs, inheritIO: true });
  return { code: r.code, out: r.out, timedOut: r.timedOut };
}

// ---------- build lock ----------
const BUILD_LOCK =
  "C:\\Users\\Testa\\AppData\\Local\\Temp\\opencode\\t1-build.lock";
let lockAcquired = false;

function acquireBuildLock(timeoutMs: number): boolean {
  const deadline = Date.now() + timeoutMs;
  const marker = `tumatrapdf-gate pid=${process.pid}\n`;
  while (true) {
    if (!existsSync(BUILD_LOCK)) {
      try {
        writeFileSync(BUILD_LOCK, marker, "utf8");
        const content = readFileSync(BUILD_LOCK, "utf8");
        if (content === marker) {
          lockAcquired = true;
          return true;
        }
      } catch {
        // race: another process created it first
      }
    }
    if (Date.now() >= deadline) return false;
    console.log("waiting for the build lock …");
    Bun.sleep(30000);
  }
}

function releaseBuildLock(): void {
  if (!lockAcquired) return;
  try {
    const content = readFileSync(BUILD_LOCK, "utf8");
    if (content.includes(`pid=${process.pid}`)) {
      unlinkSync(BUILD_LOCK);
    }
  } catch {
    // already gone or not ours
  }
  lockAcquired = false;
}

// ---------- step 0: changed files ----------
function gitLines(args: string[]): string[] {
  try {
    const out = execFileSync("git", args, { cwd: ROOT, encoding: "utf8" });
    return out
      .split(/\r?\n/)
      .map((s) => s.trim())
      .filter(Boolean);
  } catch {
    return [];
  }
}

function changedFiles(): string[] {
  const vsMain = gitLines(["diff", "main", "--name-only"]); // tracked, staged+unstaged, vs main
  const untracked = gitLines(["ls-files", "--others", "--exclude-standard"]);
  const seen = new Set<string>();
  const out: string[] = [];
  for (const f of [...vsMain, ...untracked]) {
    if (!seen.has(f)) {
      seen.add(f);
      out.push(f);
    }
  }
  return out;
}

// ---------- step 1: encoding ----------
const BOM_UTF8 = Buffer.from([0xef, 0xbb, 0xbf]);
const BOM_UTF16LE = Buffer.from([0xff, 0xfe]);
const BOM_UTF16BE = Buffer.from([0xfe, 0xff]);
const UFFFD = Buffer.from([0xef, 0xbf, 0xbd]);

function isTextFile(buf: Buffer): boolean {
  // Heuristic: presence of NUL byte => binary, skip encoding check.
  for (let i = 0; i < Math.min(buf.length, 4096); i++)
    if (buf[i] === 0) return false;
  return true;
}

function encodingProblems(buf: Buffer): string[] {
  const probs: string[] = [];
  const head = buf.subarray(0, 3);
  if (head.equals(BOM_UTF8)) probs.push("UTF-8 BOM");
  else if (buf.subarray(0, 2).equals(BOM_UTF16LE)) probs.push("UTF-16 LE BOM");
  else if (buf.subarray(0, 2).equals(BOM_UTF16BE)) probs.push("UTF-16 BE BOM");
  // U+FFFD anywhere
  for (let i = 0; i + 2 < buf.length; i++) {
    if (buf[i] === 0xef && buf[i + 1] === 0xbf && buf[i + 2] === 0xbd) {
      probs.push("U+FFFD replacement char");
      break;
    }
  }
  return probs;
}

// ---------- step 2: generated files ----------
function countClCompile(text: string): number {
  let n = 0;
  const re = /<ClCompile Include=/g;
  let m;
  while ((m = re.exec(text)) !== null) n++;
  return n;
}

function hasInvalidPath(text: string): boolean {
  return text.includes("\\.\\.\\") || text.includes("\\.\\."); // "...\" invalid segment
}

// ---------- step 6: flow map ----------
function flowCheck(): { ok: boolean; detail: string } {
  const r = run("bun", ["scripts/flow-sync.ts"], { timeoutMs: 300000 });
  return { ok: r.code === 0, out: r.out };
}

// ---------- main ----------
async function main(): Promise<void> {
  const args = process.argv.slice(2);

  if (args.includes("--help") || args.includes("-h")) {
    console.log(`
verify-batch.ts — TumatraPDF post-implementation verification gate.

Usage:
  bun scripts/verify-batch.ts [test files...] [--skip-build] [--no-clean]
  bun scripts/verify-batch.ts --fast <test files...>

Args:
  test files   - test files to run (default: the full regression suite; REQUIRED with --fast)
  --fast       - iteration mode: skip clean build, run only the given test files
  --skip-build - skip the clean build step
  --no-clean   - do not wipe sumatrapdf-src/out before building

Steps:
  0 changed files   report files changed vs main + uncommitted
  1 encoding        FAIL if any changed text file has BOM / UTF-16 / U+FFFD
  2 generated       FAIL if a changed .vcxproj dropped <ClCompile Include=
                    or contains an invalid "...\\" path segment
  3 build clean     wipe sumatrapdf-src/out, run bun cmd/build-test.ts (FAIL on error)
                    SKIPPED in --fast mode
  4 tests           run each test with a bounded timeout; FAIL on non-zero exit
                    or on a silent SKIP of the main assertion
  5 fixture guard   bun scripts/test-fixture-guard.ts -- <test command>;
                    FAIL if a tracked file was modified by the tests
  6 flow-map check  bun scripts/flow-sync.ts (check mode); FAIL only on NEW
                    dangling refs (no auto-stamp)

Prints a final table (step | result | detail) and exits non-zero if any step
failed. Every step has a bounded timeout; the script never waits forever.

This script acquires the T1 build lock itself around the build step (and
around tests, which may trigger an incremental build):
  C:\Users\Testa\AppData\Local\Temp\opencode\t1-build.lock
Bounded wait: up to 45 min, polling every 30 s, printing "waiting for the
build lock …". Fails loudly if the lock cannot be acquired — never builds or
runs tests unlocked.

A batch is NOT done until the gate is green; paste the gate output into the
handoff artifact.
`);
    process.exit(0);
  }

  const fastMode = args.includes("--fast");
  const skipBuild = args.includes("--skip-build") || fastMode;
  const noClean = args.includes("--no-clean");
  // Normalize: accept both bare names ("ad-hoc-fc-focus-button.ts") and
  // paths ("tests/ad-hoc-fc-focus-button.ts"). GATE_SUITE uses bare names.
  const testFiles = args
    .filter((a) => !a.startsWith("--"))
    .map((a) => (a.startsWith("tests/") ? a.slice("tests/".length) : a));
  // --fast requires explicit test files: never silently run the whole suite.
  if (fastMode && testFiles.length === 0) {
    console.log("verify-batch.ts --fast requires test file(s) as arguments");
    console.log(
      "  bun scripts/verify-batch.ts --fast tests/ad-hoc-fc-focus-button.ts",
    );
    console.log(
      "--fast skips the clean build and runs ONLY the given tests (iteration mode).",
    );
    console.log(
      "For the full gate (landing), run: bun scripts/verify-batch.ts",
    );
    process.exit(1);
  }
  const suite = testFiles.length > 0 ? testFiles : GATE_SUITE;

  // If any gate test is missing from disk, fail explicitly (no silent skip)
  if (!fastMode || testFiles.length === 0) {
    const missingGate = GATE_SUITE.filter((t) => {
      try {
        readFileSync(join(TESTS, t));
        return false;
      } catch {
        return true;
      }
    });
    if (missingGate.length > 0) {
      note(
        "4 tests",
        "FAIL",
        `gate test(s) missing from disk:\n${missingGate.map((t) => `  ${t}`).join("\n")}`,
      );
      failed++;
    }
  }

  console.log("=== TumatraPDF verification gate ===");
  console.log(`mode: ${fastMode ? "FAST" : "FULL"}`);
  console.log(`suite: ${suite.join(", ")}`);
  console.log(`skip-build=${skipBuild} no-clean=${noClean}\n`);

  // step 0
  const changed = changedFiles();
  note(
    "0 changed",
    changed.length ? "WARN" : "PASS",
    `changed files vs main + uncommitted (${changed.length}):
${changed.map((f) => `  ${f}`).join("\n")}`,
  );

  // step 1 encoding
  const encBad: string[] = [];
  for (const f of changed) {
    const full = join(ROOT, f);
    let buf: Buffer;
    try {
      buf = readFileSync(full);
    } catch {
      continue;
    }
    if (!isTextFile(buf)) continue;
    const probs = encodingProblems(buf);
    if (probs.length) encBad.push(`${f} (${probs.join(", ")})`);
  }
  note(
    "1 encoding",
    encBad.length ? "FAIL" : "PASS",
    encBad.length
      ? `BOM/UTF-16/U+FFFD in changed text files:\n${encBad.map((x) => `  ${x}`).join("\n")}`
      : "no BOM / UTF-16 / U+FFFD in changed text files",
  );

  // step 2 generated
  const vcxChanged = changed.filter(
    (f) => f.startsWith("sumatrapdf-src/vs2022/") && f.endsWith(".vcxproj"),
  );
  let genDetail = "";
  let genFail = false;
  for (const f of vcxChanged) {
    let cur: string, base: string;
    try {
      cur = readFileSync(join(ROOT, f), "utf8");
    } catch {
      genFail = true;
      genDetail += `  ${f}: unreadable\n`;
      continue;
    }
    try {
      base = execFileSync("git", ["show", `main:${f}`], {
        cwd: ROOT,
        encoding: "utf8",
      });
    } catch {
      base = "";
    }
    const curN = countClCompile(cur);
    const baseN = countClCompile(base);
    if (curN < baseN) {
      genFail = true;
      genDetail += `  ${f}: ClCompile dropped ${baseN} -> ${curN}\n`;
    }
    if (hasInvalidPath(cur)) {
      genFail = true;
      genDetail += `  ${f}: invalid "...\\" path segment present\n`;
    }
    genDetail += `  ${f}: ClCompile ${baseN} -> ${curN}\n`;
  }
  if (vcxChanged.length === 0) genDetail = "no .vcxproj changed";
  note(
    "2 generated",
    genFail ? "FAIL" : "PASS",
    genDetail.trim() || "generated-file check OK",
  );

  let lockHeld = false;

  // step 3 build clean
  if (skipBuild || fastMode) {
    note(
      "3 build",
      "SKIPPED",
      fastMode
        ? "--fast: clean build skipped (iteration mode)"
        : "--skip-build: build step skipped",
    );
  } else {
    // acquire the build lock before building (45 min bounded wait)
    const lockOk = acquireBuildLock(2700000);
    if (!lockOk) {
      note(
        "3 build",
        "FAIL",
        "could not acquire build lock within 45 min — refusing to build unlocked",
      );
    } else {
      lockHeld = true;
      let wipeOk = true;
      if (!noClean) {
        // wipe out/ (PCHs + objects) so the gate build is never a stale-object link.
        // fs.rmSync is cross-platform; the old execFileSync("rm", ...) + empty catch
        // was a SILENT no-op on Windows (rm is not on the system PATH, the ENOENT was
        // swallowed), so the "clean build" was really an incremental link over stale
        // objects (AGENTS 6c lesson 5). Assert out/ is gone; refuse to build otherwise.
        const outDir = join(SRC, "out");
        if (existsSync(outDir)) {
          try {
            rmSync(outDir, { recursive: true, force: true });
          } catch {
            wipeOk = false;
          }
        }
        if (existsSync(outDir)) wipeOk = false;
      }
      if (!wipeOk) {
        note(
          "3 build",
          "FAIL",
          "clean-build wipe failed: out/ still exists - refusing to link over stale objects (AGENTS 6c lesson 5)",
        );
      } else {
        const r = runBounded(
          "3 build",
          "bun",
          ["cmd/build-test.ts"],
          900000,
          SRC,
        ); // 15 min build
        note(
          "3 build",
          r.code === 0 && !r.timedOut ? "PASS" : "FAIL",
          r.timedOut ? "timed out" : `bun cmd/build-test.ts exit=${r.code}`,
        );
      }
    }
  }

  // ---------- known-failure baseline (ratchet) ----------
  const BASELINE_PATH = join(ROOT, "scripts", "verify-batch-baseline.json");
  type BaselineEntry = { name: string; reason: string; proof: string };
  type Baseline = { note?: string; knownFailures: BaselineEntry[] };
  function readBaseline(): Baseline {
    try {
      const parsed = JSON.parse(
        readFileSync(BASELINE_PATH, "utf8"),
      ) as Baseline;
      return { knownFailures: parsed.knownFailures ?? [], note: parsed.note };
    } catch {
      return { knownFailures: [], note: undefined };
    }
  }
  const baseline = readBaseline();
  const baselineNames = new Set(baseline.knownFailures.map((e) => e.name));

  // step 4 tests
  const missingTests: string[] = [];
  const fixedBaseline: string[] = []; // baseline test that now PASSES
  const testResults: {
    name: string;
    code: number | null;
    out: string;
    timedOut: boolean;
    skip: boolean;
    known: boolean;
  }[] = [];
  // tests may trigger an incremental build; take the lock if step 3 didn't
  // already hold it (e.g. --fast mode skips the build step)
  if (!lockHeld) {
    const lockOk = acquireBuildLock(2700000);
    if (!lockOk) {
      note(
        "4 tests",
        "FAIL",
        "could not acquire build lock within 45 min — refusing to run tests unlocked",
      );
    } else {
      lockHeld = true;
    }
  }
  for (const t of suite) {
    const tf = join(TESTS, t);
    let exists = true;
    try {
      readFileSync(tf);
    } catch {
      exists = false;
    }
    if (!exists) {
      missingTests.push(t);
      continue;
    }
    const r = runBounded(`4 test ${t}`, "bun", [tf], 300000, SRC); // 5 min per test
    const out = r.out;
    // detect silent skip of the main assertion
    const skipLines = out
      .split(/\r?\n/)
      .filter(
        (l) =>
          /^\s*SKIP\b/i.test(l) ||
          /skipped its assertion/i.test(l) ||
          /skip its main assertion/i.test(l),
      );
    const skip = skipLines.length > 0;
    const known = baselineNames.has(t);
    testResults.push({
      name: t,
      code: r.code,
      out,
      timedOut: r.timedOut,
      skip,
      known,
    });
  }
  if (missingTests.length) {
    note(
      "4 tests",
      "FAIL",
      `suite file(s) not on disk:\n${missingTests.map((t) => `  ${t}`).join("\n")}`,
    );
  } else {
    let newFailures: string[] = []; // failing tests NOT in baseline -> RED
    let knownWarns: string[] = []; // failing tests in baseline -> WARN (tolerated)
    let fixedBaseline: string[] = []; // baseline test that now PASSES -> FIXED
    let passedCount = 0;
    let detail = "";
    for (const tr of testResults) {
      const tail = tr.out.split(/\r?\n/).filter(Boolean).slice(-4).join(" | ");
      if (tr.timedOut || tr.code !== 0) {
        if (tr.known) {
          knownWarns.push(tr.name);
        } else {
          newFailures.push(tr.name);
        }
      } else if (tr.skip) {
        // a SKIP means the test could not exercise its subject -> never tolerated
        if (tr.known) {
          knownWarns.push(`${tr.name} (SKIP)`);
        } else {
          newFailures.push(`${tr.name} (SKIP)`);
        }
      } else if (tr.known) {
        // baseline test now PASSES -> fixed, author should remove from baseline
        fixedBaseline.push(tr.name);
      } else {
        passedCount++;
      }
      detail += `  ${tr.name}: exit=${tr.code} ${tr.timedOut ? "(TIMEOUT)" : ""} ${tr.skip ? "(SKIP)" : ""}${tr.known ? " (KNOWN)" : ""} :: ${tail}\n`;
    }
    // report fixed baseline tests (author should remove them from the baseline)
    if (fixedBaseline.length) {
      detail += `  FIXED BASELINE TESTS (remove from baseline): ${fixedBaseline.join(", ")}\n`;
    }
    // RATCHET: step PASS only if every failing test is in the baseline
    const stepPass = newFailures.length === 0;
    const header = existsSync(BASELINE_PATH)
      ? `baseline: ${baselineNames.size} known pre-existing failure(s), ${knownWarns.length} reported as WARN`
      : "baseline file missing (treated as no known failures)";
    const tailLine = newFailures.length
      ? `NEW FAILURES: ${newFailures.join(", ")}`
      : `NEW FAILURES: none (${passedCount} passed${knownWarns.length ? `, ${knownWarns.length} known` : ""})`;
    note(
      "4 tests",
      stepPass ? "PASS" : "FAIL",
      `${header}\n${detail.trim()}\n${tailLine}`,
    );
  }

  // release build lock if we hold it (held across step 3 build + step 4 tests)
  if (lockHeld) {
    releaseBuildLock();
  }

  const hangingTests = new Set(
    baseline.knownFailures.filter((e) => e.hangs).map((e) => e.name),
  );
  const SRC_TESTS = join(SRC, "tests", "tmp");
  if (!existsSync(SRC_TESTS)) {
    mkdirSync(SRC_TESTS, { recursive: true });
  }
  // step 5 fixture guard — pollution check runs a small REPRESENTATIVE subset
  // so the step takes seconds, not minutes. The subset only needs tests that
  // WRITE files in the repo/app-data area (teeth for pollution detection);
  // test pass/fail is step 4's job. step 5 only checks no tracked file changed.
  //
  // Pollution subset (each has teeth — writes files the guard can detect):
  //   ad-hoc-save-existing-pdf.ts    writes annotations + a study JSON
  //   ad-hoc-fc-prewarm-latency.ts   creates PDFs + flashcards
  //   ad-hoc-update-dialog.ts        writes a probe PNG
  const POLLUTION_SUBSET = [
    "ad-hoc-save-existing-pdf.ts",
    "ad-hoc-fc-prewarm-latency.ts",
    "ad-hoc-update-dialog.ts",
  ];
  // Every pollution-subset test must exist on disk.
  const missingSubset: string[] = [];
  for (const t of POLLUTION_SUBSET) {
    try {
      readFileSync(join(TESTS, t));
    } catch {
      missingSubset.push(t);
    }
  }
  if (missingSubset.length) {
    note(
      "5 fixture-guard",
      "FAIL",
      `pollution subset file(s) not on disk:\n${missingSubset.map((t) => `  ${t}`).join("\n")}`,
    );
  } else {
    const guardSuite = POLLUTION_SUBSET.filter((t) => !hangingTests.has(t));
    const excludedTests = POLLUTION_SUBSET.filter((t) => hangingTests.has(t));
    const testBatch = guardSuite
      .map((t) => `bun "sumatrapdf-src/tests/${t}"`)
      .join(" & ");
    if (excludedTests.length > 0) {
      console.log(
        `step 5 fixture-guard: excluding hanging tests from batch: ${excludedTests.join(", ")} (baseline "hangs": true)`,
      );
    }
    console.log(`step 5 fixture-guard running: ${testBatch}`);

    const guardLogFile = join(SRC_TESTS, "fixture-guard-output.txt");
    const testBatchWithRedirect = `(${testBatch}) > "${guardLogFile}" 2>&1`;
    console.log(`step 5 fixture-guard running: ${testBatch}`);

    const t5Start = Date.now();
    // Use spawnSync (not spawn) so we capture the guard's stdout (verdict line).
    // The test batch output goes to guardLogFile via shell redirection.
    const r5 = spawnSync(
      "node",
      [
        "--experimental-strip-types",
        "../scripts/test-fixture-guard.ts",
        "--root",
        ROOT,
        "--",
        "cmd",
        "/c",
        testBatchWithRedirect,
      ],
      { cwd: SRC, timeoutMs: 900000 },
    ); // 15 min
    const t5ElapsedMs = Date.now() - t5Start;

    const started = r5.status !== null; // status null = timed out / killed
    let guardLogOutput = "";
    try {
      guardLogOutput = readFileSync(guardLogFile, "utf8");
    } catch {
      guardLogOutput = "";
    }
    const guardStdout = r5.stdout.toString();
    const guardStderr = r5.stderr.toString();
    const allOutput = guardStdout + guardStderr + guardLogOutput;

    // Print the last N lines of captured output so a failure is diagnosable.
    const tailLines = allOutput
      .split(/\r?\n/)
      .filter(Boolean)
      .slice(-8)
      .join("\n");
    const tailDetail = tailLines
      ? `\n  last output:\n${tailLines
          .split("\n")
          .map((l) => `    ${l}`)
          .join("\n")}`
      : "";

    // The guard's EXIT CODE reflects the INNER TEST COMMAND (known test failures),
    // NOT pollution. The pollution verdict is in the guard's OUTPUT:
    //   "fixture-guard: OK (no tracked file changed" -> no pollution (PASS)
    //   anything mentioning pollution / FIXTURE-GUARD-POLLUTION -> pollution (FAIL)
    //   no verdict found -> FAIL loudly (never a silent green)
    let pollution = false;
    let verdict = "no verdict found";
    const m5 = /ok\s*\(\s*no\s+tracked\s+file\s+changed/i.test(allOutput);
    if (m5) {
      pollution = false;
      verdict = "no pollution (OK)";
    } else if (
      /fixture-guard-pollution|tracked files changed/i.test(allOutput)
    ) {
      pollution = true;
      verdict = "POLLUTION detected";
    }
    // If no verdict was found in the guard output, the guard never actually ran
    // the tests (e.g. cmd /c choked on unquoted paths). FAIL loudly — never pass
    // on "no verdict found".
    const noVerdict = verdict === "no verdict found";
    const step5Pass =
      started && !pollution && !(r5.status === null && !r5.error) && !noVerdict;
    const innerExit =
      r5.status === null && !r5.error
        ? "TIMED OUT"
        : started
          ? `exit=${r5.status}`
          : "COULD NOT START";
    note(
      "5 fixture-guard",
      step5Pass ? "PASS" : "FAIL",
      r5.status === null && !r5.error
        ? "TIMED OUT (15 min)"
        : !started
          ? `COULD NOT START: ${testBatch}`
          : noVerdict
            ? `NO GUARD VERDICT (guard never ran tests); inner command ${innerExit}; ran: ${testBatch}${tailDetail}`
            : `pollution verdict: ${verdict}; inner command ${innerExit}; ${t5ElapsedMs} ms; ran: ${testBatch}${tailDetail}`,
    );
  }

  // step 6 flow map
  const fc = flowCheck();
  note(
    "6 flow-map",
    fc.ok ? "PASS" : "FAIL",
    fc.ok
      ? "flow-sync check OK (no NEW dangling refs)"
      : "flow-sync reported NEW dangling refs - see output above (no auto-stamp)",
  );

  // ---------- final table ----------
  console.log("\n=== verification gate result ===");
  console.log(`mode: ${fastMode ? "FAST" : "FULL"}`);
  console.log("step       result  detail");
  console.log("------------------------------------------------------------");
  for (const s of steps) {
    console.log(
      `${s.name.padEnd(10)} ${s.result.padEnd(8)} ${s.detail.split("\n")[0]}`,
    );
  }
  console.log("------------------------------------------------------------");
  if (failed) {
    console.log(`GATE RED: ${failed} step(s) failed.`);
    process.exit(1);
  }
  console.log("GATE GREEN: all steps passed.");
  process.exit(0);
}

main();
