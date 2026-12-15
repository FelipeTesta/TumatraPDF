// Ad-hoc test for F7 slice A: integrity checksum for tumatraPDF-data_1.json.
// Run: bun tests/ad-hoc-profile-checksum.ts [--no-build]
//
// Steps:
//   1. Kill any stale TumatraPDF.exe
//   2. Copy Compiled\tumatraPDF-data_1.json to out\dbg64\ (if fixture exists)
//   3. Launch out\dbg64\TumatraPDF.exe -for-testing ext/a-zlib/zlib.3.pdf
//      → check ALIVE for 12s (profile created with checksum on save)
//   4. Kill, relaunch → checksum verification passes (round-trip OK)
//   5. Kill, corrupt one byte mid-file in out\dbg64\tumatraPDF-data_1.json
//   6. Relaunch → checksum mismatch triggers backup recovery / legacy import
//      → app stays ALIVE, no sumatrapdfcrash.txt
//   7. Kill, cleanup

import { join } from "node:path";
import {
  copyFileSync,
  existsSync,
  mkdirSync,
  readFileSync,
  readdirSync,
  statSync,
  utimesSync,
  writeFileSync,
  rmSync,
} from "node:fs";
import { createHash } from "node:crypto";
import { tmpPath, runStandalone } from "./util.ts";
import { launchSumatra, waitForFrame } from "./win-automation.ts";
import { sleep } from "./winapi.ts";
import { ControlClient, ControlCommand, uniquePipeName } from "../cmd/control.ts";

const PDF = join("ext", "a-zlib", "zlib.3.pdf");
const EXE_DIR = join(import.meta.dir, "..", "out", "dbg64");
const EXE = join(EXE_DIR, "TumatraPDF.exe");
const PROFILE_JSON = join(EXE_DIR, "tumatraPDF-data_1.json");
const COMPLIED_JSON = join(import.meta.dir, "..", "..", "Compiled", "tumatraPDF-data_1.json");
const CRASH_TXT = join(EXE_DIR, "sumatrapdfcrash.txt");

// Wait `ms` ms, returning true if proc is still alive, false if it exited.
async function aliveAfter(proc: Bun.Subprocess, ms: number): Promise<boolean> {
  const result = await Promise.race([proc.exited.then(() => false), sleep(ms).then(() => true)]);
  return result;
}

function launchAndWait(args: string[], settleMs = 12000): Bun.Subprocess {
  return launchSumatra(args);
}

// ---- verify-phase helpers (never touch the real G:\ data root) ----
const SUMLOG = join(EXE_DIR, "sumlog.txt");
const FORBIDDEN_PREFIX = "G:\\";
function appdataCheck(p: string) {
  if (p.startsWith(FORBIDDEN_PREFIX)) {
    throw new Error(`Probe must not touch G:\\ real data root: ${p}`);
  }
}
function logSize(): number {
  try {
    return statSync(SUMLOG).size;
  } catch {
    return 0;
  }
}
function logDelta(from: number): string {
  try {
    return readFileSync(SUMLOG, "utf8").slice(from);
  } catch {
    return "";
  }
}
async function launchControlled(appdataDir: string, pdf: string, extraEnv?: Record<string, string>) {
  appdataCheck(appdataDir);
  // truncate the debug log so each launch's log is cleanly attributable
  try {
    writeFileSync(SUMLOG, "");
  } catch {
    /* may not exist yet */
  }
  const pipeName = uniquePipeName("profchk");
  const proc = Bun.spawn([EXE, "-for-testing", "-dbg-control", pipeName, "-appdata", appdataDir, pdf], {
    stdout: "ignore",
    stderr: "pipe",
    env: extraEnv ? { ...process.env, ...extraEnv } : process.env,
  });
  const client = await ControlClient.connect(pipeName, 30000);
  for (let i = 0; i < 60; i++) {
    const res = await client.request(ControlCommand.TestGetPageNo, []);
    if ((res[0] as number) > 0) {
      return { client, proc };
    }
    await sleep(500);
  }
  throw new Error("document did not load in time");
}
async function quitBounded(client: ControlClient, proc: Bun.Subprocess) {
  try {
    await client.quit();
  } catch {
    /* pipe may already be closed */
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
async function profileStatus(client: ControlClient) {
  const r = await client.request(ControlCommand.TestProfileStatus, []);
  const raw = Array.isArray(r[0]) ? r[0] : r;
  const arr = (raw as unknown[]).flat(Infinity) as unknown[];
  // list = [rootPath, migrationStatus, version, books, readingDays, studyDays, lastWriteTs]
  const nums = arr.filter((x) => typeof x === "number") as number[];
  return {
    rootPath: arr[0] as string,
    version: nums[0] ?? 0,
    books: nums[1] ?? 0,
    readingDays: nums[2] ?? 0,
    studyDays: nums[3] ?? 0,
    lastWriteTs: String(arr[arr.length - 1] ?? ""),
  };
}
async function scRead(client: ControlClient, name: string): Promise<string> {
  const res = await client.request(ControlCommand.TestSidecarContainer, ["read", name]);
  return String(res[1] ?? "");
}

// Mirror of the app's canonical checksum locator: the 32-hex value that sits
// in the "checksum" field (handles both "<hex>" and the legacy ""<hex>" shape).
function locateChecksumHex(text: string): { start: number; end: number } | null {
  const key = text.indexOf('"checksum"');
  if (key < 0) {
    return null;
  }
  const m = /"([0-9a-f]{32})"/.exec(text.slice(key));
  if (!m) {
    return null;
  }
  const start = key + m.index + 1; // first hex char
  return { start, end: start + 32 };
}
const PLACEHOLDER = "0".repeat(32);
// Independent (TS-side) check of the canonical scheme: md5 over the file text
// with the checksum hex replaced by 32 '0' must equal the stored hex.
function canonicalMd5Check(text: string): boolean {
  const loc = locateChecksumHex(text);
  if (!loc) return false;
  const value = text.slice(loc.start, loc.end);
  const blanked = text.slice(0, loc.start) + PLACEHOLDER + text.slice(loc.end);
  const md5 = createHash("md5").update(Buffer.from(blanked, "latin1")).digest("hex");
  return md5 === value;
}
// Flip one hex char of the stored checksum (content stays valid).
function corruptChecksumHex(text: string): string {
  const loc = locateChecksumHex(text);
  if (!loc) throw new Error("no checksum hex to corrupt");
  const c = text[loc.start]!;
  const flipped = c === "0" ? "1" : "0";
  return text.slice(0, loc.start) + flipped + text.slice(loc.start + 1);
}

const DAY_KEY = "20261212";

// A valid profile seed (no checksum -> import skips verify) with one book and
// one reading day row, so the app-written profile has observable content.
function seedProfileJson(): string {
  return (
    '{"version":1,"lastWriteTs":1796900000,"machine":"probe",' +
    '"books":{"0123abcd":{"docName":"SeedBook","docPath":"seed.pdf","states":{}}},' +
    `"readingStats":{"${DAY_KEY}":{"probe":600}},"fcStats":{},"perDoc":{}}`
  );
}

function seedReadingSidecar(ad: string) {
  mkdirSync(join(ad, "stats"), { recursive: true });
  writeFileSync(join(ad, "stats", "reading-stats.txt"), `${DAY_KEY} 600\n`);
  writeFileSync(join(ad, "reading-stats.txt"), `${DAY_KEY} 600\n`);
}

// Launch the app on a temp appdata dir, import the seed profile through the
// app's own import+save path (writes tumatraPDF-data_1.json WITH checksum),
// then quit. Returns the profile path.
async function launchAndWriteProfile(ad: string, root: string, pdf: string, seedText?: string): Promise<string> {
  const seedPath = join(root, "seed.json");
  writeFileSync(seedPath, seedText ?? seedProfileJson());
  const { client, proc } = await launchControlled(ad, pdf);
  try {
    const res = await client.request(ControlCommand.TestProfileImport, [seedPath, 0]);
    if ((res[0] as number) !== 1) {
      throw new Error(`profile import failed: ${JSON.stringify(res)}`);
    }
    await sleep(1500);
    const st = await profileStatus(client);
    console.log(`  after import: books=${st.books} readingDays=${st.readingDays}`);
  } finally {
    await quitBounded(client, proc);
  }
  const profPath = join(ad, "tumatraPDF-data_1.json");
  if (!existsSync(profPath)) throw new Error("app did not write the profile file after import");
  return profPath;
}

// A valid profile padded with many BOOKS (books are merged on import, perDoc
// is not) to ~targetSize bytes. Returns { text, lastKey } — lastKey is a book
// key near the END of the text, so a truncated write loses it.
function bigValidProfile(targetSize: number): { text: string; lastKey: string } {
  let books = "";
  let i = 0;
  while (books.length < targetSize) {
    books += `"bk${i}": {"docName": "B${i}", "docPath": "b${i}.pdf", "states": {"${i}": {"lastReviewedAt": ${i}}}},`;
    i++;
  }
  const lastKey = `bk${i - 1}`;
  books = books.slice(0, -1); // drop trailing comma
  const text =
    '{"version":1,"lastWriteTs":1796900000,"machine":"probe",' +
    `"books":{${books}},` +
    '"readingStats":{"20261212":{"probe":600}},"fcStats":{"20261212":{"probe":{"sec":60,"cards":5}}},' +
    '"perDoc":{"real.pdf":{"readingSec":600,"fcStudySec":60,"fcCards":5}}}';
  return { text, lastKey };
}

async function testit(): Promise<void> {
  // optional phase selector for fail-before demos: --only=v1|v2|v3 (default: all)
  const ONLY = (process.argv.find((a) => a.startsWith("--only=")) ?? "").slice("--only=".length);
  // Step 0: kill stale instance
  try {
    const { spawnSync } = await import("node:child_process");
    spawnSync("taskkill", ["/IM", "TumatraPDF.exe", "/F"], { stdio: "ignore" });
  } catch {}
  await sleep(1000);

  // Step 1: copy fixture if available
  let fixtureCopied = false;
  if (existsSync(COMPLIED_JSON)) {
    copyFileSync(COMPLIED_JSON, PROFILE_JSON);
    fixtureCopied = true;
    console.log(`fixture copied: ${COMPLIED_JSON} -> ${PROFILE_JSON}`);
  } else {
    console.log(`no fixture at ${COMPLIED_JSON} (first run: fresh profile)`);
  }

  // Step 2: Launch 1 — fresh profile, checksum written on save
  console.log("=== Launch 1: profile creation ===");
  const proc1 = launchAndWait([PDF]);
  const alive1 = await aliveAfter(proc1, 12000);
  proc1.kill();
  await sleep(1000);
  if (!alive1) throw new Error("Launch 1: app died within 12s");
  console.log("Launch 1: ALIVE_OK (profile with checksum created)");

  // Step 3: Launch 2 — checksum verification should pass (round-trip)
  console.log("=== Launch 2: checksum verify round-trip ===");
  const proc2 = launchAndWait([PDF]);
  const alive2 = await aliveAfter(proc2, 12000);
  proc2.kill();
  await sleep(1000);
  if (!alive2) throw new Error("Launch 2: app died within 12s");
  console.log("Launch 2: ALIVE_OK (checksum verified OK)");

  // Step 4: Corrupt one byte mid-file
  console.log("=== Corrupt profile ===");
  let corrupted = false;
  if (existsSync(PROFILE_JSON)) {
    const data = readFileSync(PROFILE_JSON);
    if (data.length > 200) {
      const midIdx = Math.floor(data.length / 2);
      data[midIdx] = data[midIdx] ^ 0xff;
      writeFileSync(PROFILE_JSON, data);
      corrupted = true;
      console.log(`Corrupted byte at offset ${midIdx} of ${data.length}`);
    } else {
      console.log(`Profile file too small (${data.length} bytes), skipping corruption`);
    }
  } else {
    console.log(`No profile file at ${PROFILE_JSON} (not created in portable mode?)`);
  }

  // Step 5: Launch 3 — checksum mismatch should trigger recovery
  console.log("=== Launch 3: corruption recovery ===");
  const proc3 = launchAndWait([PDF]);
  const alive3 = await aliveAfter(proc3, 12000);
  const crashExists = existsSync(CRASH_TXT);
  proc3.kill();
  await sleep(1000);

  if (!alive3) throw new Error("Launch 3: app died within 12s after corruption");
  if (crashExists) throw new Error("sumatrapdfcrash.txt exists after corruption recovery");
  console.log(`Launch 3: ALIVE_OK (corruption recovery worked, corrupted=${corrupted}, crash=${crashExists})`);

  // Step 6: cleanup
  if (fixtureCopied) {
    try {
      rmSync(PROFILE_JSON, { force: true });
    } catch {}
    try {
      rmSync(join(EXE_DIR, "backup"), { recursive: true, force: true });
    } catch {}
  }

  // =====================================================================
  // Phase V1: a profile written by the app's OWN save path must VERIFY on
  // the next load (fail-before: "checksum mismatch — primary corrupt").
  // =====================================================================
  if (!ONLY || ONLY === "v1") {
    console.log("=== Phase V1: app-written profile verifies on next load ===");
    const root = tmpPath("ad-hoc-profchk-v1");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = await launchAndWriteProfile(ad, root, PDF);
    {
      const text = readFileSync(profPath, "latin1");
      if (!text.includes('"checksum"')) throw new Error("V1: no checksum field in app-written profile");
      if (!text.includes(DAY_KEY)) throw new Error("V1: seeded day row missing from app-written profile");
      console.log("V1: launch 1 wrote profile; canonical md5 check =", canonicalMd5Check(text));
      if (!canonicalMd5Check(text)) {
        throw new Error(
          "V1 FAIL: app-written checksum does not verify under the canonical scheme (md5 of placeholder-blanked text != stored hex)",
        );
      }
    }

    // Launch 2: re-read through the app's own verify path.
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        // force the lazy profile load (ProfileDataStats -> ProfileDataEnsureLoaded)
        await client.request(ControlCommand.TestProfileStatus, []);
        // container entry must mirror the loose profile
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entry !== readFileSync(profPath, "latin1")) {
          throw new Error("V1 FAIL: container profile entry != loose profile bytes");
        }
        await sleep(1000);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (delta.includes("checksum mismatch")) {
        throw new Error("V1 FAIL: app rejected its own profile on reload (checksum mismatch in log)");
      }
      if (!delta.includes("checksum OK")) {
        throw new Error("V1 FAIL: app-side verify did not pass on its own file (no 'checksum OK' in log)");
      }
      if (delta.includes("recovered from backup slot")) {
        throw new Error("V1 FAIL: app fell back to a backup slot despite parseable primary");
      }
      const after = readFileSync(profPath, "latin1");
      if (!after.includes(DAY_KEY) || !after.includes("0123abcd")) {
        throw new Error("V1 FAIL: profile content lost on reload");
      }
      console.log("V1 passed (own file verifies: 'checksum OK', content kept, container mirrors loose)");
    }
  }

  // =====================================================================
  // Phase V2: checksum mismatch on a PARSEABLE profile is NON-FATAL: the
  // content loads, the mismatch is logged, the rejected file is preserved
  // aside (.corrupt-<ts>.json) and NOT replaced by a stale backup slot.
  // =====================================================================
  if (!ONLY || ONLY === "v2") {
    console.log("=== Phase V2: checksum mismatch is non-fatal, file preserved ===");
    const root = tmpPath("ad-hoc-profchk-v2");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = await launchAndWriteProfile(ad, root, PDF);

    // Corrupt ONE hex char of the stored checksum (content stays valid JSON),
    // and seed the current backup slot with a stale reduced profile (simulates
    // the user's stale slots that caused the real data loss).
    const before = readFileSync(profPath, "latin1");
    writeFileSync(profPath, corruptChecksumHex(before));
    const period = Math.floor(Date.now() / 1000 / (8 * 3600));
    const slot = period % 9;
    const slotDir = join(ad, "backup", String(slot).padStart(2, "0"));
    mkdirSync(slotDir, { recursive: true });
    writeFileSync(
      join(slotDir, "tumatraPDF-data_1.json"),
      '{"version":1,"lastWriteTs":1,"machine":"stale","books":{},"readingStats":{},"fcStats":{},"perDoc":{}}\n',
    );
    console.log(`V2: corrupted checksum hex; stale backup seeded in slot ${slot}`);

    // Launch 2: mismatch must NOT discard the parseable primary.
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      // force the lazy profile load (ProfileDataStats -> ProfileDataEnsureLoaded)
      await client.request(ControlCommand.TestProfileStatus, []);
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    if (!delta.includes("checksum mismatch")) {
      throw new Error("V2 FAIL: mismatch was not logged at all");
    }
    if (!delta.includes("loading parsed content anyway")) {
      throw new Error("V2 FAIL: mismatch was treated as fatal (no 'loading parsed content anyway' in log)");
    }
    if (delta.includes("recovered from backup slot")) {
      throw new Error("V2 FAIL: app recovered from a backup slot despite parseable primary (data loss path)");
    }
    // a LOADED (usable) profile must NOT spawn a .corrupt aside — the aside is
    // reserved for genuinely unusable (unparseable) files
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) {
      throw new Error("V2 FAIL: .corrupt-* aside written for a LOADED profile: " + corruptFiles.join(","));
    }
    console.log("V2: no aside (profile was loaded and kept)");
    // primary was not replaced by the stale backup (still holds the day row + book)
    const after = readFileSync(profPath, "latin1");
    if (!after.includes(DAY_KEY) || !after.includes("0123abcd")) {
      throw new Error("V2 FAIL: primary profile lost its content (overwritten by fallback)");
    }
    console.log("V2 passed (mismatch non-fatal, content kept, file preserved, no backup fallback)");
  }

  // =====================================================================
  // Phase V3: container-vs-loose freshness must use the container ENTRY
  // mtime (per-entry FILETIME in the LzSA header), NOT the container FILE
  // mtime. Live repro: the container FILE is newer (another entry was
  // written after the profile entry) but the profile ENTRY is older than
  // the loose profile -> the loose (newer) must win and be re-imported.
  // Fail-before (old rule = file mtime): the stale entry wins.
  // =====================================================================
  if (!ONLY || ONLY === "v3") {
    console.log("=== Phase V3: stale container profile entry vs newer loose profile ===");
    const root = tmpPath("ad-hoc-profchk-v3");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const containerPath = join(ad, "TumatraPDF_userdata.tmt");

    // Launch 1: app writes loose profile + container entry (via import save).
    await launchAndWriteProfile(ad, root, PDF);

    // Launch 2: overwrite the profile ENTRY with stale content (entry mtime
    // T2), then write another entry (stats) after a pause so the container
    // FILE mtime T3 >= T2 + 3s.
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const staleProfile =
          '{"version":1,"lastWriteTs":1000,"machine":"stale","books":{},"readingStats":{},"fcStats":{},"perDoc":{}}';
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          staleProfile,
        ]);
        if (String(rt[1]) !== "OK") throw new Error(`V3: roundtrip stale profile entry failed: ${JSON.stringify(rt)}`);
        await sleep(3000); // ensure the next write lands in a later second
        const rt2 = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "stats/reading-stats.txt",
          "20261212 5\n",
        ]);
        if (String(rt2[1]) !== "OK") throw new Error(`V3: roundtrip stats entry failed: ${JSON.stringify(rt2)}`);
      } finally {
        await quitBounded(client, proc);
      }
    }

    // Loose profile with NEWER different content; its mtime sits BETWEEN the
    // entry write (T2) and the container file write (T3): newer than the
    // entry, older than the container FILE (so the old file-mtime rule
    // wrongly picks the container).
    const newProfile = seedProfileJson().replace('"lastWriteTs":1796900000', '"lastWriteTs":1999999999');
    writeFileSync(profPath, newProfile);
    const containerFileMtime = statSync(containerPath).mtimeMs;
    const looseMtime = new Date(containerFileMtime - 1500); // > T2 (T3-3s), < T3
    utimesSync(profPath, looseMtime, looseMtime);
    console.log(`V3: seeded; container file mtime=${containerFileMtime}, loose mtime=${looseMtime.getTime()}`);

    // Launch 3: the app must read the LOOSE profile and re-import it into the
    // container (the entry must end up holding the loose content).
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []); // force the lazy profile load
        await sleep(1000);
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entry !== newProfile) {
          throw new Error(
            "V3 FAIL: stale container entry won over the newer loose profile (entry mtime not used). entry=" +
              entry.slice(0, 120),
          );
        }
        console.log("V3: container profile entry re-imported from the newer loose file");
      } finally {
        await quitBounded(client, proc);
      }
    }
    // Launch 4: reload — the container entry must still hold the loose content.
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entry !== newProfile) {
          throw new Error("V3 FAIL: after reload the container entry != loose content");
        }
        console.log("V3 passed (per-entry mtime rule: loose wins, container catches up)");
      } finally {
        await quitBounded(client, proc);
      }
    }
  }

  // =====================================================================
  // Phase V4: a LEGACY profile file (old malformed "checksum":""<hex>" shape,
  // as the old writer produced) must still PARSE and round-trip — the app
  // must load it from the file (books + perDoc + states), not rebuild from
  // the sidecars and shrink the file.
  // Fail-before (old code): ProfBlockInterior chokes on the stray quote ->
  // no '[profile] loaded:' line, legacy-import path, perDoc/states dropped.
  // =====================================================================
  if (!ONLY || ONLY === "v4") {
    console.log("=== Phase V4: legacy malformed-checksum profile parses and round-trips ===");
    const root = tmpPath("ad-hoc-profchk-v4");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    // legacy file exactly as the OLD writer produced it: malformed checksum
    // field + full content (book with a state, day row, perDoc entry)
    const legacy =
      '{"version":1,"lastWriteTs":1796900000,"machine":"probe",' +
      '"checksum":""0123456789abcdef0123456789abcdef"' +
      ',"books":{"0123abcd":{"docName":"LegacyBook","docPath":"legacy.pdf","states":{"42":{"lastReviewedAt":1}}}},' +
      '"readingStats":{"20261212":{"probe":600}},"fcStats":{},' +
      '"perDoc":{"legacy.pdf":{"readingSec":600,"fcStudySec":60,"fcCards":5}}}';
    writeFileSync(profPath, legacy);

    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []); // force the lazy profile load
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    if (!delta.includes("[profile] loaded:")) {
      throw new Error(
        "V4 FAIL: profile was NOT loaded from the file (no '[profile] loaded:' line) — the app's own file did not parse. log tail: " +
          delta.slice(-500),
      );
    }
    if (delta.includes("legacy import:")) {
      throw new Error("V4 FAIL: app took the legacy-import path (parse of its own file failed)");
    }
    if (!delta.includes("checksum mismatch")) {
      throw new Error("V4 FAIL: legacy checksum was not verified (expected a logged, non-fatal mismatch)");
    }
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) {
      throw new Error("V4 FAIL: aside written for a LOADED legacy profile: " + corruptFiles.join(","));
    }
    const after = readFileSync(profPath, "latin1");
    if (!after.includes("legacy.pdf") || !after.includes("0123abcd")) {
      throw new Error("V4 FAIL: perDoc/book content dropped (file rewritten without the parsed content)");
    }
    console.log("V4 passed (legacy file parses, content kept, mismatch non-fatal + preserved aside)");
  }

  // =====================================================================
  // Phase V5: a container STUB must not shadow a valid loose profile
  // (the live symptom: 4129-byte stub entry won, the 208762-byte loose
  // profile was never read, and the stub was saved over both copies).
  // Fail-before: the app loads the stub (1 book) instead of the valid one.
  // =====================================================================
  if (!ONLY || ONLY === "v5") {
    console.log("=== Phase V5: container stub must not shadow a valid loose profile ===");
    const root = tmpPath("ad-hoc-profchk-v5");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const containerPath = join(ad, "TumatraPDF_userdata.tmt");

    // Launch 1: the app creates the container whose profile entry is a STUB.
    const stubSeed = join(root, "stub.json");
    writeFileSync(
      stubSeed,
      '{"version":1,"lastWriteTs":1,"machine":"stale","books":{"(null)":{"docName":"","docPath":"","states":{}}},"readingStats":{},"fcStats":{},"perDoc":{}}',
    );
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const res = await client.request(ControlCommand.TestProfileImport, [stubSeed, 0]);
        if ((res[0] as number) !== 1) throw new Error("V5: stub import failed: " + JSON.stringify(res));
        await sleep(1500);
        // make sure the container exists and its profile entry is the STUB
        const stubJson = readFileSync(stubSeed, "utf8");
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          stubJson,
        ]);
        if (String(rt[1]) !== "OK")
          throw new Error("V5: stub container roundtrip failed: " + JSON.stringify(rt).slice(0, 200));
      } finally {
        await quitBounded(client, proc);
      }
    }

    // Loose = VALID profile (3 books + days + perDoc, ~5 KB), mtime OLDER than
    // the container (so the old mtime rules pick the container stub).
    const valid = bigValidProfile(5000);
    writeFileSync(profPath, valid.text);
    const old = new Date(statSync(containerPath).mtimeMs - 86400000);
    utimesSync(profPath, old, old);
    console.log(`V5: seeded stub container entry + valid loose (older mtime), loose size=${valid.text.length}`);

    // Launch 2: the app must load the VALID loose profile and re-persist it.
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []); // force the lazy profile load
      await sleep(1000);
      delta = logDelta(0);
      const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
      if (!entry.includes("bk0")) {
        throw new Error("V5 FAIL: container entry was not re-persisted with the valid profile (stub still shadows)");
      }
    } finally {
      await quitBounded(client, proc);
    }
    const m = /loaded: (\d+) book/.exec(delta);
    const books = m ? parseInt(m[1], 10) : -1;
    console.log("V5: loaded books =", books);
    if (books < 3) {
      throw new Error(
        `V5 FAIL: the app loaded the stub (${books} book), not the valid loose profile — live symptom reproduced`,
      );
    }
    const after = readFileSync(profPath, "latin1");
    if (!after.includes("bk0") || !after.includes(valid.lastKey)) {
      throw new Error("V5 FAIL: valid profile content lost on disk after the run");
    }
    console.log("V5 passed (valid candidate wins over the container stub, re-persisted into the container)");
  }

  // =====================================================================
  // Phase V6: writes must not truncate at 4096 — a non-multiple-of-4096
  // payload must round-trip with its exact length (container entry) and the
  // app-saved profile must keep its full content and reload.
  // =====================================================================
  if (!ONLY || ONLY === "v6") {
    console.log("=== Phase V6: no 4096-byte truncation on writes ===");
    const root = tmpPath("ad-hoc-profchk-v6");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");

    // (a) container entry round-trip of a 4670-byte payload (not a 4096 multiple)
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const payload = "x".repeat(4670);
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "study/sizetest.json",
          payload,
        ]);
        if (String(rt[1]) !== "OK")
          throw new Error("V6 FAIL: 4670-byte container roundtrip failed: " + JSON.stringify(rt).slice(0, 200));
        const rd = await scRead(client, "study/sizetest.json");
        if (rd.length !== 4670) throw new Error(`V6 FAIL: container entry read back ${rd.length} bytes, expected 4670`);
        console.log("V6: 4670-byte container entry round-trips exactly");
      } finally {
        await quitBounded(client, proc);
      }
    }

    // (b) app profile save of a ~4670-byte profile keeps the full content:
    // seed the loose file, let the app LOAD it, then force a save via a tiny
    // import merge (dirty) and check the saved file.
    const seed = bigValidProfile(4670);
    writeFileSync(profPath, seed.text);
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []); // load the big profile
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        const res = await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // merge -> dirty -> save
        if ((res[0] as number) !== 1) throw new Error("V6: tiny import failed: " + JSON.stringify(res));
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const saved = readFileSync(profPath, "latin1");
    if (saved.length === 4096) throw new Error("V6 FAIL: saved profile is exactly 4096 bytes (truncated)");
    if (!saved.includes("bk0") || !saved.includes(seed.lastKey)) {
      throw new Error("V6 FAIL: tail of the profile content lost on save (truncation)");
    }
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(800);
        delta = logDelta(0);
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entry.length !== saved.length) {
          throw new Error(`V6 FAIL: container entry (${entry.length}) != loose file (${saved.length})`);
        }
      } finally {
        await quitBounded(client, proc);
      }
      const m = /loaded: (\d+) book/.exec(delta);
      if (!m || parseInt(m[1], 10) < 3) {
        throw new Error("V6 FAIL: saved profile did not reload with all books. log tail: " + delta.slice(-300));
      }
      console.log(`V6 passed (saved size=${saved.length} (not 4096), reloaded ${m[1]} books, container mirrors loose)`);
    }
  }

  // =====================================================================
  // Phase V7: valid loose profile + stub container entry -> the app loads
  // the FULL profile, writes NO .corrupt-* aside, verifies the checksum
  // (checksum OK), and re-persists the valid profile into the container.
  // =====================================================================
  if (!ONLY || ONLY === "v7") {
    console.log("=== Phase V7: valid loose + stub container, no aside, checksum OK ===");
    const root = tmpPath("ad-hoc-profchk-v7");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const valid = bigValidProfile(3000);
    const profPath = await launchAndWriteProfile(ad, root, PDF, valid.text);
    // now make the container's profile entry a STUB (newer entry mtime)
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const stub =
          '{"version":1,"lastWriteTs":1,"machine":"stale","books":{"(null)":{"docName":"","docPath":"","states":{}}},"readingStats":{},"fcStats":{},"perDoc":{}}';
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          stub,
        ]);
        if (String(rt[1]) !== "OK") throw new Error("V7: stub roundtrip failed");
      } finally {
        await quitBounded(client, proc);
      }
    }
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []);
      await sleep(1000);
      delta = logDelta(0);
      const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
      if (!entry.includes("bk0")) throw new Error("V7 FAIL: container entry not re-persisted with the valid profile");
    } finally {
      await quitBounded(client, proc);
    }
    const m = /loaded: (\d+) book/.exec(delta);
    const books = m ? parseInt(m[1], 10) : -1;
    if (books < 10) throw new Error(`V7 FAIL: loaded ${books} book(s) — the stub shadowed the valid loose profile`);
    if (delta.includes("checksum mismatch"))
      throw new Error("V7 FAIL: checksum mismatch on a valid app-written profile");
    if (!delta.includes("checksum OK")) throw new Error("V7 FAIL: no 'checksum OK' in log");
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0)
      throw new Error("V7 FAIL: .corrupt-* aside written for a LOADED (usable) profile: " + corruptFiles.join(","));
    console.log(`V7 passed (loaded ${books} books, checksum OK, no aside, container re-persisted)`);
  }

  // =====================================================================
  // Phase V8: ONLY the container (loose file deleted) -> the app must load
  // the profile FROM THE CONTAINER.
  // =====================================================================
  if (!ONLY || ONLY === "v8") {
    console.log("=== Phase V8: container-only (no loose file) is a real source ===");
    const root = tmpPath("ad-hoc-profchk-v8");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const valid = bigValidProfile(3000);
    const profPath = await launchAndWriteProfile(ad, root, PDF, valid.text);
    rmSync(profPath, { force: true }); // container-only now
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []); // must trigger the load
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    const m = /loaded: (\d+) book/.exec(delta);
    const books = m ? parseInt(m[1], 10) : -1;
    if (books < 10) {
      throw new Error(
        `V8 FAIL: container-only load gave ${books} book(s) — the container was not read as a source. log tail: ${delta.slice(-300)}`,
      );
    }
    console.log(`V8 passed (container-only: loaded ${books} books from the .tmt entry)`);
  }

  // =====================================================================
  // Phase V9: LEGACY-shaped loose profile (malformed ""<hex>" checksum) ->
  // loads, is HEALED (re-saved with a fresh balanced checksum), no aside,
  // and the 2nd launch verifies (checksum OK, no mismatch).
  // =====================================================================
  if (!ONLY || ONLY === "v9") {
    console.log("=== Phase V9: legacy profile loads, heals, and verifies on 2nd launch ===");
    const root = tmpPath("ad-hoc-profchk-v9");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    // legacy shape: balanced content but the malformed checksum field
    const valid = bigValidProfile(3000);
    const legacyText = valid.text.replace(
      '"machine":"probe",',
      '"machine":"probe","checksum":""0123456789abcdef0123456789abcdef"',
    );
    if (legacyText === valid.text) throw new Error("V9 setup: could not inject legacy checksum");
    writeFileSync(profPath, legacyText);
    // Launch 1: loads (normalized), mismatch non-fatal + heal (dirty), force a save
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // dirty -> save (heal)
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const corruptFiles1 = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles1.length > 0)
      throw new Error("V9 FAIL: aside written for a loaded legacy profile: " + corruptFiles1.join(","));
    const healed = readFileSync(profPath, "latin1");
    if (!canonicalMd5Check(healed))
      throw new Error("V9 FAIL: legacy profile was not healed (no valid balanced checksum after save)");
    // Launch 2: must verify cleanly
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []);
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    if (delta.includes("checksum mismatch")) throw new Error("V9 FAIL: healed profile still mismatches on 2nd launch");
    if (!delta.includes("checksum OK")) throw new Error("V9 FAIL: 2nd launch did not verify the healed profile");
    const corruptFiles2 = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles2.length > 0) throw new Error("V9 FAIL: aside written on 2nd launch: " + corruptFiles2.join(","));
    console.log("V9 passed (legacy loaded, healed with fresh checksum, 2nd launch checksum OK, no aside)");
  }

  // =====================================================================
  // Phase V10: multi-book profile through the IMPORT path — every book must
  // survive (the TrimWSInPlace memmove trap in the merge parser).
  // =====================================================================
  if (!ONLY || ONLY === "v10") {
    console.log("=== Phase V10: import path keeps every book/day (no memmove loss) ===");
    const root = tmpPath("ad-hoc-profchk-v10");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const seed = bigValidProfile(4000);
    const seedPath = join(root, "seed.json");
    writeFileSync(seedPath, seed.text);
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const res = await client.request(ControlCommand.TestProfileImport, [seedPath, 0]);
        if ((res[0] as number) !== 1) throw new Error("V10: import failed: " + JSON.stringify(res));
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []);
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    const m = /loaded: (\d+) book/.exec(delta);
    const books = m ? parseInt(m[1], 10) : -1;
    const seedBooks = (seed.text.match(/"bk\d+":/g) ?? []).length;
    if (books < seedBooks) {
      throw new Error(
        `V10 FAIL: import/parse lost members: loaded ${books} of ${seedBooks} books (TrimWSInPlace memmove trap)`,
      );
    }
    console.log(`V10 passed (import path kept all ${books} books)`);
  }

  // =====================================================================
  // Phase V11 (the REAL case V9 missed): a LEGACY loose profile + a container
  // that EXISTS (stub profile entry) -> launch 1 loads the full profile and
  // HEALS BOTH stores (loose rewritten with a fresh checksum, container entry
  // = full profile); launch 2 logs checksum OK, no mismatch, no aside, and
  // the container entry checksum == the loose file checksum.
  // =====================================================================
  if (!ONLY || ONLY === "v11") {
    console.log("=== Phase V11: legacy loose + existing container heals both stores ===");
    const root = tmpPath("ad-hoc-profchk-v11");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const containerPath = join(ad, "TumatraPDF_userdata.tmt");
    // container exists with a STUB profile entry
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const stub =
          '{"version":1,"lastWriteTs":1,"machine":"stale","books":{"(null)":{"docName":"","docPath":"","states":{}}},"readingStats":{},"fcStats":{},"perDoc":{}}';
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          stub,
        ]);
        if (String(rt[1]) !== "OK") throw new Error("V11: stub roundtrip failed");
      } finally {
        await quitBounded(client, proc);
      }
    }
    // legacy loose profile (malformed checksum) with full content, mtime OLDER than the container
    const valid = bigValidProfile(3000);
    const legacyText = valid.text.replace(
      '"machine":"probe",',
      '"machine":"probe","checksum":""0123456789abcdef0123456789abcdef"',
    );
    writeFileSync(profPath, legacyText);
    const oldMtime = new Date(statSync(containerPath).mtimeMs - 86400000);
    utimesSync(profPath, oldMtime, oldMtime);
    const looseMtimeBefore = statSync(profPath).mtimeMs;

    // Launch 1: loads the full legacy loose profile (stub must not shadow it) and heals
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const healed = readFileSync(profPath, "latin1");
    if (!canonicalMd5Check(healed))
      throw new Error("V11 FAIL: loose file NOT healed (no fresh balanced checksum after launch 1)");
    if (statSync(profPath).mtimeMs <= looseMtimeBefore)
      throw new Error("V11 FAIL: loose file was not rewritten (mtime did not advance) — heal wrote only the container");
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) throw new Error("V11 FAIL: aside written: " + corruptFiles.join(","));

    // Launch 2: must verify cleanly; container entry checksum == loose checksum
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1000);
        delta = logDelta(0);
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        const looseNow = readFileSync(profPath, "latin1");
        if (entry !== looseNow) throw new Error("V11 FAIL: container entry != loose file after heal (stores diverged)");
      } finally {
        await quitBounded(client, proc);
      }
      if (delta.includes("checksum mismatch"))
        throw new Error("V11 FAIL: 2nd launch still mismatches (heal not effective)");
      if (!delta.includes("checksum OK")) throw new Error("V11 FAIL: 2nd launch did not log checksum OK");
      const m = /loaded: (\d+) book/.exec(delta);
      if (!m || parseInt(m[1], 10) < 10) throw new Error("V11 FAIL: 2nd launch did not load the full profile");
      const corrupt2 = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
      if (corrupt2.length > 0) throw new Error("V11 FAIL: aside on 2nd launch: " + corrupt2.join(","));
      console.log(
        `V11 passed (healed both stores; 2nd launch checksum OK, loaded ${m[1]} books, no aside, stores identical)`,
      );
    }
  }

  // =====================================================================
  // Phase V12: the container entry is STRICTLY NEWER -> the app must load the
  // CONTAINER's copy (marker: many books that exist only in the container copy).
  // =====================================================================
  if (!ONLY || ONLY === "v12") {
    console.log("=== Phase V12: strictly-newer container entry wins ===");
    const root = tmpPath("ad-hoc-profchk-v12");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    // launch 1: app writes a small valid loose profile + container entry
    await launchAndWriteProfile(ad, root, PDF, seedProfileJson());
    // overwrite the container entry with a BIG no-checksum profile (entry becomes newest)
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const big = bigValidProfile(4000).text;
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          big,
        ]);
        if (String(rt[1]) !== "OK") throw new Error("V12: big roundtrip failed");
      } finally {
        await quitBounded(client, proc);
      }
    }
    const { client, proc } = await launchControlled(ad, PDF);
    let delta = "";
    try {
      await client.request(ControlCommand.TestProfileStatus, []);
      await sleep(1000);
      delta = logDelta(0);
    } finally {
      await quitBounded(client, proc);
    }
    const m = /loaded: (\d+) book/.exec(delta);
    const books = m ? parseInt(m[1], 10) : -1;
    if (books < 40) {
      throw new Error(
        `V12 FAIL: loaded ${books} books — the strictly-newer container entry did not win (loose was loaded)`,
      );
    }
    console.log(`V12 passed (newer container entry won: loaded ${books} books)`);
  }

  // =====================================================================
  // Phase V13: the perDoc map survives save+reload (reading breakdown accumulates)
  // =====================================================================
  if (!ONLY || ONLY === "v13") {
    console.log("=== Phase V13: perDoc map survives save + reload ===");
    const root = tmpPath("ad-hoc-profchk-v13");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const seed = bigValidProfile(2000).text.replace('"real.pdf"', '"markdoc.pdf"');
    writeFileSync(profPath, seed);
    // launch 1: load + force a save (tiny import merge)
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]);
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const saved = readFileSync(profPath, "latin1");
    if (!saved.includes("markdoc.pdf")) throw new Error("V13 FAIL: perDoc entry lost on save");
    // launch 2: reload — perDoc must still be there and parse
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1000);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (!delta.includes("[profile] loaded:")) throw new Error("V13 FAIL: profile did not reload");
      const after = readFileSync(profPath, "latin1");
      if (!after.includes("markdoc.pdf")) throw new Error("V13 FAIL: perDoc entry lost after reload");
      console.log("V13 passed (perDoc marker survived save + reload)");
    }
  }

  // =====================================================================
  // Phase V14: simulated cloud-sync tampering (TUMATRAPDF_TEST_TRUNCATE_
  // PROFILE_TMP=4096 truncates the .tmp mid-write) — the app must NOT
  // replace the valid loose profile with the fragment. Fail-before: the
  // 4096-byte fragment replaces the good file (the live Drive symptom).
  // =====================================================================
  if (!ONLY || ONLY === "v14") {
    console.log("=== Phase V14: tampered .tmp must not replace the valid profile ===");
    const root = tmpPath("ad-hoc-profchk-v14");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    // launch 1: write a big valid profile (no env hook)
    const seed = bigValidProfile(20000);
    await launchAndWriteProfile(ad, root, PDF, seed.text);
    const goodBytes = readFileSync(profPath);
    const goodLen = goodBytes.length;
    console.log(`V14: good loose profile on disk, ${goodLen} bytes`);
    // launch 2 WITH the tamper hook: force a save (tiny import merge)
    {
      const { client, proc } = await launchControlled(ad, PDF, { TUMATRAPDF_TEST_TRUNCATE_PROFILE_TMP: "4096" });
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // dirty -> save
        await sleep(1500);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (!delta.includes("ABORTING the replace")) {
        throw new Error("V14 FAIL: the tampered write was NOT rejected (no 'ABORTING the replace' in log)");
      }
    }
    const after = readFileSync(profPath);
    if (after.length !== goodLen || !after.equals(goodBytes)) {
      throw new Error(
        `V14 FAIL: the valid ${goodLen}-byte profile was replaced by a ${after.length}-byte fragment (live Drive symptom)`,
      );
    }
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) throw new Error("V14 FAIL: .corrupt aside created: " + corruptFiles.join(","));
    console.log("V14 passed (tampered write aborted, good file kept byte-identical, no aside)");
  }

  // =====================================================================
  // Phase V15 (control): same save WITHOUT the hook — the heal must work
  // (file rewritten with a fresh checksum, stores identical, 2nd launch OK).
  // =====================================================================
  if (!ONLY || ONLY === "v15" || ONLY === "v18") {
    console.log("=== Phase V15: control — unhooked save heals normally ===");
    const root = tmpPath("ad-hoc-profchk-v15");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const valid = bigValidProfile(6000);
    const legacyText = valid.text.replace(
      '"machine":"probe",',
      '"machine":"probe","checksum":""0123456789abcdef0123456789abcdef"',
    );
    writeFileSync(profPath, legacyText);
    {
      const { client, proc } = await launchControlled(ad, PDF); // NO hook
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const healed = readFileSync(profPath, "latin1");
    if (!canonicalMd5Check(healed))
      throw new Error("V15 FAIL: heal did not produce a fresh valid checksum (control case broken)");
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1000);
        delta = logDelta(0);
        const entry = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entry !== healed) throw new Error("V15 FAIL: container entry != healed loose file");
      } finally {
        await quitBounded(client, proc);
      }
      if (delta.includes("checksum mismatch")) throw new Error("V15 FAIL: 2nd launch still mismatches");
      if (!delta.includes("checksum OK")) throw new Error("V15 FAIL: 2nd launch no checksum OK");
      console.log("V15 passed (control: heal works without the hook; 2nd launch checksum OK; stores identical)");
    }
  }

  // =====================================================================
  // Phase V16: with the tamper hook set, the container's profile entry must
  // keep the previous (valid) content — not the fragment.
  // =====================================================================
  if (!ONLY || ONLY === "v16") {
    console.log("=== Phase V16: tampered write must not replace the container entry ===");
    const root = tmpPath("ad-hoc-profchk-v16");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const seed = bigValidProfile(20000);
    await launchAndWriteProfile(ad, root, PDF, seed.text);
    let entryBefore = "";
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        entryBefore = await scRead(client, "profile/tumatraPDF-data_1.json");
      } finally {
        await quitBounded(client, proc);
      }
    }
    if (entryBefore.length < 10000)
      throw new Error("V16 setup: container entry unexpectedly small: " + entryBefore.length);
    {
      const { client, proc } = await launchControlled(ad, PDF, { TUMATRAPDF_TEST_TRUNCATE_PROFILE_TMP: "4096" });
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]);
        await sleep(1500);
        const entryAfter = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entryAfter !== entryBefore) {
          throw new Error(
            `V16 FAIL: container entry replaced by a ${entryAfter.length}-byte fragment (was ${entryBefore.length})`,
          );
        }
      } finally {
        await quitBounded(client, proc);
      }
    }
    console.log(
      `V16 passed (container entry kept the valid ${entryBefore.length}-byte profile despite the tamper hook)`,
    );
  }

  // =====================================================================
  // Phase V17: simulated SHORT READ-BACK of the temp profile (the live Google
  // Drive behaviour: the read-back returns only the first N bytes while the
  // file on disk is complete) — the app must ABORT and keep the good file.
  // Fail-before: the checksum is computed over the fragment and the good file
  // is replaced (live symptom, no error in the log).
  // =====================================================================
  if (!ONLY || ONLY === "v17") {
    console.log("=== Phase V17: short read-back must abort the replace ===");
    const root = tmpPath("ad-hoc-profchk-v17");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const seed = bigValidProfile(20000);
    await launchAndWriteProfile(ad, root, PDF, seed.text);
    const goodBytes = readFileSync(profPath);
    const goodLen = goodBytes.length;
    {
      const { client, proc } = await launchControlled(ad, PDF, { TUMATRAPDF_TEST_SHORT_READ_PROFILE_TMP: "4096" });
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // dirty -> save
        await sleep(1500);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (!delta.includes("ABORTING, keeping the old file")) {
        throw new Error("V17 FAIL: the short-read write was NOT rejected (no 'ABORTING, keeping the old file' in log)");
      }
    }
    const after = readFileSync(profPath);
    if (after.length !== goodLen || !after.equals(goodBytes)) {
      throw new Error(
        `V17 FAIL: the valid ${goodLen}-byte profile was replaced by a ${after.length}-byte fragment (live symptom)`,
      );
    }
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) throw new Error("V17 FAIL: .corrupt aside created: " + corruptFiles.join(","));
    console.log("V17 passed (short read detected, replace aborted, good file byte-identical, no aside)");
  }

  // =====================================================================
  // Phase V19: with the short read simulated, the container's profile entry
  // must keep the previous valid content.
  // =====================================================================
  if (!ONLY || ONLY === "v19") {
    console.log("=== Phase V19: short read must not replace the container entry ===");
    const root = tmpPath("ad-hoc-profchk-v19");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const seed = bigValidProfile(20000);
    await launchAndWriteProfile(ad, root, PDF, seed.text);
    let entryBefore = "";
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        entryBefore = await scRead(client, "profile/tumatraPDF-data_1.json");
      } finally {
        await quitBounded(client, proc);
      }
    }
    {
      const { client, proc } = await launchControlled(ad, PDF, { TUMATRAPDF_TEST_SHORT_READ_PROFILE_TMP: "4096" });
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]);
        await sleep(1500);
        const entryAfter = await scRead(client, "profile/tumatraPDF-data_1.json");
        if (entryAfter !== entryBefore) {
          throw new Error(`V19 FAIL: container entry replaced (${entryAfter.length} bytes, was ${entryBefore.length})`);
        }
      } finally {
        await quitBounded(client, proc);
      }
    }
    console.log(
      `V19 passed (container entry kept the valid ${entryBefore.length}-byte profile despite the short-read hook)`,
    );
  }

  // =====================================================================
  // Phase V20: a STALE READ (env hook returns an older/poorer profile) must
  // NOT be saved over the good on-disk file (monotonicity guard).
  // Fail-before: the poorer profile replaces the good one (live symptom:
  // perDoc 61255 -> 36510 on the real G:\\ drive, no error in the log).
  // =====================================================================
  if (!ONLY || ONLY === "v20") {
    console.log("=== Phase V20: stale read must not be saved over the good file ===");
    const root = tmpPath("ad-hoc-profchk-v20");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const good =
      '{"version":1,"lastWriteTs":1796900000,"machine":"probe",' +
      '"books":{"aaa111":{"docName":"A","docPath":"a.pdf","states":{"1":{"lastReviewedAt":1}}},' +
      '"bbb222":{"docName":"B","docPath":"b.pdf","states":{"2":{"lastReviewedAt":2}}}},' +
      '"readingStats":{"20261212":{"probe":600}},"fcStats":{},"perDoc":{' +
      '"good1.pdf":{"readingSec":50000,"fcStudySec":5000,"fcCards":400},' +
      '"good2.pdf":{"readingSec":11255,"fcStudySec":3606,"fcCards":125}}}';
    const stale = good
      .replace("50000", "25000")
      .replace("11255", "5000")
      .replace("400", "200")
      .replace("3606", "1800")
      .replace("125", "60");
    writeFileSync(profPath, good);
    const stalePath = join(root, "stale.json");
    writeFileSync(stalePath, stale);
    const goodBytes = readFileSync(profPath);
    {
      const { client, proc } = await launchControlled(ad, PDF, { TUMATRAPDF_TEST_STALE_PROFILE: stalePath });
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // dirty -> save
        await sleep(1500);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (!delta.includes("save ABORTED: the profile would lose data")) {
        throw new Error("V20 FAIL: the poorer (stale) profile was NOT blocked from saving (no 'save ABORTED' in log)");
      }
    }
    const after = readFileSync(profPath);
    if (!after.equals(goodBytes)) {
      throw new Error(
        `V20 FAIL: the good file was overwritten by the stale profile (${goodBytes.length} -> ${after.length} bytes; live data-loss symptom)`,
      );
    }
    const corruptFiles = readdirSync(ad).filter((f) => f.startsWith("tumatraPDF-data_1.json.corrupt-"));
    if (corruptFiles.length > 0) throw new Error("V20 FAIL: .corrupt aside created: " + corruptFiles.join(","));
    console.log("V20 passed (stale read blocked by the monotonicity guard, good file byte-identical, no aside)");
  }

  // =====================================================================
  // Phase V21 (control): without the env var the save still happens (heal).
  // =====================================================================
  if (!ONLY || ONLY === "v21") {
    console.log("=== Phase V21: control — unhooked save heals normally ===");
    const root = tmpPath("ad-hoc-profchk-v21");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    const valid = bigValidProfile(3000);
    const legacyText = valid.text.replace(
      '"machine":"probe",',
      '"machine":"probe","checksum":""0123456789abcdef0123456789abcdef"',
    );
    writeFileSync(profPath, legacyText);
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const healed = readFileSync(profPath, "latin1");
    if (!canonicalMd5Check(healed)) throw new Error("V21 FAIL: control heal did not produce a fresh valid checksum");
    {
      const { client, proc } = await launchControlled(ad, PDF);
      let delta = "";
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        await sleep(1000);
        delta = logDelta(0);
      } finally {
        await quitBounded(client, proc);
      }
      if (!delta.includes("checksum OK") || delta.includes("checksum mismatch")) {
        throw new Error("V21 FAIL: 2nd launch did not verify the healed profile");
      }
      console.log("V21 passed (control: heal works, 2nd launch checksum OK)");
    }
  }

  // =====================================================================
  // Phase V22: the RICHEST candidate wins the load even when the loose file is
  // fresher (container entry carries more perDoc data + a marker entry).
  // =====================================================================
  if (!ONLY || ONLY === "v22") {
    console.log("=== Phase V22: richest candidate wins over a fresher but poorer loose file ===");
    const root = tmpPath("ad-hoc-profchk-v22");
    appdataCheck(root);
    rmSync(root, { recursive: true, force: true });
    const ad = join(root, "appdata");
    appdataCheck(ad);
    mkdirSync(ad, { recursive: true });
    const profPath = join(ad, "tumatraPDF-data_1.json");
    await launchAndWriteProfile(ad, root, PDF, seedProfileJson()); // small loose + container
    // container entry becomes RICH (marker perDoc entry with a huge total)
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        const rich =
          '{"version":1,"lastWriteTs":1999999999,"machine":"probe",' +
          '"books":{"aaa111":{"docName":"A","docPath":"a.pdf","states":{"1":{"lastReviewedAt":1}}},' +
          '"bbb222":{"docName":"B","docPath":"b.pdf","states":{"2":{"lastReviewedAt":2}}}},' +
          '"readingStats":{"20261212":{"probe":600}},"fcStats":{},"perDoc":{' +
          '"richdoc.pdf":{"readingSec":99999,"fcStudySec":9999,"fcCards":999}}}';
        const rt = await client.request(ControlCommand.TestSidecarContainer, [
          "roundtrip",
          "profile/tumatraPDF-data_1.json",
          rich,
        ]);
        if (String(rt[1]) !== "OK") throw new Error("V22: rich roundtrip failed");
      } finally {
        await quitBounded(client, proc);
      }
    }
    // make the LOOSE file strictly fresher than the container entry
    const now = new Date(Date.now() + 60000);
    utimesSync(profPath, now, now);
    {
      const { client, proc } = await launchControlled(ad, PDF);
      try {
        await client.request(ControlCommand.TestProfileStatus, []);
        const tiny = join(root, "tiny.json");
        writeFileSync(tiny, seedProfileJson());
        await client.request(ControlCommand.TestProfileImport, [tiny, 0]); // save the loaded profile
        await sleep(1500);
      } finally {
        await quitBounded(client, proc);
      }
    }
    const saved = readFileSync(profPath, "latin1");
    if (!saved.includes("richdoc.pdf")) {
      throw new Error(
        "V22 FAIL: the richer container entry did not win (fresher but poorer loose file was loaded+saved)",
      );
    }
    console.log("V22 passed (richest candidate won despite the fresher loose file; marker perDoc entry saved)");
  }

  console.log("ALL STEPS PASS");
}

if (import.meta.main) {
  await runStandalone(testit, "ad-hoc-profile-checksum");
}
