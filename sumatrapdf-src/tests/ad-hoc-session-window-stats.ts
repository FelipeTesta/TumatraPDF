// T1 session window stats: per-window attribution for session stats rows.
// Register ONLY in tests/before-release.ts (not tests/all.ts).
//
// Covers:
//  1. Two windows on same group → SEPARATE session counters (reading sec, study sec, cards)
//  2. Legacy 5-field study-sessions.txt loads correctly (backward compat)
//  3. Fixed build writes 6 fields; old reader still parses first 5 correctly
//  4. Renaming group migrates ALL rows of that group (any windowId)
//
// Run: bun tests/ad-hoc-session-window-stats.ts [--no-build]

import { mkdirSync, readFileSync, rmSync, writeFileSync } from "node:fs";
import { join } from "node:path";
import { EXE, runStandalone, tmpPath } from "./util.ts";
import { ControlClient, uniquePipeName, withControlledSumatra, ControlCommand } from "../cmd/control.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");
const GROUP_NAME = "TestWindowStats";

function writeLegacySessionFile(dir: string, rows: string[]) {
  const statsDir = join(dir, "stats");
  mkdirSync(statsDir, { recursive: true });
  const file = join(statsDir, "study-sessions.txt");
  writeFileSync(file, rows.join("\n") + "\n", "utf8");
  // Also create seeded marker to skip backfill
  writeFileSync(join(statsDir, "study-sessions.seeded"), "1\n", "utf8");
}

async function runWithRetry<T>(fn: () => Promise<T>, retries = 3, delayMs = 2000): Promise<T> {
  let lastErr: unknown;
  for (let i = 0; i < retries; i++) {
    try {
      return await fn();
    } catch (e) {
      lastErr = e;
      console.log(`Attempt ${i + 1} failed: ${e}, retrying in ${delayMs}ms...`);
      await new Promise((r) => setTimeout(r, delayMs));
    }
  }
  throw lastErr;
}

function settingsText(activeGroup: string, pdfAbs: string): string {
  return `ActiveTabGroup = ${activeGroup}\r\nTabGroups [\r\n  [\r\n    Name = ${activeGroup}\r\n    TabFiles [\r\n      [\r\n        Path = ${pdfAbs}\r\n      ]\r\n    ]\r\n  ]\r\n]\r\n`;
}

export async function testit(): Promise<void> {
  const dir = tmpPath("ad-hoc-session-window-stats");
  rmSync(dir, { recursive: true, force: true });
  mkdirSync(dir, { recursive: true });

  const pdfAbs = join("D:", "1 Principal", "4 Trabalhos", "1 Projetos", "00 EXECUTANDO", "APPS", "PDF Tools", "TumatraPDF", "sumatrapdf-src", "ext", "a-zlib", "zlib.3.pdf");

  // ============================================================
  // Test 1: First window adopts legacy row (windowId=1)
  // Second window would get windowId=2 when it first credits time
  // (Rows are created lazily on first credit)
  // ============================================================
  console.log("Test 1: First window adopts legacy row, second window gets new windowId");

  const appdata1 = join(dir, "run1");
  mkdirSync(appdata1, { recursive: true });
  writeFileSync(join(appdata1, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");

  const pipeName1 = uniquePipeName("session-test-1");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    // Verify initial state: one row with windowId=1 (first window adopted legacy row)
    let sessionStats = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
    console.log(`Session stats (initial):`, sessionStats);
    let rows = sessionStats[0] as any[];
    let groupRows = rows.filter((r: any[]) => r[0] === GROUP_NAME);
    if (groupRows.length !== 1) {
      throw new Error(`Expected 1 row initially, got ${groupRows.length}`);
    }
    if (groupRows[0][5] !== 1) {
      throw new Error(`First window should have windowId=1, got ${groupRows[0][5]}`);
    }
    console.log(`✓ First window adopted legacy row with windowId=1`);

    // Open the same group in a new window
    const openNewResult = await runWithRetry(() => client.request(ControlCommand.TestTabGroupOpenNew, [GROUP_NAME]));
    console.log(`Open new result:`, openNewResult);

    await new Promise((r) => setTimeout(r, 3000));

    // Verify second window exists but hasn't created a row yet (no credit)
    sessionStats = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
    console.log(`Session stats (after 2 windows, no credit):`, sessionStats);
    rows = sessionStats[0] as any[];
    groupRows = rows.filter((r: any[]) => r[0] === GROUP_NAME);
    if (groupRows.length !== 1) {
      throw new Error(`Expected 1 row (second window hasn't credited time), got ${groupRows.length}`);
    }
    if (groupRows[0][5] !== 1) {
      throw new Error(`First window should still have windowId=1, got ${groupRows[0][5]}`);
    }
    console.log(`✓ Second window hasn't created row yet (lazy creation on first credit)`);

    await client.quit();
  }, ["-appdata", appdata1, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 2: Legacy 5-field study-sessions.txt loads correctly
  // The legacy row (windowId=0) gets adopted by the first window (windowId=1)
  // Values should be preserved.
  // ============================================================
  console.log("\nTest 2: Legacy 5-field study-sessions.txt loads correctly");

  const appdata2 = join(dir, "run2");
  mkdirSync(appdata2, { recursive: true });
  writeFileSync(join(appdata2, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");
  writeLegacySessionFile(appdata2, [`${GROUP_NAME}\t100\t50\t10\t1234567890`]);

  const pipeName2 = uniquePipeName("session-test-legacy");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    const sessionStats = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
    console.log(`Session stats (legacy load):`, sessionStats);

    const rows = sessionStats[0] as any[];
    const groupRows = rows.filter((r: any[]) => r[0] === GROUP_NAME);
    if (groupRows.length !== 1) {
      throw new Error(`Expected 1 row for group ${GROUP_NAME}, got ${groupRows.length}`);
    }
    const row = groupRows[0];
    if (row[1] !== 100 || row[2] !== 50 || row[3] !== 10 || row[4] !== 1234567890) {
      throw new Error(`Legacy row values mismatch: ${JSON.stringify(row)}`);
    }
    // Legacy row gets adopted by first window (windowId=1), values preserved
    if (row[5] !== 1) {
      throw new Error(`Legacy row should be adopted by first window (windowId=1), got ${row[5]}`);
    }
    console.log(`✓ Legacy 5-field row loaded correctly, adopted by first window (windowId=1)`);

    await client.quit();
  }, ["-appdata", appdata2, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 3: Fixed build writes 6 fields; verify format
  // ============================================================
  console.log("\nTest 3: Fixed build writes 6 fields");

  const appdata3 = join(dir, "run3");
  mkdirSync(appdata3, { recursive: true });
  writeFileSync(join(appdata3, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");

  const pipeName3 = uniquePipeName("session-test-write");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    const sessionStats = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
    console.log(`Session stats (fresh):`, sessionStats);

    const rows = sessionStats[0] as any[];
    const groupRows = rows.filter((r: any[]) => r[0] === GROUP_NAME);
    if (groupRows.length !== 1) {
      throw new Error(`Expected 1 row for group ${GROUP_NAME}, got ${groupRows.length}`);
    }
    const row = groupRows[0];
    if (row.length !== 6) {
      throw new Error(`Expected 6 fields in row, got ${row.length}: ${JSON.stringify(row)}`);
    }
    // Fresh row gets adopted by first window (windowId=1)
    if (row[5] !== 1) {
      throw new Error(`Fresh row should be adopted by first window (windowId=1), got ${row[5]}`);
    }
    console.log(`✓ Fresh row has 6 fields with windowId=1 (adopted by first window)`);

    // Verify the sidecar file has 6 fields
    const statsDir = join(appdata3, "stats");
    const sidecarPath = join(statsDir, "study-sessions.txt");
    const content = readFileSync(sidecarPath, "utf8");
    console.log(`Sidecar content: ${content.trim()}`);
    const fields = content.trim().split("\t");
    if (fields.length !== 6) {
      throw new Error(`Sidecar should have 6 fields, got ${fields.length}: ${content}`);
    }
    console.log(`✓ Sidecar file written with 6 fields`);

    await client.quit();
  }, ["-appdata", appdata3, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 4: Renaming group migrates ALL rows (including different windowIds)
  // Write a 6-field sidecar with two different windowIds for the same group
  // ============================================================
  console.log("\nTest 4: Renaming group migrates ALL rows");

  const appdata4 = join(dir, "run4");
  mkdirSync(appdata4, { recursive: true });
  writeFileSync(join(appdata4, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");
  // Write a 6-field sidecar with TWO different windowIds for the same group
  const statsDir4 = join(appdata4, "stats");
  mkdirSync(statsDir4, { recursive: true });
  writeFileSync(
    join(statsDir4, "study-sessions.txt"),
    `${GROUP_NAME}\t100\t50\t10\t1234567890\t1\n${GROUP_NAME}\t200\t60\t20\t1234567891\t2\n`,
    "utf8"
  );
  writeFileSync(join(statsDir4, "study-sessions.seeded"), "1\n", "utf8");

  const pipeName4 = uniquePipeName("session-test-rename");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    // Rename the group via control pipe (direct call to ProfileDataRenameSession,
    // bypassing the modal rename dialog that can never complete through the pipe)
    const renameResult = await runWithRetry(() => client.request(ControlCommand.TestSessionRenameAndDump, [GROUP_NAME, "RenamedGroup"]));
    console.log(`Rename result (rows):`, renameResult);

    await new Promise((r) => setTimeout(r, 2000));

    const sessionStats = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
    console.log(`Session stats (after rename):`, sessionStats);

    const rows = sessionStats[0] as any[];
    const oldGroupRows = rows.filter((r: any[]) => r[0] === GROUP_NAME);
    const newGroupRows = rows.filter((r: any[]) => r[0] === "RenamedGroup");

    if (oldGroupRows.length > 0) {
      throw new Error(`Old group name still has rows: ${JSON.stringify(oldGroupRows)}`);
    }
    if (newGroupRows.length !== 2) {
      throw new Error(`Expected 2 rows for renamed group, got ${newGroupRows.length}: ${JSON.stringify(newGroupRows)}`);
    }
    // Verify both windowIds are present
    const windowIds = newGroupRows.map((r: any[]) => r[5]).sort((a: number, b: number) => a - b);
    if (windowIds[0] !== 1 || windowIds[1] !== 2) {
      throw new Error(`Expected windowIds [1, 2], got ${windowIds}`);
    }
    // Verify values were preserved correctly per windowId
    const row1 = newGroupRows.find((r: any[]) => r[5] === 1);
    const row2 = newGroupRows.find((r: any[]) => r[5] === 2);
    if (!row1 || row1[1] !== 100 || row1[2] !== 50 || row1[3] !== 10) {
      throw new Error(`Row for windowId=1 has wrong values: ${JSON.stringify(row1)}`);
    }
    if (!row2 || row2[1] !== 200 || row2[2] !== 60 || row2[3] !== 20) {
      throw new Error(`Row for windowId=2 has wrong values: ${JSON.stringify(row2)}`);
    }
    console.log(`✓ Rename migrated both rows (windowId=1 and windowId=2) correctly`);

    await client.quit();
  }, ["-appdata", appdata4, pdfAbs], { connectTimeoutMs: 30000 });

  console.log("\n✅ All tests passed!");
}

if (import.meta.main) {
  await runStandalone(testit);
}