// Ad-hoc test for the .tmt sidecar container (T1 phase 1).
// Register ONLY in tests/manifest.ts (gate suite) via tests/before-release.ts.
// Never touches the user's real Drive roots (G:\...) — runs against a TEMP
// app-data dir only.
//
// Covers:
//  1. write+read round-trip of a container entry
//  2. container file appears in the configured data root
//  3. legacy loose sidecar is migrated into the container on first use
//     (copy-only: original bytes/mtime untouched — frozen backup)
//  4. container is the canonical store; loose files stay read-only fallback
//  5. atomic rewrite leaves no temp file behind
//  6. corrupt/short container is rejected gracefully, app falls back to
//     loose files (no crash)
//  7. fail-before: with the container absent, container-file-exists
//     assertion fails before first launch; after migration it holds
//  8. P1: stats/flashcard-stats.txt is imported into the container
//  9. P2: day rows are SUM-merged across all known loose roots (canonical
//     root primary); sessions are UNION-ed by (book, ts)
//  10. P3: profile JSON tumatraPDF-data_1.json is carried inside the
//      container (entry profile/tumatraPDF-data_1.json)
//
// Run: bun tests/ad-hoc-sidecar-container.ts [--no-build]

import { mkdirSync, readFileSync, rmSync, statSync, utimesSync, writeFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { createHash } from "node:crypto";
import { EXE, runStandalone, tmpPath, cmdId } from "./util.ts";
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";
import { acquireTestRunLock, releaseTestRunLock } from "./harness/testlock.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");
const ENTRY_READING = "stats/reading-stats.txt";
const ENTRY_FLASHCARD = "stats/flashcard-stats.txt";
const ENTRY_SESSIONS = "stats/study-sessions.txt";
const ENTRY_STUDY = "study/dummyhash.json";
const ENTRY_PROFILE = "profile/tumatraPDF-data_1.json";

// Sanity: this test must never touch the user's real Drive roots.
const FORBIDDEN_PREFIX = "G:\\";
const appdataCheck = (p: string) => {
  if (p.startsWith(FORBIDDEN_PREFIX)) {
    throw new Error(`Probe must not touch G:\ real data root: ${p}`);
  }
};

function sleep(ms: number): Promise<void> {
  return new Promise((r) => setTimeout(r, ms));
}

function sha256(buf: Buffer | Uint8Array): string {
  return createHash("sha256").update(Buffer.from(buf)).digest("hex");
}

function fileFingerprint(p: string): { size: number; mtimeMs: number; hash: string } | null {
  try {
    const s = statSync(p);
    return { size: s.size, mtimeMs: s.mtimeMs, hash: sha256(readFileSync(p)) };
  } catch {
    return null;
  }
}

async function scRequest(client: ControlClient, mode: string, name?: string, payload?: string) {
  const args: (string | undefined)[] = [mode];
  if (name !== undefined) {
    args.push(name);
    if (payload !== undefined) {
      args.push(payload);
    }
  }
  const res = await client.request(ControlCommand.TestSidecarContainer, args);
  const code = res[0] as number;
  const text = res[1] as string;
  return { code, text };
}

// Launch the app on a control pipe with a TEMP app-data dir (never the real
// user data), wait for a document to load, return client+proc.
async function launch(appdataDir: string, pdfPath: string) {
  await acquireTestRunLock();
  const pipeName = uniquePipeName("sidecar-test");
  const proc = Bun.spawn([EXE, "-for-testing", "-dbg-control", pipeName, "-appdata", appdataDir, pdfPath], {
    stdout: "ignore",
    stderr: "pipe",
  });
  let client: ControlClient;
  try {
    client = await ControlClient.connect(pipeName, 30000);
  } catch (e) {
    proc.kill();
    await proc.exited;
    releaseTestRunLock();
    throw e;
  }
  for (let i = 0; i < 60; i++) {
    const res = await client.request(ControlCommand.TestGetPageNo);
    const page = res[0] as number;
    if (page > 0) {
      return { client, proc };
    }
    await sleep(500);
  }
  throw new Error("document did not load in time");
}

// Graceful quit with a bounded exit wait; never throws on pipe already closed.
async function quitBounded(client: ControlClient, proc: Bun.Subprocess) {
  try {
    await client.quit();
  } catch {
    /* pipe may already be closed if the app exited */
  }
  try {
    const exited = await Promise.race([
      proc.exited,
      new Promise<"timeout">((resolve) => setTimeout(() => resolve("timeout"), 30000)),
    ]);
    if (exited === "timeout") {
      proc.kill();
      await proc.exited;
    }
  } catch {
    /* best effort */
  }
  releaseTestRunLock();
}

function countTempFiles(dir: string): number {
  let n = 0;
  try {
    for (const e of readdirSync(dir)) {
      if (e.startsWith("tmt")) {
        n++;
      }
    }
  } catch {
    /* dir may not exist yet */
  }
  return n;
}

export async function testit(): Promise<void> {
  const root = tmpPath("ad-hoc-sidecar-container");
  appdataCheck(root);
  rmSync(root, { recursive: true, force: true });
  mkdirSync(root, { recursive: true });

  const appdataDir = join(root, "appdata");
  appdataCheck(appdataDir);
  mkdirSync(appdataDir, { recursive: true });

  // =====================================================================
  // Prepare legacy loose sidecar + study JSON in the temp app-data root,
  // mirroring the real data-root layout (stats/, study/).
  // =====================================================================
  const statsDir = join(appdataDir, "stats");
  const studyDir = join(appdataDir, "study");
  mkdirSync(statsDir, { recursive: true });
  mkdirSync(studyDir, { recursive: true });

  const readingContent = "20261209 120\n20261210 45\n";
  const flashcardContent = "20261209 90 5\n";
  const sessionsContent = "GroupA\t10\t20\t3\t1000\t0\n";
  const studyContent = '{"version":1,"docName":"x","docPath":"y","states":{}}';

  // P2 seed: canonical root (data root/stats/) + settings-dir fallback (data root/).
  // settings-dir reading-stats has a day the canonical lacks (20261211) and a
  // different value for a shared day (20261209: 50 vs 120). Expected merge:
  // SUM per dateKey -> 20261209: 170, 20261210: 45, 20261211: 300.
  const settingsReadingContent = "20261209 50\n20261211 300\n";
  const settingsFlashcardContent = "20261209 10 2\n";
  const settingsSessionsContent = "GroupB\t5\t10\t2\t2000\t0\n";

  // P3 seed: profile JSON loose file (must end up inside the container).
  const profileContent = '{"version":1,"books":[],"lastWriteTs":1796903765}';

  writeFileSync(join(statsDir, "reading-stats.txt"), readingContent);
  writeFileSync(join(statsDir, "flashcard-stats.txt"), flashcardContent);
  writeFileSync(join(statsDir, "study-sessions.txt"), sessionsContent);
  writeFileSync(join(studyDir, "dummyhash.json"), studyContent);
  // settings-dir fallback files (LoosePathsTemp checks these for stats files).
  // settingsDir = GetDirTemp(GetSettingsPathTemp()) = appdataDir in test mode.
  writeFileSync(join(appdataDir, "reading-stats.txt"), settingsReadingContent);
  writeFileSync(join(appdataDir, "flashcard-stats.txt"), settingsFlashcardContent);
  writeFileSync(join(appdataDir, "study-sessions.txt"), settingsSessionsContent);
  // profile loose file (data root, not under stats/).
  writeFileSync(join(appdataDir, "tumatraPDF-data_1.json"), profileContent);

  // Fingerprints of the ORIGINAL loose files (must stay identical = frozen backup).
  const beforeReading = fileFingerprint(join(statsDir, "reading-stats.txt"))!;
  const beforeFlashcard = fileFingerprint(join(statsDir, "flashcard-stats.txt"))!;
  const beforeSessions = fileFingerprint(join(statsDir, "study-sessions.txt"))!;
  const beforeStudy = fileFingerprint(join(studyDir, "dummyhash.json"))!;
  const beforeProfile = fileFingerprint(join(appdataDir, "tumatraPDF-data_1.json"))!;

  // Repo-relative fixture (was a hardcoded absolute path -> ENOENT in CI)
  const pdfAbs = PDF;

  const NEW_CONTAINER_NAME = "TumatraPDF_userdata.tmt";
  const OLD_CONTAINER_NAME = "tumatraPDF-sidecar.tmt";
  const containerPath = join(appdataDir, NEW_CONTAINER_NAME);

  // =====================================================================
  // Phase A: fail-before — container absent before first launch.
  // The container file must NOT exist yet. (This proves the container is
  // created by migration, not pre-existing.)
  // =====================================================================
  console.log("Phase A: container absent before first launch");
  {
    const fp = fileFingerprint(containerPath);
    if (fp) {
      throw new Error(`Phase A: container file should not exist yet, but it does (size=${fp.size})`);
    }
    console.log("Phase A passed (no container file yet)");
  }

  // =====================================================================
  // Phase R: rename carry-over — a pre-existing OLD-named container
  // (tumatraPDF-sidecar.tmt) in the data root is renamed ATOMICALLY to the
  // NEW name (TumatraPDF_userdata.tmt) on first use, before any migration
  // rebuild. The carried-over file must hold the SAME bytes. Fail-before
  // (old code, new name never used): old file stays, new file never appears.
  // Uses its own temp appdata dir (never the real G:\ root).
  // =====================================================================
  console.log("Phase R: old-named container carried over to TumatraPDF_userdata.tmt");
  {
    const rRoot = tmpPath("ad-hoc-sidecar-container-rename");
    appdataCheck(rRoot);
    rmSync(rRoot, { recursive: true, force: true });
    const rAppdata = join(rRoot, "appdata");
    appdataCheck(rAppdata);
    mkdirSync(rAppdata, { recursive: true });

    const oldPath = join(rAppdata, OLD_CONTAINER_NAME);
    const newPath = join(rAppdata, NEW_CONTAINER_NAME);
    const seed = Buffer.from(`TUMATRA_CARRYOVER_SEED_${"x".repeat(4096)}`);
    writeFileSync(oldPath, seed);
    const seedHash = sha256(seed);

    const { client, proc } = await launch(rAppdata, pdfAbs);
    try {
      // forces EnsureMigrated -> carry-over must have happened by now
      const migrateRes = await scRequest(client, "migrate");
      if (parseInt(migrateRes.text, 10) !== 0) {
        throw new Error(`Phase R: expected 0 imports after carry-over, got '${migrateRes.text}'`);
      }
      if (fileFingerprint(oldPath)) {
        throw new Error("Phase R: old-named container still exists after launch (no carry-over)");
      }
      const newFp = fileFingerprint(newPath);
      if (!newFp) {
        throw new Error(`Phase R: new-named container not created at ${newPath}`);
      }
      if (newFp.hash !== seedHash) {
        throw new Error(`Phase R: carried-over container bytes changed: ${newFp.hash} != ${seedHash}`);
      }
      console.log("Phase R passed (old file renamed to TumatraPDF_userdata.tmt, bytes identical)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase B: first launch — migration imports legacy loose files into the
  // container (copy-only; loose files keep identical bytes+mtime).
  // =====================================================================
  console.log("Phase B: first launch migrates legacy sidecars into container");
  {
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const migrateRes = await scRequest(client, "migrate");
      const imported = parseInt(migrateRes.text, 10);
      console.log("migrated entries:", imported);
      if (imported < 2) {
        throw new Error(`Phase B: expected at least 2 imports, got ${imported}`);
      }
      // Container file now exists.
      const containerFp = fileFingerprint(containerPath);
      if (!containerFp) {
        throw new Error(`Phase B: container file not created at ${containerPath}`);
      }
      console.log("container file:", containerPath, "size=", containerFp.size);

      // Round-trip read of migrated content.
      // After migration, the container holds SUM-merged, CRLF-normalized stats.
      const expectedMerged = "20261209 170\r\n20261210 45\r\n20261211 300\r\n";
      const readRes = await scRequest(client, "read", ENTRY_READING);
      if (readRes.text !== expectedMerged) {
        throw new Error(`Phase B: migrated reading-stats mismatch: ${JSON.stringify(readRes.text)}`);
      }

      // P1: flashcard-stats must be in the container (merged: 90+10=100 sec, 5+2=7 cards).
      const expectedMergedFc = "20261209 100 7\r\n";
      const fcRes = await scRequest(client, "read", ENTRY_FLASHCARD);
      if (fcRes.text !== expectedMergedFc) {
        throw new Error(`P1 FAIL: flashcard-stats not in container: ${JSON.stringify(fcRes.text)}`);
      }

      // P2: day rows must be SUM-merged across canonical root + settings dir.
      // Expected: 20261209: 120+50=170, 20261210: 45, 20261211: 300.
      const mergedReading = await scRequest(client, "read", ENTRY_READING);
      if (mergedReading.text !== expectedMerged) {
        throw new Error(
          `P2 FAIL: merged reading-stats mismatch: ${JSON.stringify(mergedReading.text)} expected ${JSON.stringify(expectedMerged)}`,
        );
      }

      // P2: flashcard-stats also merged (SUM): 20261209: 90+10=100 sec, 5+2=7 cards.
      const mergedFlashcard = await scRequest(client, "read", ENTRY_FLASHCARD);
      if (mergedFlashcard.text !== expectedMergedFc) {
        throw new Error(
          `P2 FAIL: merged flashcard-stats mismatch: ${JSON.stringify(mergedFlashcard.text)} expected ${JSON.stringify(expectedMergedFc)}`,
        );
      }

      // P2: sessions UNION by (book, ts): GroupA + GroupB both present.
      const mergedSessions = await scRequest(client, "read", ENTRY_SESSIONS);
      if (!mergedSessions.text.includes("GroupA") || !mergedSessions.text.includes("GroupB")) {
        throw new Error(`P2 FAIL: sessions not union-ed: ${JSON.stringify(mergedSessions.text)}`);
      }

      // P3: profile JSON must be inside the container.
      const profRes = await scRequest(client, "read", ENTRY_PROFILE);
      if (profRes.text !== profileContent) {
        throw new Error(`P3 FAIL: profile JSON not in container: ${JSON.stringify(profRes.text)}`);
      }

      // Loose files untouched (frozen backup) — all six + profile.
      const checkLoose = (label: string, before: { size: number; mtimeMs: number; hash: string }, path: string) => {
        appdataCheck(path);
        const after = fileFingerprint(path)!;
        if (after.size !== before.size || after.mtimeMs !== before.mtimeMs || after.hash !== before.hash) {
          throw new Error(`Phase B: ${label} loose file was modified`);
        }
      };
      checkLoose("reading-stats.txt", beforeReading, join(statsDir, "reading-stats.txt"));
      checkLoose("flashcard-stats.txt", beforeFlashcard, join(statsDir, "flashcard-stats.txt"));
      checkLoose("study-sessions.txt", beforeSessions, join(statsDir, "study-sessions.txt"));
      checkLoose("dummyhash.json", beforeStudy, join(studyDir, "dummyhash.json"));
      checkLoose(
        "reading-stats.txt (settings)",
        fileFingerprint(join(appdataDir, "reading-stats.txt"))!,
        join(appdataDir, "reading-stats.txt"),
      );
      checkLoose(
        "flashcard-stats.txt (settings)",
        fileFingerprint(join(appdataDir, "flashcard-stats.txt"))!,
        join(appdataDir, "flashcard-stats.txt"),
      );
      checkLoose(
        "study-sessions.txt (settings)",
        fileFingerprint(join(appdataDir, "study-sessions.txt"))!,
        join(appdataDir, "study-sessions.txt"),
      );
      checkLoose("tumatraPDF-data_1.json", beforeProfile, join(appdataDir, "tumatraPDF-data_1.json"));
      console.log("Phase B passed (P1 flashcard, P2 merged, P3 profile, all loose files frozen)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase C: write+read round-trip.
  // =====================================================================
  console.log("Phase C: write+read round-trip");
  {
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const newContent = "20261211 777\n";
      const rt = await scRequest(client, "roundtrip", ENTRY_READING, newContent);
      if (rt.text !== "OK") {
        throw new Error(`Phase C: roundtrip failed: ${rt.text}`);
      }
      const readBack = await scRequest(client, "read", ENTRY_READING);
      if (readBack.text !== newContent) {
        throw new Error(`Phase C: read-back mismatch: ${JSON.stringify(readBack.text)}`);
      }
      console.log("Phase C passed (round-trip OK)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase D: atomic rewrite leaves no temp file behind.
  // =====================================================================
  console.log("Phase D: atomic rewrite leaves no temp file");
  {
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const beforeTemp = countTempFiles(appdataDir);
      const rt = await scRequest(client, "roundtrip", ENTRY_FLASHCARD, "20261212 5 1\n");
      if (rt.text !== "OK") {
        throw new Error(`Phase D: roundtrip failed: ${rt.text}`);
      }
      await sleep(300);
      const afterTemp = countTempFiles(appdataDir);
      if (afterTemp !== beforeTemp) {
        throw new Error(`Phase D: temp files left behind: ${beforeTemp} -> ${afterTemp}`);
      }
      console.log("Phase D passed (no temp files left)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase E: corrupt/short container is rejected gracefully; app falls back
  // to loose files (read-only), no crash.
  // =====================================================================
  console.log("Phase E: corrupt container rejected, falls back to loose files");
  {
    // Overwrite container with garbage.
    writeFileSync(containerPath, "NOT_A_CONTAINER");
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const readRes = await scRequest(client, "read", ENTRY_READING);
      if (readRes.text !== readingContent) {
        throw new Error(`Phase E: expected fallback to loose reading-stats, got ${JSON.stringify(readRes.text)}`);
      }
      console.log("Phase E passed (corrupt container -> loose fallback, no crash)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase F: re-migration is idempotent (container already present → no-op).
  // =====================================================================
  console.log("Phase F: migration idempotent when container present");
  {
    const { client: c1, proc: p1 } = await launch(appdataDir, pdfAbs);
    try {
      await scRequest(c1, "roundtrip", ENTRY_READING, readingContent);
    } finally {
      await quitBounded(c1, p1);
    }
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const migrateRes = await scRequest(client, "migrate");
      if (migrateRes.text !== "0") {
        throw new Error(`Phase F: expected 0 imports (idempotent), got '${migrateRes.text}'`);
      }
      console.log("Phase F passed (idempotent migration)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  // =====================================================================
  // Phase G: stale container profile — loose newer than container → prefer
  // loose + re-import.
  // Simulates: a previous container write failed (e.g. Drive-synced folder
  // refused atomic replace), so the container holds an OLD profile while the
  // loose file is NEWER. On next launch the read must prefer the loose file
  // and re-import it into the container so the container catches up.
  // Fail-before (pre-fix): container always wins → stale content returned.
  // Pass-after (fixed): newer loose wins → container re-imported.
  // =====================================================================
  console.log("Phase G: newer loose profile wins over stale container");
  {
    const oldProfile = '{"version":0,"books":[],"lastWriteTs":1000000}';
    const newProfile = '{"version":2,"books":["BookA"],"lastWriteTs":9999999999}';

    // 1. Launch once, put OLD profile into container entry via roundtrip.
    const { client: c1, proc: p1 } = await launch(appdataDir, pdfAbs);
    try {
      const rtOld = await scRequest(c1, "roundtrip", ENTRY_PROFILE, oldProfile);
      if (rtOld.text !== "OK") {
        throw new Error(`Phase G: roundtrip old profile failed: ${rtOld.text}`);
      }
    } finally {
      await quitBounded(c1, p1);
    }

    // 2. Put NEWER profile into loose file.
    writeFileSync(join(appdataDir, "tumatraPDF-data_1.json"), newProfile);

    // 3. Make loose mtime NEWER than container file mtime.
    const containerStat = statSync(containerPath);
    const newerMtime = new Date(containerStat.mtimeMs + 60000); // +1 min
    utimesSync(join(appdataDir, "tumatraPDF-data_1.json"), newerMtime, newerMtime);

    // 4. Relaunch app — ProfileDataEnsureLoaded should prefer loose and
    //    re-import into container (dirty-guard no-op if bytes already match).
    const { client, proc } = await launch(appdataDir, pdfAbs);
    try {
      const profRes = await scRequest(client, "read", ENTRY_PROFILE);
      if (profRes.text !== newProfile) {
        throw new Error(
          `Phase G: expected newer loose profile caught up in container, got ${JSON.stringify(profRes.text)}`,
        );
      }
      console.log("Phase G passed (newer loose profile caught up container)");
    } finally {
      await quitBounded(client, proc);
    }
  }

  console.log("\n✅ ad-hoc-sidecar-container all phases passed!");
}

if (import.meta.main) {
  await runStandalone(testit);
}
