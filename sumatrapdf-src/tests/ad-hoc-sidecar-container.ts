// Ad-hoc test for the .tmt sidecar container (T1 phase 1).
// Register ONLY in tests/before-release.ts (not tests/all.ts).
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
//
// Run: bun tests/ad-hoc-sidecar-container.ts [--no-build]

import { mkdirSync, readFileSync, rmSync, statSync, writeFileSync, readdirSync } from "node:fs";
import { join } from "node:path";
import { createHash } from "node:crypto";
import { EXE, runStandalone, tmpPath, cmdId } from "./util.ts";
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");
const ENTRY_READING = "stats/reading-stats.txt";
const ENTRY_FLASHCARD = "stats/flashcard-stats.txt";
const ENTRY_SESSIONS = "stats/study-sessions.txt";
const ENTRY_STUDY = "study/dummyhash.json";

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
  const pipeName = uniquePipeName("sidecar-test");
  const proc = Bun.spawn(
    [EXE, "-for-testing", "-dbg-control", pipeName, "-appdata", appdataDir, pdfPath],
    { stdout: "ignore", stderr: "pipe" },
  );
  const client = await ControlClient.connect(pipeName, 30000);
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
  rmSync(root, { recursive: true, force: true });
  mkdirSync(root, { recursive: true });

  const appdataDir = join(root, "appdata");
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

  writeFileSync(join(statsDir, "reading-stats.txt"), readingContent);
  writeFileSync(join(statsDir, "flashcard-stats.txt"), flashcardContent);
  writeFileSync(join(statsDir, "study-sessions.txt"), sessionsContent);
  writeFileSync(join(studyDir, "dummyhash.json"), studyContent);

  // Fingerprints of the ORIGINAL loose files (must stay identical = frozen backup).
  const beforeReading = fileFingerprint(join(statsDir, "reading-stats.txt"))!;
  const beforeFlashcard = fileFingerprint(join(statsDir, "flashcard-stats.txt"))!;
  const beforeSessions = fileFingerprint(join(statsDir, "study-sessions.txt"))!;
  const beforeStudy = fileFingerprint(join(studyDir, "dummyhash.json"))!;

  const pdfAbs = join("D:", "1 Principal", "4 Trabalhos", "1 Projetos", "00 EXECUTANDO",
    "APPS", "PDF Tools", "TumatraPDF", "sumatrapdf-src", PDF);

  const containerPath = join(appdataDir, "tumatraPDF-sidecar.tmt");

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
      const readRes = await scRequest(client, "read", ENTRY_READING);
      if (readRes.text !== readingContent) {
        throw new Error(`Phase B: migrated reading-stats mismatch: ${JSON.stringify(readRes.text)}`);
      }

      // Loose files untouched (frozen backup) — all four.
      const checkLoose = (label: string, before: { size: number; mtimeMs: number; hash: string }, path: string) => {
        const after = fileFingerprint(path)!;
        if (after.size !== before.size || after.mtimeMs !== before.mtimeMs || after.hash !== before.hash) {
          throw new Error(`Phase B: ${label} loose file was modified`);
        }
      };
      checkLoose("reading-stats.txt", beforeReading, join(statsDir, "reading-stats.txt"));
      checkLoose("flashcard-stats.txt", beforeFlashcard, join(statsDir, "flashcard-stats.txt"));
      checkLoose("study-sessions.txt", beforeSessions, join(statsDir, "study-sessions.txt"));
      checkLoose("dummyhash.json", beforeStudy, join(studyDir, "dummyhash.json"));
      console.log("Phase B passed (migration copy-only, all loose files frozen)");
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

  console.log("\n✅ ad-hoc-sidecar-container all phases passed!");
}

if (import.meta.main) {
  await runStandalone(testit);
}
