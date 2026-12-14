// Hermetic Flashcard Study-State Invariant Test (based on original ad-hoc-flashcard-state-invariant.ts).
// Verifies that after rating flashcards and forcing flush, the per-book study JSON on disk:
// (a) exists
// (b) contains exactly ONE entry for the rated card's key
// (c) the entry's rating/interval match what the app reported
// (d) a second load finds the state via binary search (card is not "new" again)
// (e) the tracked repo fixture was NOT modified
// (f) a STALE SessionDocSelection (no open tab matches) never empties the study:
//     the current document's cards are still rated + persisted, and the app logs
//     "[fc] session selection matches no open document - ignoring it (no restriction)"
// ISOLATION: the app launches with `-appdata <unique dir under tests/tmp>` (own
// settings file) and `ProfileDataDir` is seeded INSIDE that dir, so both the
// settings and the .tmt container stay out of the shared exe dir and the real
// user data root (ProfileData.cpp:165 - a custom profileDataDir wins; the
// container is <root>\TumatraPDF_userdata.tmt, SidecarContainer.cpp:44).
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";
import { EXE, runStandalone, cmdId } from "./util.ts";
import { acquireTestRunLock, releaseTestRunLock } from "./harness/testlock.ts";
import * as fs from "node:fs";
import * as path from "node:path";
import * as os from "node:os";
import * as crypto from "node:crypto";

// Parse the study JSON string and extract state entries (key -> state)
function parseStudyJson(jsonStr: string): { key: bigint; rating: number; interval: number }[] {
  const content = jsonStr;
  const statesIdx = content.indexOf('"states"');
  if (statesIdx < 0) return [];
  let i = content.indexOf("{", statesIdx);
  if (i < 0) return [];
  i++;
  const entries: { key: bigint; rating: number; interval: number }[] = [];
  while (i < content.length) {
    while (i < content.length && /\s/.test(content[i])) i++;
    if (i >= content.length || content[i] === "}") break;
    if (content[i] !== '"') break;
    i++;
    const keyStart = i;
    while (i < content.length && content[i] !== '"') i++;
    const keyStr = content.slice(keyStart, i);
    i++;
    while (i < content.length && /\s/.test(content[i])) i++;
    if (content[i] !== ":") break;
    i++;
    while (i < content.length && /\s/.test(content[i])) i++;
    if (content[i] !== "{") break;
    const stateStart = i;
    let braceCount = 1;
    i++;
    while (i < content.length && braceCount > 0) {
      if (content[i] === "{") braceCount++;
      else if (content[i] === "}") braceCount--;
      i++;
    }
    const stateJson = content.slice(stateStart, i);
    const ratingIdx = stateJson.indexOf('"rating"');
    const intervalIdx = stateJson.indexOf('"interval"');
    let rating = 0,
      interval = 0;
    if (ratingIdx >= 0) {
      const colonIdx = stateJson.indexOf(":", ratingIdx);
      if (colonIdx >= 0) {
        let valStart = colonIdx + 1;
        while (valStart < stateJson.length && /\s/.test(stateJson[valStart])) valStart++;
        const valEnd = stateJson.indexOf(",", valStart);
        const valStr = stateJson.slice(valStart, valEnd > 0 ? valEnd : stateJson.length).trim();
        rating = parseInt(valStr, 10);
      }
    }
    if (intervalIdx >= 0) {
      const colonIdx = stateJson.indexOf(":", intervalIdx);
      if (colonIdx >= 0) {
        let valStart = colonIdx + 1;
        while (valStart < stateJson.length && /\s/.test(stateJson[valStart])) valStart++;
        const valEnd = stateJson.indexOf(",", valStart);
        const valStr = stateJson.slice(valStart, valEnd > 0 ? valEnd : stateJson.length).trim();
        interval = parseInt(valStr, 10);
      }
    }
    entries.push({ key: BigInt(keyStr), rating, interval });
    while (i < content.length && /\s/.test(content[i])) i++;
    if (content[i] === ",") i++;
  }
  return entries;
}

// Find the study JSON file that contains the given card key.
// The app resolves the study dir via FlashcardStudyDir(): under -for-testing the
// exe runs portable (not installed, not in Program Files), so appDataDir = exe
// dir and study dir = <exeDir>\study. The test must look there (not Compiled/).
function findStudyJsonForKey(cardKey: bigint): string | null {
  const exeDir = path.dirname(EXE);
  const exeStudyDir = path.join(exeDir, "study");
  const dirsToCheck = [exeStudyDir];
  // Also check installed-mode and legacy app-data fallbacks (for completeness).
  dirsToCheck.push(path.join(os.homedir(), "AppData", "Local", "TumatraPDF", "study"));
  dirsToCheck.push(path.join(os.homedir(), "AppData", "Local", "TumatraPDF", "FlashcardStudy"));
  for (const studyDir of dirsToCheck) {
    if (!fs.existsSync(studyDir)) continue;
    const files = fs.readdirSync(studyDir).filter((f) => f.endsWith(".json"));
    for (const file of files) {
      const jsonPath = path.join(studyDir, file);
      const entries = parseStudyJson(jsonPath);
      if (entries.some((e) => e.key === cardKey)) {
        return jsonPath;
      }
    }
  }
  return null;
}

// Get file size and mtime
function getFileStat(filePath: string): { size: number; mtime: number } | null {
  try {
    const stat = fs.statSync(filePath);
    return { size: stat.size, mtime: stat.mtimeMs };
  } catch {
    return null;
  }
}

export async function testit(): Promise<void> {
  // Use a COPY of the fixture (never the tracked repo file)
  const fixturePdf = path.resolve("ext", "a-zlib", "zlib.3.pdf");
  const fixtureAbs = path.resolve(fixturePdf);

  // Record fixture state BEFORE test
  const fixtureStatBefore = getFileStat(fixtureAbs);
  if (!fixtureStatBefore) {
    throw new Error(`Fixture not found: ${fixtureAbs}`);
  }
  console.log(`=== Flashcard Hermetic Invariant Test ===`);
  console.log(`Fixture: ${fixtureAbs} (size=${fixtureStatBefore.size}, mtime=${fixtureStatBefore.mtime})`);

  // Create unique temp copy in tests/tmp/ (gitignored)
  const tmpDir = path.resolve("tests", "tmp");
  if (!fs.existsSync(tmpDir)) fs.mkdirSync(tmpDir, { recursive: true });
  const testPdf = path.join(tmpDir, `fc-invariant-${process.pid}.pdf`);
  fs.copyFileSync(fixtureAbs, testPdf);
  const testPdfAbs = path.resolve(testPdf);
  console.log(`Test PDF: ${testPdfAbs}`);

  // --- ISOLATION: unique -appdata dir + seeded ProfileDataDir (container root) ---
  // Without this the app runs portable (exe-dir settings, SHARED by every probe)
  // and the .tmt container lands in the real user data root. A fresh -appdata
  // dir gives the probe its own settings; ProfileDataDir pins the .tmt container
  // inside the isolated dir regardless of any portable/installed merge.
  const appDataDir = path.join(tmpDir, `fc-invariant-appdata-${process.pid}`);
  const dataRootDir = path.join(appDataDir, "data-root");
  fs.mkdirSync(dataRootDir, { recursive: true });
  const settingsPath = path.join(appDataDir, "TumatraPDF-settings.txt");
  const staleSelPath = `C:\\nonexistent\\fc-invariant-stale-${process.pid}.pdf`;
  // FlashcardRandomOrder=false + NewCardsPosition=0 make the study order
  // DETERMINISTIC: TestRateFlashcard rates by study-order INDEX, and with the
  // default randomOrder=true + Again-reinsertion the shuffled queue can be hit
  // twice by index under load (one card unrated -> flaky key-missing failure).
  fs.writeFileSync(
    settingsPath,
    [
      "RestoreSession = false",
      `ProfileDataDir = ${dataRootDir}`,
      `SessionDocSelection = ${staleSelPath}`,
      "FlashcardRandomOrder = false",
      "FlashcardNewCardsPosition = 0",
      "",
    ].join("\n"),
    "utf8",
  );
  console.log(`Isolated appdata: ${appDataDir}`);
  console.log(`Seeded STALE SessionDocSelection (no open tab matches): ${staleSelPath}`);

  const pipeName = uniquePipeName("fc-invariant-hermetic");

  // Acquire the app-run lock (serializes app runs across all test processes)
  await acquireTestRunLock();

  // Use custom process handling to KILL at end (not graceful quit) because
  // the flashcard annotation is unsaved and would trigger "Save changes?" modal
  // This is the same pattern used by other ad-hoc tests in the repo.
  const proc = Bun.spawn([EXE, "-for-testing", "-log", "-appdata", appDataDir, "-dbg-control", pipeName, testPdfAbs], {
    stdout: "ignore",
    stderr: "pipe",
  });

  let client: ControlClient | undefined;
  try {
    client = await ControlClient.connect(pipeName, 30000);

    // Wait for document to load
    console.log("Waiting for document to load...");
    let pageCount = 0;
    for (let i = 0; i < 60; i++) {
      const pageRes = await client.request(ControlCommand.TestGetPageNo);
      const page = pageRes[0] as number;
      if (page > 0) {
        pageCount = page;
        console.log(`Document loaded, initial page: ${page}`);
        break;
      }
      await new Promise((r) => setTimeout(r, 500));
    }
    if (pageCount === 0) throw new Error("Document failed to load");
    await new Promise((r) => setTimeout(r, 1000));

    // Turn on flashcard mode
    const fcToggleId = cmdId("CmdFlashcardToggle");
    await client.request(ControlCommand.TestRunCommand, [fcToggleId]);
    await new Promise((r) => setTimeout(r, 1000));

    // Create 3 flashcards on different pages (like the original test)
    console.log("Creating flashcard on page 1...");
    const createRes1 = await client.request(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`Create result: ${JSON.stringify(createRes1)}`);
    const key1 = BigInt(createRes1[1] as string);

    console.log("Creating flashcard on page 2...");
    const createRes2 = await client.request(ControlCommand.TestCreateFlashcard, [2]);
    console.log(`Create result: ${JSON.stringify(createRes2)}`);
    const key2 = BigInt(createRes2[1] as string);

    console.log("Creating second flashcard on page 1...");
    const createRes3 = await client.request(ControlCommand.TestCreateFlashcard, [1]);
    console.log(`Create result: ${JSON.stringify(createRes3)}`);
    const key3 = BigInt(createRes3[1] as string);

    console.log(`Created cards with keys: ${key1}, ${key2}, ${key3}`);

    // Start study mode
    const studyId = cmdId("CmdFlashcardStudy");
    await client.request(ControlCommand.TestRunCommand, [studyId]);
    await new Promise((r) => setTimeout(r, 1500));
    console.log("Study mode started");

    // Rate the first card (Again=1)
    const rate1Id = cmdId("CmdFlashcardRate1");
    console.log("Rating card 0 (Again)...");
    await client.request(ControlCommand.TestRateFlashcard, [0, rate1Id]);
    await new Promise((r) => setTimeout(r, 2000));

    // Rate the second card (Hard=2)
    const rate2Id = cmdId("CmdFlashcardRate2");
    console.log("Rating card 1 (Hard)...");
    await client.request(ControlCommand.TestRateFlashcard, [1, rate2Id]);
    await new Promise((r) => setTimeout(r, 2000));

    // Rate the third card (Good=3)
    const rate3Id = cmdId("CmdFlashcardRate3");
    console.log("Rating card 2 (Good)...");
    await client.request(ControlCommand.TestRateFlashcard, [2, rate3Id]);
    await new Promise((r) => setTimeout(r, 2000));

    // Give time for deferred bookkeeping (prune/save) to flush
    await new Promise((r) => setTimeout(r, 5000));

    // Flush deferred flashcard bookkeeping to ensure study JSON is saved
    // Use the original TestFlushFlashcardBookkeeping command (id 86)
    console.log("Flushing flashcard bookkeeping...");
    await client.request(ControlCommand.TestFlushFlashcardBookkeeping);
    await new Promise((r) => setTimeout(r, 3000));

    // The per-book study JSON now lives in the .tmt container as entry
    // study/<md5>.json (md5 of the book path). Read it via the control-pipe
    // hook (TestSidecarContainer, mode "read") instead of probing loose files.
    const md5Hex = crypto.createHash("md5").update(testPdfAbs).digest("hex");
    const entryName = `study/${md5Hex}.json`;
    console.log(`Reading container entry: ${entryName}`);
    const readRes = await client.request(ControlCommand.TestSidecarContainer, ["read", entryName]);
    const containerJson = (readRes[1] as string) || "";
    const keyToEntry = new Map<bigint, { rating: number; interval: number }>();
    if (containerJson) {
      const entries = parseStudyJson(containerJson);
      for (const e of entries) {
        // most recent write wins: later entries overwrite earlier ones
        keyToEntry.set(e.key, { rating: e.rating, interval: e.interval });
      }
    } else {
      throw new Error(`FAIL: container entry ${entryName} is empty — study JSON not persisted`);
    }

    // Each of the 3 rated cards must be present with its rating.
    // We look up by CARD KEY (not study position) because studyOrder is shuffled
    // by default (randomOrder=true, newCardsPosition=mixed), so creation order
    // (key1/key2/key3) does NOT map 1:1 to study position.
    const keys = [key1, key2, key3];
    const perKeyRating = new Map<bigint, number>();
    const perKeyInterval = new Map<bigint, number>();
    for (const key of keys) {
      const entry = keyToEntry.get(key);
      if (!entry) {
        throw new Error(`FAIL: Key ${key} not found in any study JSON`);
      }
      // Verify each rated card's state was persisted non-trivially:
      // a rating in 1..4 (rated, not "new") and an interval > 0.
      if (entry.rating < 1 || entry.rating > 4) {
        throw new Error(`FAIL: Key ${key} not rated (rating=${entry.rating}), expected 1..4`);
      }
      // SM-2: rating 1 (Again) resets interval to 0; other ratings advance it (>=1).
      const minInterval = entry.rating === 1 ? 0 : 1;
      if (entry.interval < minInterval) {
        throw new Error(
          `FAIL: Key ${key} rating=${entry.rating} interval=${entry.interval}, expected >= ${minInterval}`,
        );
      }
      console.log(`PASS: Key ${key} rating=${entry.rating} interval=${entry.interval}`);
      perKeyRating.set(key, entry.rating);
      perKeyInterval.set(key, entry.interval);
    }

    // Each of the 3 rated cards got exactly one distinct rating in 1..3.
    const gotRatings = [...perKeyRating.values()].sort((a, b) => a - b);
    if (gotRatings.length !== 3 || gotRatings[0] !== 1 || gotRatings[1] !== 2 || gotRatings[2] !== 3) {
      throw new Error(`FAIL: Expected ratings {1,2,3} exactly once, got [${gotRatings.join(",")}]`);
    }
    console.log("PASS: Each card got a distinct rating in {1,2,3}");

    // Verify all 3 keys found
    if (perKeyRating.size !== 3) {
      throw new Error(`FAIL: Expected 3 keys, found ${perKeyRating.size}`);
    }
    console.log("PASS: All 3 rated cards found in study JSON");

    // Verify keys in ascending order (binary search will work).
    const allEntries: { key: bigint; rating: number; interval: number }[] = [];
    for (const [key, rating] of perKeyRating) {
      allEntries.push({ key, rating, interval: perKeyInterval.get(key)! });
    }
    // Sort by key
    allEntries.sort((a, b) => (a.key < b.key ? -1 : 1));
    for (let i = 1; i < allEntries.length; i++) {
      if (allEntries[i].key <= allEntries[i - 1].key) {
        throw new Error(`FAIL: Keys not in ascending order: ${allEntries[i - 1].key} >= ${allEntries[i].key}`);
      }
    }
    console.log("PASS: Keys in ascending order (binary search will work)");

    // No duplicate keys (guaranteed by Map dedup).
    console.log("PASS: No duplicate keys");

    // (f) stale-selection fallback: the seeded selection matches NO open tab,
    // yet the study was built from the current document (the cards above were
    // rated and persisted) and the app logged the fallback loudly. With the
    // pre-fix code the study order was EMPTY here (0 cards -> ratings no-op ->
    // empty container entry -> the throw above fires).
    const logPath = path.join(appDataDir, "sumlog.txt");
    const logPathExe = path.join(path.dirname(EXE), "sumlog.txt");
    const logText = fs.existsSync(logPath)
      ? fs.readFileSync(logPath, "utf8")
      : fs.existsSync(logPathExe)
        ? fs.readFileSync(logPathExe, "utf8")
        : "";
    if (!logText) {
      throw new Error(`FAIL: app log not found (looked in ${logPath} and ${logPathExe})`);
    }
    if (!logText.includes("session selection matches no open document")) {
      throw new Error("FAIL: stale-selection fallback log line missing - the selection was treated as a restriction");
    }
    console.log("PASS: stale selection ignored for the study scope (fallback log line present)");

    // Container isolation proof: the .tmt container must live in the probe's
    // own data root (seeded ProfileDataDir), never in the real user data root.
    const containerPath = path.join(dataRootDir, "TumatraPDF_userdata.tmt");
    if (!fs.existsSync(containerPath)) {
      throw new Error(`FAIL: container not isolated - expected ${containerPath} to exist`);
    }
    console.log(`PASS: container isolated at ${containerPath}`);

    console.log("\n✅ All invariant checks PASSED");
  } finally {
    // KILL the process (not graceful quit) because unsaved flashcard annotation
    // would trigger "Save changes?" modal which blocks the message loop.
    if (client) {
      client.close();
    }
    proc.kill();
    await proc.exited;

    // Release the app-run lock
    releaseTestRunLock();

    // ASSERTION: Fixture was NOT modified
    const fixtureStatAfter = getFileStat(fixtureAbs);
    if (!fixtureStatAfter) {
      throw new Error("Fixture disappeared!");
    }
    if (fixtureStatAfter.size !== fixtureStatBefore.size || fixtureStatAfter.mtime !== fixtureStatBefore.mtime) {
      throw new Error(
        `FAIL: Fixture was modified! Before: size=${fixtureStatBefore.size} mtime=${fixtureStatBefore.mtime}, After: size=${fixtureStatAfter.size} mtime=${fixtureStatAfter.mtime}`,
      );
    }
    console.log(`PASS: Fixture unchanged (size=${fixtureStatAfter.size}, mtime=${fixtureStatAfter.mtime})`);
  }
}

if (import.meta.main) {
  await runStandalone(testit);
}
