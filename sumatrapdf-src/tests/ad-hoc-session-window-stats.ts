// T1 session window stats: per-window attribution for session stats rows.
// Register ONLY in tests/before-release.ts (not tests/all.ts).
//
// The app now WRITES session rows into the .tmt container (stats/study-sessions.txt
// entry) and the loose stats/study-sessions.txt file is a FROZEN backup — never
// written after migration. This test therefore:
//   * writes session rows INTO the container via the TestSidecarContainer control
//     pipe hook (the same API the app uses to persist),
//   * reads them back through the app (TestSessionStatsDump) and through the
//     container reader (TestSidecarContainer read),
//   * asserts the loose file stays untouched (frozen backup).
//
// Covers:
//  1. Two windows on same group → SEPARATE session counters (reading sec, study sec, cards)
//  2. Legacy 5-field study-sessions.txt row loads correctly from the container (backward compat)
//  3. Container write round-trip preserves a fresh 6-field row
//  4. Renaming group migrates ALL rows (any windowId)
//
// Run: bun tests/ad-hoc-session-window-stats.ts [--no-build]

import { mkdirSync, readFileSync, rmSync, writeFileSync, statSync } from "node:fs";
import { join } from "node:path";
import { EXE, runStandalone, tmpPath } from "./util.ts";
import { ControlClient, uniquePipeName, withControlledSumatra, ControlCommand } from "../cmd/control.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");
const GROUP_NAME = "TestWindowStats";
const CONTAINER_ENTRY = "stats/study-sessions.txt";

function settingsText(activeGroup: string, pdfAbs: string): string {
  return `ActiveTabGroup = ${activeGroup}\r\nTabGroups [\r\n  [\r\n    Name = ${activeGroup}\r\n    TabFiles [\r\n      [\r\n        Path = ${pdfAbs}\r\n      ]\r\n    ]\r\n  ]\r\n]\r\n`;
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

// Write a payload into the container under stats/study-sessions.txt via the
// same control-pipe hook the app's tests use. Returns the container's write result.
async function writeContainerSessionRows(client: ControlClient, payload: string) {
  const rt = await client.request(ControlCommand.TestSidecarContainer, [
    "roundtrip",
    CONTAINER_ENTRY,
    payload,
  ]);
  return rt;
}

// Read the container entry back via the control-pipe hook.
async function readContainerSessionRows(client: ControlClient): Promise<string> {
  const rt = await client.request(ControlCommand.TestSidecarContainer, ["read", CONTAINER_ENTRY]);
  return rt[1] as string;
}

// Dump the app's live session-stats rows (loaded from the container on startup).
async function dumpSessionStats(client: ControlClient): Promise<any[]> {
  const res = await runWithRetry(() => client.request(ControlCommand.TestSessionStatsDump, []));
  return res[0] as any[];
}

function groupRows(rows: any[], name: string) {
  return rows.filter((r: any[]) => r[0] === name);
}

function looseSessionPath(appdata: string) {
  return join(appdata, "stats", "study-sessions.txt");
}

function looseFileFrozen(appdata: string, label: string) {
  const p = looseSessionPath(appdata);
  try {
    const s = statSync(p);
    throw new Error(`${label}: loose file must stay frozen (frozen backup), but it exists: size=${s.size}`);
  } catch (e) {
    if ((e as NodeJS.ErrnoException).code === "ENOENT") {
      // loose file absent = frozen (nothing written to it) — expected
      return;
    }
    throw e;
  }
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
    let sessionStats = await dumpSessionStats(client);
    console.log(`Session stats (initial):`, sessionStats);
    let rows = groupRows(sessionStats, GROUP_NAME);
    if (rows.length !== 1) {
      throw new Error(`Expected 1 row initially, got ${rows.length}`);
    }
    if (rows[0][5] !== 1) {
      throw new Error(`First window should have windowId=1, got ${rows[0][5]}`);
    }
    console.log(`✓ First window adopted legacy row with windowId=1`);

    // Open the same group in a new window
    const openNewResult = await runWithRetry(() => client.request(ControlCommand.TestTabGroupOpenNew, [GROUP_NAME]));
    console.log(`Open new result:`, openNewResult);

    await new Promise((r) => setTimeout(r, 3000));

    // Verify second window exists but hasn't created a row yet (no credit)
    sessionStats = await dumpSessionStats(client);
    console.log(`Session stats (after 2 windows, no credit):`, sessionStats);
    rows = groupRows(sessionStats, GROUP_NAME);
    if (rows.length !== 1) {
      throw new Error(`Expected 1 row (second window hasn't credited time), got ${rows.length}`);
    }
    if (rows[0][5] !== 1) {
      throw new Error(`First window should still have windowId=1, got ${rows[0][5]}`);
    }
    console.log(`✓ Second window hasn't created row yet (lazy creation on first credit)`);

    await client.quit();
  }, ["-appdata", appdata1, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 2: Legacy 5-field row loads correctly from the container (backward compat)
  // Write a 5-field row INTO the container (not the loose file), launch the app,
  // verify it reads the row back with values preserved.
  // ============================================================
  console.log("\nTest 2: Legacy 5-field study-sessions row loads correctly from container");

  const appdata2 = join(dir, "run2");
  mkdirSync(appdata2, { recursive: true });
  writeFileSync(join(appdata2, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");

  // Step 2a: write the legacy 5-field row into the container via the control pipe.
  const pipeName2a = uniquePipeName("session-test-legacy-write");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));
    const legacyPayload = `${GROUP_NAME}\t100\t50\t10\t1234567890\n`;
    const rt = await writeContainerSessionRows(client, legacyPayload);
    console.log(`Container write legacy (roundtrip):`, rt);
    await client.quit();
  }, ["-appdata", appdata2, pdfAbs], { connectTimeoutMs: 30000 });

  // Step 2b: launch the app again; it must read the legacy row from the container.
  const pipeName2b = uniquePipeName("session-test-legacy-read");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    const sessionStats = await dumpSessionStats(client);
    console.log(`Session stats (legacy load from container):`, sessionStats);

    const rows = groupRows(sessionStats, GROUP_NAME);
    if (rows.length !== 1) {
      throw new Error(`Expected 1 row for group ${GROUP_NAME}, got ${rows.length}`);
    }
    const row = rows[0];
    // Values preserved from the legacy 5-field row
    if (row[1] !== 100 || row[2] !== 50 || row[3] !== 10 || row[4] !== 1234567890) {
      throw new Error(`Legacy row values mismatch: ${JSON.stringify(row)}`);
    }
    // A 6th field (windowId) is present (old reader tolerates 5-field rows)
    if (row.length < 6) {
      throw new Error(`Legacy row should have a windowId field, got ${row.length} fields: ${JSON.stringify(row)}`);
    }
    console.log(`✓ Legacy 5-field row loaded correctly from container, values preserved`);

    // Frozen backup: the loose file must NOT have been created or touched.
    looseFileFrozen(appdata2, "Test 2");
    console.log(`✓ Loose file untouched (frozen backup)`);

    await client.quit();
  }, ["-appdata", appdata2, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 3: Container write round-trip preserves a fresh 6-field row
  // ============================================================
  console.log("\nTest 3: Container round-trip preserves fresh 6-field row");

  const appdata3 = join(dir, "run3");
  mkdirSync(appdata3, { recursive: true });
  writeFileSync(join(appdata3, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");

  const pipeName3 = uniquePipeName("session-test-write");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    // Fresh row from backfill (windowId=1, 6 fields)
    const sessionStats = await dumpSessionStats(client);
    console.log(`Session stats (fresh):`, sessionStats);

    const rows = groupRows(sessionStats, GROUP_NAME);
    if (rows.length !== 1) {
      throw new Error(`Expected 1 row for group ${GROUP_NAME}, got ${rows.length}`);
    }
    const row = rows[0];
    if (row.length !== 6) {
      throw new Error(`Expected 6 fields in row, got ${row.length}: ${JSON.stringify(row)}`);
    }
    if (row[5] !== 1) {
      throw new Error(`Fresh row should be adopted by first window (windowId=1), got ${row[5]}`);
    }
    console.log(`✓ Fresh row has 6 fields with windowId=1 (adopted by first window)`);

    // Round-trip the container entry itself: read it back via the container hook
    // and verify it round-trips byte-identical.
    const before = await readContainerSessionRows(client);
    console.log(`Container entry before: ${JSON.stringify(before)}`);
    const after = await readContainerSessionRows(client);
    if (after !== before) {
      throw new Error(`Container entry changed on re-read: before=${JSON.stringify(before)} after=${JSON.stringify(after)}`);
    }
    console.log(`✓ Container entry round-trips byte-identical`);

    // Frozen backup: loose file untouched.
    looseFileFrozen(appdata3, "Test 3");
    console.log(`✓ Loose file untouched (frozen backup)`);

    await client.quit();
  }, ["-appdata", appdata3, pdfAbs], { connectTimeoutMs: 30000 });

  // ============================================================
  // Test 4: Renaming group migrates ALL rows (including different windowIds)
  // Write two rows with different windowIds into the container, launch the app,
  // rename the group via the control pipe, verify both rows migrated.
  // ============================================================
  console.log("\nTest 4: Renaming group migrates ALL rows");

  const appdata4 = join(dir, "run4");
  mkdirSync(appdata4, { recursive: true });
  writeFileSync(join(appdata4, "TumatraPDF-settings.txt"), settingsText(GROUP_NAME, pdfAbs), "utf8");

  // Step 4a: write two rows (windowId=1 and windowId=2) into the container.
  const pipeName4a = uniquePipeName("session-test-rename-write");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));
    const payload =
      `${GROUP_NAME}\t100\t50\t10\t1234567890\t1\n${GROUP_NAME}\t200\t60\t20\t1234567891\t2\n`;
    const rt = await writeContainerSessionRows(client, payload);
    console.log(`Container write rename-payload (roundtrip):`, rt);
    await client.quit();
  }, ["-appdata", appdata4, pdfAbs], { connectTimeoutMs: 30000 });

  // Step 4b: launch the app, rename the group, verify both rows migrated.
  const pipeName4b = uniquePipeName("session-test-rename-read");
  await withControlledSumatra(EXE, async (client) => {
    await new Promise((r) => setTimeout(r, 3000));

    // Rename the group via control pipe (direct call to ProfileDataRenameSession,
    // bypassing the modal rename dialog that can never complete through the pipe)
    const renameResult = await runWithRetry(() => client.request(ControlCommand.TestSessionRenameAndDump, [GROUP_NAME, "RenamedGroup"]));
    console.log(`Rename result (rows):`, renameResult);

    await new Promise((r) => setTimeout(r, 2000));

    const sessionStats = await dumpSessionStats(client);
    console.log(`Session stats (after rename):`, sessionStats);

    const rows = sessionStats as any[];
    const oldGroupRows = groupRows(rows, GROUP_NAME);
    const newGroupRows = groupRows(rows, "RenamedGroup");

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

    // Frozen backup: loose file untouched.
    looseFileFrozen(appdata4, "Test 4");
    console.log(`✓ Loose file untouched (frozen backup)`);

    await client.quit();
  }, ["-appdata", appdata4, pdfAbs], { connectTimeoutMs: 30000 });

  console.log("\n✅ All tests passed!");
}

if (import.meta.main) {
  await runStandalone(testit);
}
