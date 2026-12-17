/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

// Sidecar container: one .tmt (LzSA archive) under the per-user data root
// holding all history sidecars compressed per entry. Install and portable
// builds share ONE container (the configured data root, resolved via
// ProfileDataGetDataRootTemp()) so history is not lost when switching
// between them. Writes are atomic (temp file in same dir +
// MoveFileExW MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) so a crash
// never leaves a half-written container. Loose sidecar files are kept as a
// read fallback (never deleted) so older builds and migration keep working.
//
// Sync-aware caveat: the data root may be a synced folder (e.g. Google Drive)
// where two machines can write the container concurrently. Atomic replace
// protects against a half-written file, and the corrupt-container fallback
// keeps data readable; a synced folder is therefore "last writer wins per
// entry" — document that, not a fix for concurrent writers.
//
// Entry names inside the container are RELATIVE paths of the data-root
// layout (stats/reading-stats.txt, study/<md5>.json) so a round-trip is
// lossless and a future writer can reproduce the exact tree.
// Phase 1 scope: reading-stats.txt, flashcard-stats.txt,
// stats/study-sessions.txt, per-book study/*.json. The profile JSON
// (tumatraPDF-data_1.json) is BIG and has its own versioning -> left OUT of
// phase 1 (phase 2). Per-book backups (study/backup/1d/*.json) are NOT
// imported: they are recovery copies, not primary data; including them would
// bloat the container and duplicate content already present once per book.

#include "base/Base.h"
#include "base/File.h"
#include "base/Win.h"
#include "base/LzmaSimpleArchive.h"

#include "Settings.h"
#include "AppSettings.h"
#include "AppTools.h"
#include "GlobalPrefs.h"
#include "Flashcard.h"
#include "ProfileData.h"
#include "SidecarContainer.h"

namespace sidecar {

// F1 race fix: SidecarWrite is an unlocked whole-container read-modify-write
// (read the ENTIRE archive, parse every entry, then rewrite it via temp file +
// MoveFileExW). The fc-save runs on a dedicated worker thread
// (Commands_Flashcard.cpp FlashcardSaveWorker -> FcSaveWriteJob -> SidecarWrite)
// while the UI thread flushes stats (ReadingStatsFlush / ProfileDataSaveNow ->
// SidecarWrite). Two threads inside the RMW at once = classic lost update: the
// second writer rebuilds the container from a stale read and clobbers the
// first writer's entry. Serialize the container RMW with ONE file-static
// reentrant CRITICAL_SECTION.
//
// Reentrancy: CRITICAL_SECTION is reentrant on the SAME thread, so the nested
// paths SidecarRead->SidecarWrite, SidecarWrite->EnsureMigrated->
// SidecarMigrateLegacy->SidecarWrite all re-acquire on the owning thread
// without deadlock. Single lock, no lock-order. The lock is held only across
// file I/O + MoveFileExW (no message pump, no UI wait, no cross-thread call),
// so it cannot deadlock against another thread. gMigrated is read/written only
// under this lock (EnsureMigrated / SidecarMigrateLegacy), making its
// check-and-set atomic without needing std::atomic.
//
// One-time init via a function-local static (thread-safe magic static, VS2015+):
// the heap-allocated section is intentionally NEVER deleted (process lifetime)
// to avoid an exit-order race with a thread still entering the lock.
struct SidecarLockInit {
    SidecarLockInit() { InitializeCriticalSection(&cs); }
    CRITICAL_SECTION cs;
};

static CRITICAL_SECTION& GetSidecarLock() {
    static SidecarLockInit* inst = new SidecarLockInit();
    return inst->cs;
}

// RAII guard: enter on construct, leave on destruct (reentrant-safe).
class SidecarLock {
  public:
    SidecarLock() { EnterCriticalSection(&GetSidecarLock()); }
    ~SidecarLock() { LeaveCriticalSection(&GetSidecarLock()); }
    SidecarLock(const SidecarLock&) = delete;
    SidecarLock& operator=(const SidecarLock&) = delete;
};

TempStr SidecarContainerPathTemp() {
    TempStr root = ProfileDataGetDataRootTemp();
    return path::JoinTemp(root, StrL("TumatraPDF_userdata.tmt"));
}

// one-time lazy migration of loose legacy sidecars into the container.
// called on first read/write/exists so gGlobalPrefs is already initialized.
static bool gMigrated = false;
// gMigrated is only ever read/written under the sidecar lock (this function and
// SidecarMigrateLegacy both run with the lock held), so the check-and-set below
// is atomic across threads without std::atomic. The lock is reentrant, so the
// callers that already hold it (SidecarRead/SidecarWrite/SidecarExists) do not
// deadlock.
static void EnsureMigrated() {
    SidecarLock lock;
    if (!gMigrated) {
        gMigrated = true;
        SidecarMigrateLegacy();
    }
}

static bool ReadFileBytes(Str path, Vec<u8>& out) {
    if (!file::Exists(path)) {
        return false;
    }
    Str d = file::ReadFile(path);
    if (!d.s) {
        return false;
    }
    out.Append(reinterpret_cast<const u8*>(d.s), d.len);
    return true;
}

static void LoosePathsTemp(Str name, Vec<TempStr>& out) {
    out.Clear();
    TempStr root = ProfileDataGetDataRootTemp();
    if (str::StartsWith(name, StrL("stats/"))) {
        out.Append(path::JoinTemp(root, name));
        if (str::Eq(name, StrL("stats/reading-stats.txt")) || str::Eq(name, StrL("stats/flashcard-stats.txt")) ||
            str::Eq(name, StrL("stats/study-sessions.txt"))) {
            TempStr settingsPath = GetSettingsPathTemp();
            TempStr sideDir = path::GetDirTemp(Str(settingsPath));
            Str base(name.s + 6, len(name) - 6); // skip "stats/"
            out.Append(path::JoinTemp(sideDir, base));
        }
        return;
    }
    if (str::StartsWith(name, StrL("study/"))) {
        TempStr studyDir = FlashcardStudyDir();
        Str base(name.s + 6, len(name) - 6); // skip "study/"
        out.Append(path::JoinTemp(studyDir, base));
        TempStr legacyDir = GetPathInAppDataDirTemp(StrL("FlashcardStudy"));
        out.Append(path::JoinTemp(legacyDir, base));
        return;
    }
    out.Append(path::JoinTemp(root, name));
}

static bool ReadFromLoose(Str name, Vec<u8>& out) {
    Vec<TempStr> paths;
    LoosePathsTemp(name, paths);
    for (int i = 0; i < len(paths); i++) {
        if (ReadFileBytes(Str(paths[i]), out)) {
            return true;
        }
    }
    return false;
}

bool SidecarEntryModifiedTime(const char* name, FILETIME* out) {
    if (out) {
        out->dwLowDateTime = 0;
        out->dwHighDateTime = 0;
    }
    TempStr containerPath = SidecarContainerPathTemp();
    Str container = file::ReadFile(Str(containerPath));
    if (!container.s) {
        return false;
    }
    lzma::SimpleArchive archive;
    if (!lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
        return false;
    }
    int idx = lzma::GetIdxFromName(&archive, Str(name));
    if (idx < 0) {
        return false;
    }
    if (out) {
        *out = archive.files[idx].ftModified;
    }
    return true;
}

bool SidecarProfileEntryWins() {
    TempStr containerPath = SidecarContainerPathTemp();
    if (!file::Exists(Str(containerPath))) {
        return false; // no container -> loose
    }
    TempStr loosePath = ProfileDataPathTemp();
    if (!file::Exists(Str(loosePath))) {
        return true; // only container exists
    }
    FILETIME entryMtime{};
    if (!SidecarEntryModifiedTime("profile/tumatraPDF-data_1.json", &entryMtime)) {
        return false; // entry absent/unknown -> loose wins
    }
    FILETIME looseMtime = file::GetModificationTime(Str(loosePath));
    // container entry wins only when it is at least as new as the loose file
    return FileTimeDiffInSecs(entryMtime, looseMtime) >= 0;
}

bool SidecarReadRaw(const char* name, Vec<u8>& out) {
    SidecarLock lock;
    Str nm(name);
    TempStr containerPath = SidecarContainerPathTemp();
    Str container = file::ReadFile(Str(containerPath));
    if (container.s) {
        lzma::SimpleArchive archive;
        if (lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
            int idx = lzma::GetIdxFromName(&archive, nm);
            if (idx >= 0) {
                size_t n = (size_t)archive.files[idx].uncompressedSize;
                u8* data = lzma::GetFileDataByName(&archive, nm, nullptr);
                if (data) {
                    out.Append(data, (int)n);
                    return true;
                }
            }
        }
    }
    return false;
}

bool SidecarRead(const char* name, Vec<u8>& out) {
    SidecarLock lock;
    EnsureMigrated();
    Str nm(name);
    TempStr containerPath = SidecarContainerPathTemp();

    // P3 staleness check: when reading the profile entry, if the loose profile
    // is newer than the container's PROFILE ENTRY (per-entry FILETIME from the
    // LzSA header — NOT the container FILE mtime, which ANY entry write bumps),
    // prefer the loose file and re-import it into the container so the
    // container catches up.
    if (str::Eq(nm, StrL("profile/tumatraPDF-data_1.json"))) {
        if (!SidecarProfileEntryWins()) {
            TempStr loosePath = ProfileDataPathTemp();
            if (file::Exists(Str(loosePath))) {
                Str looseJson = file::ReadFile(Str(loosePath));
                if (looseJson.s) {
                    out.Append(reinterpret_cast<const u8*>(looseJson.s), looseJson.len);
                    sidecar::SidecarWrite("profile/tumatraPDF-data_1.json", reinterpret_cast<const u8*>(looseJson.s),
                                          looseJson.len);
                    return true;
                }
            }
        }
    }

    Str container = file::ReadFile(Str(containerPath));
    if (container.s) {
        lzma::SimpleArchive archive;
        if (lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
            int idx = lzma::GetIdxFromName(&archive, nm);
            if (idx >= 0) {
                size_t n = (size_t)archive.files[idx].uncompressedSize;
                u8* data = lzma::GetFileDataByName(&archive, nm, nullptr);
                if (data) {
                    out.Append(data, (int)n);
                    return true;
                }
            }
        }
        // corrupt container: fall back to loose files (never crash)
    }
    return ReadFromLoose(nm, out);
}

bool SidecarExists(const char* name) {
    SidecarLock lock;
    EnsureMigrated();
    Str nm(name);
    TempStr containerPath = SidecarContainerPathTemp();
    Str container = file::ReadFile(Str(containerPath));
    if (container.s) {
        lzma::SimpleArchive archive;
        if (lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
            return lzma::GetIdxFromName(&archive, nm) >= 0;
        }
    }
    Vec<TempStr> paths;
    LoosePathsTemp(nm, paths);
    for (int i = 0; i < len(paths); i++) {
        if (file::Exists(Str(paths[i]))) {
            return true;
        }
    }
    return false;
}

bool SidecarWrite(const char* name, const u8* data, size_t len) {
    SidecarLock lock;
    EnsureMigrated();
    Str nm(name);
    TempStr containerPath = SidecarContainerPathTemp();

    // load existing container
    Vec<Str> names;
    Vec<Vec<u8>> payloads;
    Vec<FILETIME> entryTimes; // per-entry ftModified, preserved across rewrites
    Str container = file::ReadFile(Str(containerPath));
    if (container.s) {
        lzma::SimpleArchive archive;
        if (lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
            for (int i = 0; i < archive.filesCount; i++) {
                lzma::FileInfo& fi = archive.files[i];
                // copy the name out (container Str is local, will be destroyed)
                names.Append(str::Dup(Str(fi.name.s, (int)fi.name.len)).s);
                entryTimes.Append(fi.ftModified);
                u8* payload = lzma::GetFileDataByIdx(&archive, i, nullptr);
                Vec<u8> pl;
                if (payload) {
                    pl.Append(payload, (int)fi.uncompressedSize);
                }
                payloads.Append(pl);
            }
        }
    }

    // find or append target entry
    int idx = -1;
    for (int i = 0; i < names.len; i++) {
        if (str::Eq(names[i], nm)) {
            idx = i;
            break;
        }
    }
    Vec<u8> payload;
    payload.Append(data, (int)len);
    // dirty-guard: skip the atomic rewrite if the entry already holds identical
    // bytes (e.g. profile saved with no actual change). Avoids churn on the
    // synced Drive folder and never aborts the caller's action on failure.
    if (idx >= 0 && payloads[idx].len == (int)len && memcmp(payloads[idx].els, data, len) == 0) {
        return true;
    }
    if (idx >= 0) {
        names[idx] = nm;
        payloads[idx] = payload;
    } else {
        names.Append(nm);
        payloads.Append(payload);
    }
    // the changed/new entry gets a fresh mtime; all others keep theirs
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    if (idx >= 0) {
        entryTimes[idx] = now;
    } else {
        entryTimes.Append(now);
    }
    const FILETIME* timesPtr = (entryTimes.len == names.len) ? entryTimes.els : nullptr;

    // write atomically: temp file in same dir + MoveFileExW replace
    TempStr containerDir = path::GetDirTemp(containerPath);
    if (!dir::CreateAll(Str(containerDir))) {
        return false;
    }
    WCHAR tempPathW[MAX_PATH]{};
    WCHAR* dirW = CWStrTemp(containerDir);
    if (!GetTempFileNameW(dirW, L"tmt", 0, tempPathW)) {
        LogLastError();
        return false;
    }
    TempStr tempPath = ToUtf8Temp(tempPathW);
    if (!lzma::WriteSimpleArchive(Str(tempPath), names, payloads, timesPtr)) {
        file::Delete(Str(tempPath));
        return false;
    }
    // VERIFY-THEN-REPLACE: a cloud-sync client can truncate the temp archive
    // mid-write. Read it back and require the target entry to match the payload
    // byte-for-byte; if not, rewrite once, then give up and KEEP the previous
    // container (never replace it with a truncated archive).
    bool verified = false;
    for (int attempt = 1; attempt <= 3 && !verified; attempt++) {
        Str rb = file::ReadFile(Str(tempPath));
        // a synced-folder read-back can be SHORT — compare against the on-disk
        // size (never trust the read-back alone as the expected length)
        u64 diskLen = 0;
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(CWStrTemp(ToWStrTemp(Str(tempPath))), GetFileExInfoStandard, &fad)) {
            diskLen = fad.nFileSizeLow;
        }
        if (rb && (diskLen == 0 || (u64)rb.len == diskLen)) {
            lzma::SimpleArchive arch;
            if (lzma::ParseSimpleArchive((const u8*)rb.s, rb.len, &arch)) {
                u8* entryData = lzma::GetFileDataByName(&arch, nm, nullptr);
                if (entryData && (int)len == (int)arch.files[lzma::GetIdxFromName(&arch, nm)].uncompressedSize &&
                    memcmp(entryData, payload.els, (size_t)len) == 0) {
                    verified = true;
                }
            }
        }
        if (!verified) {
            logf("[sidecar] write WARNING: temp archive read-back mismatch for '%s' (attempt %d) — rewriting\n",
                 Str(name), attempt);
            lzma::WriteSimpleArchive(Str(tempPath), names, payloads, timesPtr);
        }
    }
    if (!verified) {
        logf(
            "[sidecar] write ERROR: temp archive '%s' could not be verified — ABORTING, keeping the previous "
            "container\n",
            Str(tempPath));
        file::Delete(Str(tempPath));
        return false;
    }
    BOOL ok =
        MoveFileExW(CWStrTemp(tempPath), CWStrTemp(containerPath), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) {
        LogLastError();
        file::Delete(Str(tempPath));
        return false;
    }
    return true;
}

// Per-day stat row: "YYYYMMDD <sec> [<cards>]" (flashcard has the cards field).
struct DayStat {
    int dateKey;
    int sec;
    int cards;
};

// Parse stats text into DayStat entries. isFlashcard => 3 fields per row.
// Same parsing contract as ProfImportSidecar (ProfileData.cpp).
static void ParseStatsRows(Str text, Vec<DayStat>& out, bool isFlashcard) {
    StrVec lines;
    Split(&lines, text, StrL("\n"), true);
    for (int i = 0; i < len(lines); i++) {
        Str line = lines[i];
        if (len(line) < 9) {
            continue;
        }
        char buf[64]{};
        int n = std::min(len(line), (int)(dimof(buf) - 1));
        memcpy(buf, line.s, (size_t)n);
        char* p1 = nullptr;
        long dateKeyL = strtol(buf, &p1, 10);
        if (p1 == buf || dateKeyL <= 19000101) {
            continue;
        }
        long secL = 0;
        char* p2 = p1;
        secL = strtol(p2, &p2, 10);
        if (p2 == p1 || secL < 0) {
            continue;
        }
        long cardsL = 0;
        if (isFlashcard) {
            char* p3 = p2;
            cardsL = strtol(p3, &p3, 10);
        }
        DayStat e;
        e.dateKey = (int)dateKeyL;
        e.sec = (int)secL;
        e.cards = isFlashcard ? (int)cardsL : 0;
        out.Append(e);
    }
}

// Merge `added` into `existing`: SUM sec/cards per dateKey, append new keys.
static void MergeStats(Vec<DayStat>& existing, Vec<DayStat>& added) {
    for (int i = 0; i < len(added); i++) {
        bool found = false;
        for (int j = 0; j < len(existing); j++) {
            if (existing[j].dateKey == added[i].dateKey) {
                existing[j].sec += added[i].sec;
                existing[j].cards += added[i].cards;
                found = true;
                break;
            }
        }
        if (!found) {
            existing.Append(added[i]);
        }
    }
}

// Format DayStat entries back to stats text (CRLF line endings, matching the app's writers).
static Str FormatStatsRows(Vec<DayStat>& daily, bool isFlashcard) {
    str::Builder sb;
    for (int i = 0; i < len(daily); i++) {
        if (isFlashcard) {
            sb.Append(fmt("%d %d %d\r\n", daily[i].dateKey, daily[i].sec, daily[i].cards));
        } else {
            sb.Append(fmt("%d %d\r\n", daily[i].dateKey, daily[i].sec));
        }
    }
    return sb.TakeStr();
}

int SidecarMigrateLegacy() {
    // Serialize the whole migration too: it can be invoked directly (e.g. the
    // T1 startup path) as well as via EnsureMigrated. Reentrant on the owning
    // thread, so the nested SidecarWrite calls below do not deadlock.
    SidecarLock lock;
    TempStr containerPath = SidecarContainerPathTemp();
    // Carry-over: the container used to be named "tumatraPDF-sidecar.tmt". When
    // the new name is absent but the old file exists in the same data root,
    // rename it atomically BEFORE any migration rebuild, so the existing
    // container (which can hold data not present in the loose files, e.g. the
    // profile JSON) is kept instead of being rebuilt from scratch. Idempotent:
    // when the new name already exists this is a no-op. On failure, log and
    // continue — the migration below then rebuilds from the loose files. The
    // old file is never deleted without being renamed first.
    if (!file::Exists(Str(containerPath))) {
        TempStr root = ProfileDataGetDataRootTemp();
        TempStr legacyPath = path::JoinTemp(root, StrL("tumatraPDF-sidecar.tmt"));
        if (file::Exists(Str(legacyPath))) {
            BOOL ok = MoveFileExW(CWStrTemp(legacyPath), CWStrTemp(containerPath),
                                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (ok) {
                logf("[sidecar] carried over legacy container %s -> %s\n", Str(legacyPath), Str(containerPath));
            } else {
                LogLastError();
                logf("[sidecar] carry-over of legacy container %s failed, rebuilding from loose files\n",
                     Str(legacyPath));
            }
        }
    }
    if (file::Exists(Str(containerPath))) {
        return 0; // already migrated (or carried over)
    }
    // Prevent recursion: SidecarWrite() calls EnsureMigrated() which would
    // re-enter SidecarMigrateLegacy() before the container is written. Setting
    // gMigrated here makes EnsureMigrated() a no-op during migration, so each
    // SidecarWrite simply appends/replaces without nested migration.
    gMigrated = true;
    int imported = 0;

    // the two stats sidecars: read from ALL loose locations, SUM-merge per day.
    // Canonical data root is primary; settings-dir fallback values are ADDED
    // (not max, not last-wins) because day rows accumulate per day.
    const char* statsNames[] = {"stats/reading-stats.txt", "stats/flashcard-stats.txt"};
    for (int i = 0; i < 2; i++) {
        bool isFlashcard = (i == 1);
        Vec<TempStr> paths;
        LoosePathsTemp(Str(statsNames[i]), paths);
        Vec<DayStat> merged;
        for (int j = 0; j < len(paths); j++) {
            Str p = Str(paths[j]);
            if (!file::Exists(p)) {
                continue;
            }
            Vec<u8> data;
            if (!ReadFileBytes(p, data) || len(data) == 0) {
                continue;
            }
            Str text(reinterpret_cast<const char*>(data.els), (int)data.len);
            Vec<DayStat> parsed;
            ParseStatsRows(text, parsed, isFlashcard);
            MergeStats(merged, parsed);
        }
        if (len(merged) > 0) {
            Str text = FormatStatsRows(merged, isFlashcard);
            if (SidecarWrite(statsNames[i], reinterpret_cast<const u8*>(text.s), text.len)) {
                imported++;
            }
        }
    }

    // study-sessions.txt: UNION across all loose locations, dedup exact lines.
    // Rows are <book>\t<sec>\t<min>\t<cards>\t<ts>\t<flag>; key = (book, ts).
    {
        Vec<TempStr> paths;
        LoosePathsTemp(StrL("stats/study-sessions.txt"), paths);
        StrVec seenLines;
        str::Builder sb;
        for (int j = 0; j < len(paths); j++) {
            Str p = Str(paths[j]);
            if (!file::Exists(p)) {
                continue;
            }
            Vec<u8> data;
            if (!ReadFileBytes(p, data) || len(data) == 0) {
                continue;
            }
            Str text(reinterpret_cast<const char*>(data.els), (int)data.len);
            StrVec lines;
            Split(&lines, text, StrL("\n"), true);
            for (int k = 0; k < len(lines); k++) {
                Str line = lines[k];
                if (len(line) < 9) {
                    continue;
                }
                bool dup = false;
                for (int m = 0; m < len(seenLines); m++) {
                    if (str::Eq(line, seenLines[m])) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    seenLines.Append(line);
                    sb.Append(Str(line.s, (int)line.len));
                    sb.AppendChar('\n');
                }
            }
        }
        if (len(seenLines) > 0) {
            Str text = sb.TakeStr();
            if (SidecarWrite("stats/study-sessions.txt", reinterpret_cast<const u8*>(text.s), text.len)) {
                imported++;
            }
        }
    }

    // per-book study JSONs: study/<hash>.json  (+ legacy FlashcardStudy fallback)
    {
        TempStr studyDir = FlashcardStudyDir();
        TempStr pat = path::JoinTemp(studyDir, StrL("*.json"));
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    continue;
                }
                TempStr baseName = ToUtf8Temp(fd.cFileName);
                TempStr entryName = fmt("study/%s", Str(baseName));
                Vec<u8> data;
                TempStr fullPath = path::JoinTemp(studyDir, baseName);
                if (!ReadFileBytes(Str(fullPath), data) || len(data) == 0) {
                    continue;
                }
                if (SidecarWrite(entryName.s, data.els, len(data))) {
                    imported++;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // P3: profile JSON (tumatraPDF-data_1.json) goes inside the container,
    // copy-only; the loose file stays as a frozen backup.
    {
        TempStr root = ProfileDataGetDataRootTemp();
        TempStr profilePath = path::JoinTemp(root, StrL("tumatraPDF-data_1.json"));
        Vec<u8> data;
        if (ReadFileBytes(Str(profilePath), data) && len(data) > 0) {
            if (SidecarWrite("profile/tumatraPDF-data_1.json", data.els, len(data))) {
                imported++;
            }
        }
    }

    // study/backup/1d/*.json backups are deliberately NOT imported: they are
    // recovery copies, not primary data; including them would bloat the
    // container and duplicate content already present once per book.

    logf("[sidecar] migrated %d legacy sidecar entry(ies) into container\n", imported);
    return imported;
}

} // namespace sidecar