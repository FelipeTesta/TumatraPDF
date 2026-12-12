/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

// Profile Memory core (FASE F1): single-file user-data store
// "tumatraPDF-data_1.json" in the profile dir (user-configured
// GlobalPrefs::profileDataDir, else the per-exe app-data dir). It aggregates
// every user-data category — per-book SM-2 study states (imported from the
// legacy <md5>.json files in the flashcard study dir), per-day reading and
// study stats (imported from the two stats sidecars), and per-document time
// counters (pulled from gFileHistory at save) — so export / sync / import can
// treat ONE portable unit. The legacy files keep being written as before and
// act as import / legacy views; the profile is the authoritative superset.
//
// Day entries are attributed per machine ("dateKey": {"machine": sec}) so two
// machines sharing this file through a cloud-synced folder merge exactly:
// each machine replaces only its own rows, and merged getters sum other
// machines' rows on top of the live local module. JSON is hand-written /
// hand-parsed (no library), in the same style as Flashcard.cpp; writes are
// atomic (temp file + MoveFileExW replace) so a crash or a Drive-sync stall
// mid-write can never leave a truncated file behind.

#include "base/Base.h"
#include "base/Crypto.h"
#include "base/File.h"

#include "AppTools.h"
#include "Settings.h"
#include "AppSettings.h"
#include "GlobalPrefs.h"
#include "Flashcard.h"
#include "FileHistory.h"
#include "ReadingStats.h"
#include "FlashcardStats.h"
#include "SidecarContainer.h"
#include "ProfileData.h"

// set by -for-testing cmd-line flag (SumatraConfig.cpp); never import during
// test runs to avoid touching live user app-data
extern bool gForTesting;

// the number in the file name is the format version (schema changes bump it)
// NOTE: must be a literal macro — StrL/compile-time length needs a literal
#define kProfileDataFileName StrL("tumatraPDF-data_1.json")
static const int kProfileDataVersion = 1;

// POD day row: one calendar day bucketed by the machine that earned it
struct ProfDayMachine {
    int dateKey = 0; // YYYYMMDD
    int sec = 0;
    int cards = 0;           // study rows only (0 for reading rows)
    char* machine = nullptr; // owned (str::Dup, freed by ProfFreeDays)
};

// per-document counters pulled from gFileHistory at save; docPath is the key
struct ProfDocEntry {
    char* docPath = nullptr; // owned
    int readingSec = 0;
    int fcStudySec = 0;
    int fcCards = 0;
};

// One book's study states inside the profile (strings owned by the profile)
struct ProfileBook {
    char* streamKey = nullptr; // owned: md5-of-PDF-path hex (legacy key)
    char* docName = nullptr;   // owned: base name of the book
    char* docPath = nullptr;   // owned: full path (sync marker)
    FlashcardStudyDoc study;
};

static struct {
    Vec<ProfileBook> books;
    Vec<ProfDayMachine> readingDaily;
    Vec<ProfDayMachine> studyDaily;
    Vec<ProfDocEntry> perDoc;
    i64 lastWriteTs = 0;
    bool loaded = false;
    bool dirty = false;
} gProfile;

static char* gProfileThisMachine = nullptr; // owned, set at first load
static bool gCloudRevertPending = false;    // newest backup slot is strictly newer than primary

// Round 8: richness of the profile as it was LOADED (baseline for the save
// monotonicity guard — the app must never write a profile with less data)
static i64 gLoadedPerDocTotal = 0;
static int gLoadedBooks = 0;
static int gLoadedDayRows = 0;

// A6: last F4 migration status string (owned by this module, freed on next set)
static char* gLastMigrationStatus = nullptr;

// F5: last portable import status string (owned by this module, freed on next set)
static char* gLastPortableImportStatus = nullptr;

// Frees the previous status string (if any) and stores a copy of 'text'.
// The returned Str from ProfileDataLastMigrationStatusTemp() is a BORROWED view;
// callers must NOT free it.
static void ProfSetLastMigrationStatus(Str text) {
    ::free(gLastMigrationStatus);
    gLastMigrationStatus = str::Dup(text).s;
}

// Frees the previous portable import status string (if any) and stores a copy of 'text'.
static void ProfSetLastPortableImportStatus(Str text) {
    ::free(gLastPortableImportStatus);
    gLastPortableImportStatus = str::Dup(text).s;
}

static bool ProfSaveInner();
static void ProfMaybeBackup();
static void ProfPullHistory();
static void ProfileDataEnsureLoaded();

// per-session (TabGroup) study stats
struct SessionStatRow {
    Str name;
    int readSec = 0;
    int fcSec = 0;
    int fcCards = 0;
    u32 lastUsedTs = 0; // unix seconds of the last recorded activity
    int windowId = 0;   // per-window-instance ID (0 = legacy single-window row)
};

static Vec<SessionStatRow> gSessionStats;
static bool gSessionStatsLoaded = false;
static int gSessionDirtySec = 0;
static int gSessionDirtyCards = 0;

static void ProfileDataLoadSessionStatsFromFile();
static Str ProfileDataSessionCleanName(Str s);

// forward: used by ProfMergeConflictedCopies before their definitions
static ProfileBook* ProfFindBook(Str keyHex);
static void ProfParseDaySection(Str json, const char* section, Vec<ProfDayMachine>& out);
static bool ProfDayPairPresent(Vec<ProfDayMachine>& v, int dateKey, Str machine);
static void ProfMergeConflictedCopies();

// forward: backup constants/slot dir are defined later (rolling-backups section)
static const int kProfBackupSlots = 9;
static const i64 kProfBackupSlotSec = 8 * 3600;
static TempStr ProfBackupDirTemp();
static i64 ProfSlotLastWriteTs(int slotIdx);

// forward: F7 integrity checksum helpers
static TempStr ProfReadChecksumTemp(Str json);
static TempStr ProfBlankChecksumTemp(Str json);
static TempStr ProfComputeChecksumTemp(Str json);
static TempStr ProfSubstChecksumTemp(Str json, Str hex);

// forward: F7 export/import — ProfCopyDirTree defined later (rolling-backups section)
static int ProfCopyDirTree(Str srcDir, TempStr dstDir);

// ---- the ONE data-root resolver (s64-R9o storage unification) ----
// All user study data hangs off a single data root:
//   <root>\tumatraPDF-data_1.json   (profile store; see ProfileDataPathTemp)
//   <root>\stats\reading-stats.txt  (ReadingStats sidecar)
//   <root>\stats\flashcard-stats.txt (FlashcardStats sidecar)
//   <root>\study\<md5>.json         (per-book study JSONs, only when the
//                                    legacy flashcardStudyDir override is UNSET)
//   <root>\backup\                  (rolling profile backups, F7)
// Spaces: the returned TempStr is an absolute dir, no trailing slash; callers
// path::JoinTemp() onto it. profileDataDir (advanced setting) wins when set;
// otherwise the per-exe app-data dir (installed/portable). A custom root that
// already exists is never wiped: migration into it is copy-only.
TempStr ProfileDataGetDataRootTemp() {
    Str custom = gGlobalPrefs->profileDataDir;
    if (custom && len(custom) > 0) {
        return (TempStr)custom.s;
    }
    return GetAppDataDirTemp();
}

// ---- small helpers ----

TempStr ProfileDataPathTemp() {
    TempStr root = ProfileDataGetDataRootTemp();
    return path::JoinTemp(root, kProfileDataFileName);
}

// single parse of the primary profile: version, books, day counts, lastWriteTs.
// false when the primary file does not exist.
bool ProfileDataStats(int* version, int* books, int* readingDays, int* studyDays, i64* lastWriteTs) {
    // EnsureLoaded FIRST: with no loose file the profile may live ONLY in the
    // .tmt container entry — the old file::Exists() gate skipped the load
    // entirely and the container was never read as a source.
    ProfileDataEnsureLoaded();
    if (!gProfile.loaded) {
        return false;
    }
    if (version) {
        *version = kProfileDataVersion;
    }
    if (books) {
        *books = (int)len(gProfile.books);
    }
    if (readingDays) {
        *readingDays = (int)len(gProfile.readingDaily);
    }
    if (studyDays) {
        *studyDays = (int)len(gProfile.studyDaily);
    }
    if (lastWriteTs) {
        *lastWriteTs = gProfile.lastWriteTs;
    }
    return true;
}

// this machine's name (attribution key when two machines share the file)
static char* ProfMachineNameDup() {
    WCHAR buf[64]{};
    DWORD n = dimof(buf);
    if (!GetComputerNameW(buf, &n) || n == 0) {
        return str::Dup(StrL("?")).s;
    }
    return str::Dup(ToUtf8Temp(WStr(buf, (int)n))).s;
}

static bool ProfIsThisMachine(Str machine) {
    return gProfileThisMachine && str::Eq(machine, gProfileThisMachine);
}

// md5-of-path hex key, same derivation as FlashcardStudyPath
static TempStr ProfBookKeyTemp(const char* pdfPath) {
    u8 digest[16];
    CalcMD5Digest(Str(pdfPath), digest);
    return str::MemToHexTemp(Str((const char*)digest, dimofi(digest)));
}

static void ProfFreeBook(ProfileBook& b) {
    ::free(b.streamKey);
    ::free(b.docName);
    ::free(b.docPath);
    b.study.states.Clear();
}

static void ProfFreeBooks(Vec<ProfileBook>& books) {
    for (int i = 0; i < len(books); i++) {
        ProfFreeBook(books[i]);
    }
    books.Clear();
}

static void ProfFreeDays(Vec<ProfDayMachine>& v) {
    for (int i = 0; i < len(v); i++) {
        ::free(v[i].machine);
    }
    v.Clear();
}

static void ProfFreeDocs(Vec<ProfDocEntry>& v) {
    for (int i = 0; i < len(v); i++) {
        ::free(v[i].docPath);
    }
    v.Clear();
}

// ---- hand-rolled JSON parsing (same style as Flashcard.cpp) ----
// The profile wraps the legacy per-book JSON shape verbatim ({"states": {...}})
// so the exported FlashcardStudy parse helpers work on raw slices.

// "name" as a JSON key token (\"name\") in the temp arena — fmt() rejects raw
// char* args, so build it here
// "name" wrapped as a JSON key token ("name") in the temp arena — fmt()
// rejects raw char* args, so build it here
static TempStr ProfQuotedNameTemp(const char* name) {
    str::Builder sb(32);
    sb.AppendChar('"');
    sb.Append(Str(name));
    sb.AppendChar('"');
    return sb.TakeStr();
}

// interior of the '{' ... matching-'}' block whose opening brace is at s[0],
// skipping over string literals (a "}" inside a string never closes). Empty
// Str when s[0] != '{' or the block is unterminated.
static Str ProfBlockInterior(Str s) {
    if (!s || !s.s || s.s[0] != '{') {
        return Str();
    }
    int depth = 0;
    bool inStr = false;
    for (int i = 0; i < len(s); i++) {
        char c = s.s[i];
        if (inStr) {
            if (c == '\\' && i + 1 < len(s)) {
                i++; // skip the escaped char
            } else if (c == '"') {
                inStr = false;
            }
            continue;
        }
        if (c == '"') {
            inStr = true;
        } else if (c == '{') {
            depth++;
        } else if (c == '}') {
            depth--;
            if (depth == 0) {
                return Str(s.s + 1, i - 1);
            }
        }
    }
    return Str();
}

// interior object of the '{' value of "name" in json (skips ws + colon).
// Empty when absent or the value is not an object.
static Str ProfSectionInterior(Str json, const char* name) {
    if (!json.s) {
        return Str();
    }
    TempStr quoted = ProfQuotedNameTemp(name);
    int idx = str::IndexOf(json, quoted);
    if (idx < 0) {
        return Str();
    }
    Str after = Str(json.s + idx + len(quoted));
    str::TrimWSInPlace(after, str::TrimOpt::Left);
    if (!after || after.s[0] != ':') {
        return Str();
    }
    after = Str(after.s + 1);
    str::TrimWSInPlace(after, str::TrimOpt::Left);
    return ProfBlockInterior(after);
}

// value of "\"name\": <n>" where <n> is a JSON number; def when absent/malformed
static i64 ProfNumField(Str json, const char* name, i64 def) {
    if (!json.s) {
        return def;
    }
    TempStr quoted = ProfQuotedNameTemp(name);
    int idx = str::IndexOf(json, quoted);
    if (idx < 0) {
        return def;
    }
    Str after = Str(json.s + idx + len(quoted));
    str::TrimWSInPlace(after, str::TrimOpt::Left);
    if (!after || after.s[0] != ':') {
        return def;
    }
    after = Str(after.s + 1);
    str::TrimWSInPlace(after, str::TrimOpt::Left);
    if (!after.s || len(after) == 0) {
        return def;
    }
    char buf[32]{};
    int n = std::min(len(after), (int)(dimof(buf) - 1));
    memcpy(buf, after.s, (size_t)n);
    char* end = nullptr;
    long long v = _strtoi64(buf, &end, 10);
    if (end == buf) {
        return def;
    }
    return v;
}

// unescape a raw JSON string token (object keys) into an owned heap string
static char* ProfUnescapeKeyDup(Str rawKey) {
    str::Builder sb;
    for (int i = 0; i < len(rawKey); i++) {
        char c = rawKey.s[i];
        if (c == '\\' && i + 1 < len(rawKey)) {
            i++;
            char e = rawKey.s[i];
            if (e == 'n') {
                c = '\n';
            } else if (e == 't') {
                c = '\t';
            } else if (e != 'u') {
                c = e; // covers \" and \\ (unicode escapes don't occur here)
            } else {
                c = '?';
            }
        }
        sb.AppendChar(c);
    }
    // heap-own the result (temp builder lives in the arena)
    return str::Dup(sb.TakeStr()).s;
}

// walk "key": <value> members of an object interior. Values are either an
// object (cb gets objInterior non-empty) or a number token (valueStr holds its
// digits) or a string token (raw, unescaped by the callback as needed)
template <typename T>
static void ProfForEachMember(Str interior, T cb) {
    if (!interior.s) {
        return;
    }
    const char* end = interior.s + len(interior);
    const char* p = interior.s;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r' || *p == ',')) {
            p++;
        }
        if (p >= end || *p != '"') {
            break;
        }
        const char* keyStart = p + 1;
        const char* keyEnd = keyStart;
        while (keyEnd < end && *keyEnd != '"') {
            keyEnd++;
        }
        if (keyEnd >= end) {
            break;
        }
        Str rawKey(keyStart, (int)(keyEnd - keyStart));
        p = keyEnd + 1;
        while (p < end && (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r' || *p == ':')) {
            p++;
        }
        if (p >= end) {
            break;
        }
        if (*p == '{') {
            Str val(p, (int)(end - p));
            Str objInterior = ProfBlockInterior(val);
            if (!objInterior.s) {
                break;
            }
            p = objInterior.s + len(objInterior) + 1; // past the closing '}'
            cb(rawKey, StrL(""), objInterior, true);
        } else {
            const char* vEnd = p;
            while (vEnd < end && *vEnd != ',') {
                vEnd++;
            }
            Str value(p, (int)(vEnd - p));
            cb(rawKey, value, Str(), false);
            p = vEnd;
        }
    }
}

// ---- ensure loaded / legacy import ----

// books section: "\"md5Key\": { \"docName\": ..., \"states\": { legacy shape } }"
static void ProfParseBooks(Str json, Vec<ProfileBook>& out) {
    Str sec = ProfSectionInterior(json, "books");
    if (!sec) {
        return;
    }
    ProfForEachMember(sec, [&](Str rawKey, Str valueTok, Str interior, bool isObj) {
        if (!isObj) {
            return;
        }
        ProfileBook b;
        b.streamKey = ProfUnescapeKeyDup(rawKey);
        // the Flashcard study parsers trim slices of their input via
        // TrimWSInPlace, which MEMMOVES the underlying buffer — parse each
        // book from a copy so the member iterator's buffer stays intact
        // (otherwise only the FIRST book of a multi-book profile parsed)
        TempStr bookCopy = str::DupTemp(interior);
        b.docName = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docName"));
        b.docPath = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docPath"));
        // states: the legacy parser finds "states" inside any JSON text
        FlashcardStudyParseJsonInto(bookCopy, b.study);
        out.Append(b);
    });
}

// legacy sidecar line format: "YYYYMMDD <sec>" (reading) and
// "YYYYMMDD <sec> <cards>" (study); attributed to this machine on import
static void ProfImportSidecar(Str text, Vec<ProfDayMachine>& out, bool isStudy) {
    StrVec lines;
    Split(&lines, text, StrL("\n"), true);
    char* machine = ProfMachineNameDup();
    Str machineStr = Str(machine);
    for (Str line : lines) {
        if (len(line) < 9) {
            continue;
        }
        char buf[64]{};
        int n = std::min(len(line), (int)(dimof(buf) - 1));
        memcpy(buf, line.s, (size_t)n);
        char* p1 = nullptr;
        long dateKeyL = strtol(buf, &p1, 10);
        long secL = 0;
        long cardsL = 0;
        int fields = 0;
        if (p1 != buf) {
            fields = 1;
            char* p2 = p1;
            secL = strtol(p2, &p2, 10);
            if (p2 != p1) {
                fields = 2;
                if (isStudy) {
                    char* p3 = p2;
                    cardsL = strtol(p3, &p3, 10);
                    if (p3 != p2) {
                        fields = 3;
                    }
                }
            }
        }
        if (fields >= 2 && dateKeyL > 19000101 && secL >= 0) {
            ProfDayMachine e;
            e.dateKey = (int)dateKeyL;
            e.sec = (int)secL;
            e.cards = (fields == 3) ? (int)cardsL : 0;
            e.machine = str::Dup(machineStr).s;
            out.Append(e);
        }
    }
    ::free(machine);
}

// pull per-book study JSONs from a specific legacy study dir into outBooks.
// Never deletes anything in dir. Appends without key dedup (caller dedups).
static void ProfImportBooksFromDir(Vec<ProfileBook>& outBooks, TempStr dir) {
    if (!dir) {
        return;
    }
    TempStr pattern = path::JoinTemp(Str(dir), StrL("*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr file = path::JoinTemp(Str(dir), ToUtf8Temp(WStr(fd.cFileName)));
        Str json = file::ReadFile(Str(file));
        if (!json) {
            continue;
        }
        ProfileBook b;
        // the Flashcard parsers mutate via TrimWSInPlace (memmove) — parse from a copy
        TempStr jsonCopy = str::DupTemp(json);
        b.docName = FlashcardStudyParseJsonStringFieldDup(jsonCopy, StrL("docName"));
        b.docPath = FlashcardStudyParseJsonStringFieldDup(jsonCopy, StrL("docPath"));
        FlashcardStudyParseJsonInto(jsonCopy, b.study);
        if (b.docPath) {
            b.streamKey = str::Dup(ProfBookKeyTemp(b.docPath)).s;
        }
        if (len(b.study.states) > 0 || b.docName) {
            outBooks.Append(b);
        } else {
            ProfFreeBook(b); // scratch/legacy file with no usable data
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

// write whole sidecar to the .tmt container and reset dirty counters
static void ProfileDataSessionFlush() {
    str::Builder sb;
    for (auto& row : gSessionStats) {
        sb.Append(fmt("%s\t%d\t%d\t%d\t%u\t%d\n", row.name, row.readSec, row.fcSec, row.fcCards,
                      (unsigned)row.lastUsedTs, row.windowId));
    }
    Str data = sb.TakeStr();
    // write to the .tmt container (canonical store). Loose legacy files stay
    // frozen backup — never written.
    bool ok = sidecar::SidecarWrite("stats/study-sessions.txt", reinterpret_cast<const u8*>(data.s), data.len);
    str::Free(data);
    if (!ok) {
        logf("[stats] session sidecar container write FAILED\n");
    }
    gSessionDirtySec = 0;
    gSessionDirtyCards = 0;
}

// ensure session stats are loaded (triggers backfill on first call)
static void ProfileDataEnsureSessionStatsLoaded() {
    if (gSessionStatsLoaded) {
        return;
    }
    gSessionStatsLoaded = true;

    // ---- one-time backfill (seed) ----
    // skip if marker file already exists
    TempStr statsDir = ProfileDataGetDataRootTemp();
    statsDir = path::JoinTemp(statsDir, StrL("stats"));
    TempStr seededFile = path::JoinTemp(statsDir, StrL("study-sessions.seeded"));
    if (file::Exists(seededFile)) {
        // marker exists => already seeded, just ensure dir
        if (!dir::CreateAll(Str(statsDir))) {
            logf("[stats] could not create stats dir\n");
        }
        // load the sidecar file
        ProfileDataLoadSessionStatsFromFile();
        return;
    }

    // ensure stats dir exists
    if (!dir::CreateAll(Str(statsDir))) {
        logf("[stats] could not create stats dir for backfill\n");
        // still try to load any existing file
        ProfileDataLoadSessionStatsFromFile();
        return;
    }

    // seed from gGlobalPrefs->tabGroups and gFileHistory
    // include FileHistory.h if needed (already included at line 31)
    if (gGlobalPrefs && gGlobalPrefs->tabGroups && len(*gGlobalPrefs->tabGroups) > 0) {
        for (auto* group : *gGlobalPrefs->tabGroups) {
            if (!group || !group->name || str::IsEmptyOrWhiteSpace(Str(group->name))) {
                continue;
            }
            Str groupName = Str(group->name);
            int rSec = 0, fcSec = 0, fcCards = 0;
            if (group->tabFiles) {
                for (auto* tf : *group->tabFiles) {
                    FileState* fs = gFileHistory.FindByPath(Str(tf->path));
                    if (fs) {
                        rSec += fs->readingTimeSec;
                        fcSec += fs->flashcardStudyTimeSec;
                        fcCards += fs->flashcardCardsDone;
                    }
                }
            }
            // upsert: check if row with same name already exists (windowId=0 for seed)
            bool found = false;
            for (auto& entry : gSessionStats) {
                if (str::EqI(entry.name, groupName) && entry.windowId == 0) {
                    entry.readSec += rSec;
                    entry.fcSec += fcSec;
                    entry.fcCards += fcCards;
                    found = true;
                    break;
                }
            }
            if (!found) {
                gSessionStats.Append({str::Dup(groupName), rSec, fcSec, fcCards, 0, 0}); // windowId=0 for legacy compat
            }
        }
    }
    // write sidecar to the .tmt container (6 fields: name, readSec, fcSec,
    // fcCards, lastUsedTs, windowId). Loose legacy files stay frozen backup.
    {
        str::Builder sb;
        for (auto& entry : gSessionStats) {
            sb.Append(fmt("%s\t%d\t%d\t%d\t%u\t%d\n", entry.name, entry.readSec, entry.fcSec, entry.fcCards,
                          (unsigned)entry.lastUsedTs, entry.windowId));
        }
        Str data = sb.TakeStr();
        sidecar::SidecarWrite("stats/study-sessions.txt", reinterpret_cast<const u8*>(data.s), data.len);
        str::Free(data);
    }
    // write marker file
    {
        TempStr markerPath = path::JoinTemp(statsDir, StrL("study-sessions.seeded"));
        file::WriteFile(markerPath, StrL("1\n"));
    }
    logf("[stats] sessions backfill: %d groups seeded\n", gSessionStats.len);

    // load the sidecar file into memory
    ProfileDataLoadSessionStatsFromFile();
}

// load session stats from the sidecar file (called by EnsureLoaded after backfill)
// reads from the .tmt container, falling back to the frozen loose file.
static void ProfileDataLoadSessionStatsFromFile() {
    Vec<u8> bytes;
    if (!sidecar::SidecarRead("stats/study-sessions.txt", bytes) || !bytes.els) {
        // no file yet; gSessionStats stays empty
        return;
    }
    Str d(reinterpret_cast<const char*>(bytes.els), (int)bytes.len);
    StrVec lines;
    Split(&lines, d, StrL("\n"), true);
    gSessionStats.Clear();
    for (Str line : lines) {
        if (len(line) < 5) continue;
        int t1 = str::IndexOfChar(line, '\t');
        if (t1 <= 0) continue;
        Str rest(line.s + t1 + 1, line.len - t1 - 1);
        int t2 = str::IndexOfChar(rest, '\t');
        if (t2 < 0) continue;
        Str rest2(rest.s + t2 + 1, rest.len - t2 - 1);
        // fields: name \t readSec \t fcSec \t fcCards [\t lastUsedTs [\t windowId]]
        int t3 = str::IndexOfChar(rest2, '\t');
        Str fcSecB = (t3 >= 0) ? Str(rest2.s, t3) : rest2;
        Str tail = (t3 >= 0) ? Str(rest2.s + t3 + 1, rest2.len - t3 - 1) : Str{};
        Str fcCardsB = tail;
        u32 lastUsed = 0;
        int windowId = 0;
        if (tail.s) {
            int t4 = str::IndexOfChar(tail, '\t');
            if (t4 >= 0) {
                fcCardsB = Str(tail.s, t4);
                Str tsB(tail.s + t4 + 1, tail.len - t4 - 1);
                lastUsed = (u32)_strtoi64(CStrTemp(tsB), nullptr, 10);
                // optional 6th field: windowId
                int t5 = str::IndexOfChar(tsB, '\t');
                if (t5 >= 0) {
                    Str windowIdB(tsB.s + t5 + 1, tsB.len - t5 - 1);
                    windowId = (int)_strtoi64(CStrTemp(windowIdB), nullptr, 10);
                }
            }
        }
        Str name(line.s, t1);
        Str rSecB(rest.s, t2);
        int readSec = (int)_strtoi64(CStrTemp(rSecB), nullptr, 10);
        int fcSec = (int)_strtoi64(CStrTemp(fcSecB), nullptr, 10);
        int fcCards = fcCardsB.s ? (int)_strtoi64(CStrTemp(fcCardsB), nullptr, 10) : 0;
        // find row by (name, windowId) or create
        bool found = false;
        for (auto& entry : gSessionStats) {
            if (str::EqI(entry.name, name) && entry.windowId == windowId) {
                entry.readSec += readSec;
                entry.fcSec += fcSec;
                entry.fcCards += fcCards;
                if (lastUsed > entry.lastUsedTs) {
                    entry.lastUsedTs = lastUsed;
                }
                found = true;
                break;
            }
        }
        if (!found) gSessionStats.Append({str::Dup(name), readSec, fcSec, fcCards, lastUsed, windowId});
    }
}

void ProfileDataAddSessionReadingSec(Str group, int sec, int windowId) {
    if (!group.s || !*group.s || sec <= 0) {
        return;
    }
    ProfileDataEnsureSessionStatsLoaded();
    Str g = ProfileDataSessionCleanName(group);
    if (!g.s) return;
    u32 now = (u32)time(nullptr);
    // find row by (name, windowId) or create
    bool found = false;
    for (auto& entry : gSessionStats) {
        if (str::EqI(entry.name, g) && entry.windowId == windowId) {
            entry.readSec += sec;
            entry.lastUsedTs = now;
            gSessionDirtySec += sec;
            found = true;
            break;
        }
    }
    if (!found) {
        gSessionStats.Append({g, sec, 0, 0, now, windowId});
        gSessionDirtySec += sec;
    }
    // flush if threshold reached
    if (gSessionDirtySec >= 60) {
        ProfileDataSessionFlush();
    }
}

// heap-owned dup of a name with TAB/CR/LF replaced by spaces; empty -> {}
static Str ProfileDataSessionCleanName(Str s) {
    if (!s.s || s.len == 0) return {};
    TempStr d = str::DupTemp(s);
    for (int i = 0; i < len(d); i++) {
        if (d.s[i] == '\t' || d.s[i] == '\r' || d.s[i] == '\n') d.s[i] = ' ';
    }
    if (d.len == 0) return {};
    return str::Dup(d);
}

void ProfileDataAddSessionStudySec(Str group, int sec, int windowId) {
    if (!group.s || !*group.s || sec <= 0) {
        return;
    }
    ProfileDataEnsureSessionStatsLoaded();
    Str g = ProfileDataSessionCleanName(group);
    if (!g.s) return;
    u32 now = (u32)time(nullptr);
    // find row by (name, windowId) or create
    bool found = false;
    for (auto& entry : gSessionStats) {
        if (str::EqI(entry.name, g) && entry.windowId == windowId) {
            entry.fcSec += sec;
            entry.lastUsedTs = now;
            gSessionDirtySec += sec;
            found = true;
            break;
        }
    }
    if (!found) {
        gSessionStats.Append({g, 0, sec, 0, now, windowId});
        gSessionDirtySec += sec;
    }
    if (gSessionDirtySec >= 60) {
        ProfileDataSessionFlush();
    }
}

void ProfileDataAddSessionCard(Str group, int windowId) {
    if (!group.s || !*group.s) {
        return;
    }
    ProfileDataEnsureSessionStatsLoaded();
    Str g = ProfileDataSessionCleanName(group);
    if (!g.s) return;
    u32 now = (u32)time(nullptr);
    // find row by (name, windowId) or create
    bool found = false;
    for (auto& entry : gSessionStats) {
        if (str::EqI(entry.name, g) && entry.windowId == windowId) {
            entry.fcCards++;
            entry.lastUsedTs = now;
            gSessionDirtyCards++;
            found = true;
            break;
        }
    }
    if (!found) {
        gSessionStats.Append({g, 0, 0, 1, now, windowId});
        gSessionDirtyCards++;
    }
    // flush if threshold reached (60 seconds OR 20 cards)
    if (gSessionDirtySec >= 60 || gSessionDirtyCards >= 20) {
        ProfileDataSessionFlush();
    }
}

void ProfileDataGetSessionStats(Vec<SessionStatEntry>& out) {
    ProfileDataEnsureSessionStatsLoaded();
    out.Clear();

    // Merge rows by group name (case-insensitive) for display.
    // Sum counters, take max lastUsedTs. The merged entry's windowId is 0 (not window-specific).
    // Raw per-window rows remain available via ProfileDataGetAllSessionStats.
    struct MergedEntry {
        Str name;
        int readSec = 0;
        int fcSec = 0;
        int fcCards = 0;
        u32 lastUsedTs = 0;
    };
    Vec<MergedEntry> merged;

    for (auto& entry : gSessionStats) {
        if (entry.readSec == 0 && entry.fcSec == 0 && entry.fcCards == 0) {
            continue;
        }
        int idx = -1;
        for (int i = 0; i < len(merged); i++) {
            if (str::EqI(merged[i].name, entry.name)) {
                idx = i;
                break;
            }
        }
        if (idx < 0) {
            merged.Append({str::Dup(entry.name), entry.readSec, entry.fcSec, entry.fcCards, entry.lastUsedTs});
        } else {
            merged[idx].readSec += entry.readSec;
            merged[idx].fcSec += entry.fcSec;
            merged[idx].fcCards += entry.fcCards;
            if (entry.lastUsedTs > merged[idx].lastUsedTs) {
                merged[idx].lastUsedTs = entry.lastUsedTs;
            }
        }
    }
    for (auto& m : merged) {
        out.Append({m.name, m.readSec, m.fcSec, m.fcCards, m.lastUsedTs, 0});
    }
}

void ProfileDataRenameSession(Str oldName, Str newName) {
    if (!oldName.s || !*oldName.s) {
        return;
    }
    if (!newName.s || *newName.s == 0) {
        return; // no-op if new name empty
    }
    Str on = ProfileDataSessionCleanName(oldName);
    Str nn = ProfileDataSessionCleanName(newName);
    if (!on.s || !nn.s || str::EqI(on, nn)) {
        return;
    }
    ProfileDataEnsureSessionStatsLoaded();
    // find ALL old rows (by name, any windowId)
    Vec<int> oldIndices;
    for (int i = 0; i < len(gSessionStats); i++) {
        if (str::EqI(gSessionStats[i].name, on)) {
            oldIndices.Append(i);
        }
    }
    if (len(oldIndices) == 0) {
        return; // old name not found
    }
    // check if new name rows already exist (any windowId)
    Vec<int> newIndices;
    for (int i = 0; i < len(gSessionStats); i++) {
        if (str::EqI(gSessionStats[i].name, nn)) {
            newIndices.Append(i);
        }
    }
    if (len(newIndices) > 0) {
        // MERGE: for each old row, find matching new row by windowId, or merge into first new row
        for (int oldIdx : oldIndices) {
            int matchedNewIdx = -1;
            // try to match by windowId
            for (int newIdx : newIndices) {
                if (gSessionStats[newIdx].windowId == gSessionStats[oldIdx].windowId) {
                    matchedNewIdx = newIdx;
                    break;
                }
            }
            if (matchedNewIdx < 0) {
                // no matching windowId, merge into first new row
                matchedNewIdx = newIndices[0];
            }
            gSessionStats[matchedNewIdx].readSec += gSessionStats[oldIdx].readSec;
            gSessionStats[matchedNewIdx].fcSec += gSessionStats[oldIdx].fcSec;
            gSessionStats[matchedNewIdx].fcCards += gSessionStats[oldIdx].fcCards;
            if (gSessionStats[oldIdx].lastUsedTs > gSessionStats[matchedNewIdx].lastUsedTs) {
                gSessionStats[matchedNewIdx].lastUsedTs = gSessionStats[oldIdx].lastUsedTs;
            }
        }
        // remove all old rows (iterate backwards to keep indices valid)
        for (int i = len(oldIndices) - 1; i >= 0; i--) {
            int idx = oldIndices[i];
            gSessionStats[idx] = gSessionStats[len(gSessionStats) - 1];
            gSessionStats.Pop();
        }
    } else {
        // just rename all old rows' name
        for (int oldIdx : oldIndices) {
            gSessionStats[oldIdx].name = nn;
        }
    }
    ProfileDataSessionFlush();
}

// Adopt a legacy session row (windowId=0) for 'group' by 'windowInstanceId'.
// Returns true if a legacy row was found and adopted.
bool ProfileDataAdoptLegacySessionRow(Str group, int windowInstanceId) {
    if (!group.s || !*group.s || windowInstanceId <= 0) {
        return false;
    }
    ProfileDataEnsureSessionStatsLoaded();
    Str g = ProfileDataSessionCleanName(group);
    if (!g.s) return false;
    for (auto& entry : gSessionStats) {
        if (str::EqI(entry.name, g) && entry.windowId == 0) {
            entry.windowId = windowInstanceId;
            ProfileDataSessionFlush();
            return true;
        }
    }
    return false;
}

// Get all session stats rows (including zero-value rows) for control-pipe dump.
void ProfileDataGetAllSessionStats(Vec<SessionStatEntry>& out) {
    ProfileDataEnsureSessionStatsLoaded();
    out.Clear();
    for (auto& entry : gSessionStats) {
        out.Append({entry.name, entry.readSec, entry.fcSec, entry.fcCards, entry.lastUsedTs, entry.windowId});
    }
}

// flush session stats if dirty threshold reached
void ProfileDataFlushSessionsIfNeeded() {
    if (gSessionDirtySec <= 0 && gSessionDirtyCards <= 0) {
        return;
    }
    ProfileDataSessionFlush();
}

// legacy sidecar lived next to the settings file — kept readable as fallback
// and as the copy source for the one-time migration; never deleted
static TempStr ProfSidecarReadPathTemp(Str name) {
    TempStr root = ProfileDataGetDataRootTemp();
    TempStr newPath = path::JoinTemp(path::JoinTemp(root, StrL("stats")), name);
    if (file::Exists(newPath)) {
        return newPath;
    }
    TempStr settingsPath = GetSettingsPathTemp();
    TempStr sideDir = path::GetDirTemp(Str(settingsPath));
    TempStr legacyPath = path::JoinTemp(Str(sideDir), name);
    if (file::Exists(legacyPath)) {
        return legacyPath;
    }
    return newPath;
}

static void ProfImportLegacy() {
    ProfImportBooksFromDir(gProfile.books, FlashcardStudyDir());
    TempStr rcPath = ProfSidecarReadPathTemp(StrL("reading-stats.txt"));
    Str rcText = file::ReadFile(Str(rcPath));
    if (rcText) {
        ProfImportSidecar(rcText, gProfile.readingDaily, false);
    }
    TempStr fcPath = ProfSidecarReadPathTemp(StrL("flashcard-stats.txt"));
    Str fcText = file::ReadFile(Str(fcPath));
    if (fcText) {
        ProfImportSidecar(fcText, gProfile.studyDaily, true);
    }
    logf("[profile] legacy import: %d book(s), %d reading day(s), %d study day(s)\n", len(gProfile.books),
         len(gProfile.readingDaily), len(gProfile.studyDaily));
}

// F5: one-time silent Portable→Install import. Runs only when the Install
// build has no profile data of its own and the portable exe-adjacent location
// holds data worth adopting (primary json, legacy study books, or non-empty
// sidecars). Reads from the portable side only — never deletes anything there.
// Installed side: books via ProfImportBooksFromDir(portable study dir),
// sidecars via ProfImportSidecar(portable sidecar text), primary json via
// ProfParseBooks-style struct load. Target is empty → set wholesale.
static void ProfImportPortableInstall() {
    if (gForTesting) {
        logf("[profile] portable import: skipped (-for-testing)\n");
        ProfSetLastPortableImportStatus(StrL("Portable import skipped (test mode)."));
        return;
    }
    if (IsRunningInPortableMode()) {
        ProfSetLastPortableImportStatus(StrL("Portable import skipped: this is the portable build."));
        return;
    }
    Str custom = gGlobalPrefs->profileDataDir;
    if (custom && len(custom) > 0) {
        ProfSetLastPortableImportStatus(StrL("Portable import skipped: a data folder is configured."));
        return; // user chose a custom profile dir — not the default install path
    }

    // ---- portable exe-adjacent location ----
    TempStr portableDir = GetSelfExeDirTemp();
    TempStr portablePrimaryPath = path::JoinTemp(Str(portableDir), kProfileDataFileName);
    Str portablePrimary = file::ReadFile(Str(portablePrimaryPath));
    bool hasPortablePrimary = portablePrimary && ProfBlockInterior(portablePrimary);

    // portable legacy study books: <exeDir>\FlashcardStudy\*.json
    TempStr portableStudyDir = path::JoinTemp(Str(portableDir), StrL("FlashcardStudy"));
    bool hasPortableBooks = false;
    {
        TempStr pat = path::JoinTemp(Str(portableStudyDir), StrL("*.json"));
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    continue;
                }
                hasPortableBooks = true;
                break;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }

    // portable sidecars live next to the portable exe (settings dir == exe dir)
    TempStr portableRcPath = path::JoinTemp(Str(portableDir), StrL("reading-stats.txt"));
    TempStr portableFcPath = path::JoinTemp(Str(portableDir), StrL("flashcard-stats.txt"));
    Str rcText = file::ReadFile(Str(portableRcPath));
    Str fcText = file::ReadFile(Str(portableFcPath));
    bool hasPortableSidecars = (rcText && len(rcText) > 0) || (fcText && len(fcText) > 0);

    if (!hasPortablePrimary && !hasPortableBooks && !hasPortableSidecars) {
        ProfSetLastPortableImportStatus(StrL("Portable import: no portable profile found to import."));
        return; // nothing to adopt
    }

    // ---- installed profile must be empty ----
    TempStr installedPath = ProfileDataPathTemp();
    Str installedJson = file::ReadFile(Str(installedPath));
    if (installedJson && ProfBlockInterior(installedJson)) {
        ProfSetLastPortableImportStatus(StrL("Portable import skipped: this profile already has data."));
        return; // installed primary already exists — don't clobber
    }
    bool installedHasBooks = false;
    {
        TempStr installedStudyDir = FlashcardStudyDir();
        TempStr pat = path::JoinTemp(Str(installedStudyDir), StrL("*.json"));
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                    continue;
                }
                installedHasBooks = true;
                break;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    if (installedHasBooks) {
        ProfSetLastPortableImportStatus(StrL("Portable import skipped: this profile already has data."));
        return; // installed already has legacy books — don't clobber
    }

    // ---- adopt from portable (target empty → set wholesale) ----
    int importedBooks = 0;
    int importedReadingDays = 0;
    int importedStudyDays = 0;

    if (hasPortablePrimary) {
        ProfParseBooks(portablePrimary, gProfile.books);
        ProfParseDaySection(portablePrimary, "readingStats", gProfile.readingDaily);
        ProfParseDaySection(portablePrimary, "fcStats", gProfile.studyDaily);
        gProfile.dirty = true;
    }
    ProfImportBooksFromDir(gProfile.books, portableStudyDir);
    if (rcText) {
        ProfImportSidecar(rcText, gProfile.readingDaily, false);
    }
    if (fcText) {
        ProfImportSidecar(fcText, gProfile.studyDaily, true);
    }

    importedBooks = (int)len(gProfile.books);
    importedReadingDays = (int)len(gProfile.readingDaily);
    importedStudyDays = (int)len(gProfile.studyDaily);

    if (gProfile.dirty) {
        ProfileDataSaveNow();
    }

    logf("[profile] portable import: %d book(s), %d reading day(s), %d study day(s)\n", importedBooks,
         importedReadingDays, importedStudyDays);
    ProfSetLastPortableImportStatus(fmt("Portable import: adopted %d book(s), %d reading day(s), %d study day(s).",
                                        importedBooks, importedReadingDays, importedStudyDays));
}

// Startup reconcile: adopt day keys from the legacy sidecars that are absent
// from the profile. Never overwrites existing rows — zero double-counting.
// Running twice admits 0/0/0 the second time (idempotent).
//
// Books are deliberately NOT imported here: ProfImportBooksFromDir appends
// without key dedup, so calling it again would double already-present books.
// Books merge on first contact via ProfileDataMergeStudyDoc instead.
static void ProfReconcileSidecars() {
    int addedBooks = 0;
    int addedReadingDays = 0;
    int addedStudyDays = 0;

    // reading sidecar: "YYYYMMDD <sec>"
    TempStr rcPath = ProfSidecarReadPathTemp(StrL("reading-stats.txt"));
    Str rcText = file::ReadFile(Str(rcPath));
    if (rcText) {
        StrVec lines;
        Split(&lines, rcText, StrL("\n"), true);
        char* machine = ProfMachineNameDup();
        Str machineStr = Str(machine);
        for (Str line : lines) {
            if (len(line) < 9) {
                continue;
            }
            char buf[64]{};
            int n = std::min(len(line), (int)(dimof(buf) - 1));
            memcpy(buf, line.s, (size_t)n);
            char* p1 = nullptr;
            long dateKeyL = strtol(buf, &p1, 10);
            long secL = 0;
            if (p1 != buf) {
                char* p2 = p1;
                secL = strtol(p2, &p2, 10);
            }
            if (dateKeyL > 19000101 && secL >= 0) {
                int dateKey = (int)dateKeyL;
                bool have = false;
                for (int i = 0; i < len(gProfile.readingDaily); i++) {
                    if (gProfile.readingDaily[i].dateKey == dateKey &&
                        str::EqI(Str(gProfile.readingDaily[i].machine), machineStr)) {
                        have = true;
                        break;
                    }
                }
                if (!have) {
                    ProfDayMachine e;
                    e.dateKey = dateKey;
                    e.sec = (int)secL;
                    e.cards = 0;
                    e.machine = str::Dup(machineStr).s;
                    gProfile.readingDaily.Append(e);
                    addedReadingDays++;
                    gProfile.dirty = true;
                }
            }
        }
        ::free(machine);
    }

    // study sidecar: "YYYYMMDD <sec> <cards>"
    TempStr fcPath = ProfSidecarReadPathTemp(StrL("flashcard-stats.txt"));
    Str fcText = file::ReadFile(Str(fcPath));
    if (fcText) {
        StrVec lines;
        Split(&lines, fcText, StrL("\n"), true);
        char* machine = ProfMachineNameDup();
        Str machineStr = Str(machine);
        for (Str line : lines) {
            if (len(line) < 9) {
                continue;
            }
            char buf[64]{};
            int n = std::min(len(line), (int)(dimof(buf) - 1));
            memcpy(buf, line.s, (size_t)n);
            char* p1 = nullptr;
            long dateKeyL = strtol(buf, &p1, 10);
            long secL = 0;
            long cardsL = 0;
            if (p1 != buf) {
                char* p2 = p1;
                secL = strtol(p2, &p2, 10);
                if (p2 != p1) {
                    char* p3 = p2;
                    cardsL = strtol(p3, &p3, 10);
                }
            }
            if (dateKeyL > 19000101 && secL >= 0) {
                int dateKey = (int)dateKeyL;
                bool have = false;
                for (int i = 0; i < len(gProfile.studyDaily); i++) {
                    if (gProfile.studyDaily[i].dateKey == dateKey &&
                        str::EqI(Str(gProfile.studyDaily[i].machine), machineStr)) {
                        have = true;
                        break;
                    }
                }
                if (!have) {
                    ProfDayMachine e;
                    e.dateKey = dateKey;
                    e.sec = (int)secL;
                    e.cards = (int)cardsL;
                    e.machine = str::Dup(machineStr).s;
                    gProfile.studyDaily.Append(e);
                    addedStudyDays++;
                    gProfile.dirty = true;
                }
            }
        }
        ::free(machine);
    }

    logf("[profile] reconcile: +%d book(s), +%d reading day(s), +%d study day(s)\n", addedBooks, addedReadingDays,
         addedStudyDays);
}

// Google Drive may drop conflicted copies next to the primary:
// tumatraPDF-data_1 (1).json, tumatraPDF-data_1 (2).json, ... (pattern:
// <base> (N).json). Merge them into the primary without ever overwriting:
// adopt only book keys and (dateKey, machine) day rows absent from primary.
// Conflicted copies are never deleted / renamed / moved. Idempotent (2nd run
// adopts 0).
static bool ProfDayPairPresent(Vec<ProfDayMachine>& v, int dateKey, Str machine) {
    for (int i = 0; i < len(v); i++) {
        if (v[i].dateKey == dateKey && str::EqI(Str(v[i].machine), machine)) {
            return true;
        }
    }
    return false;
}

static void ProfMergeConflictedCopies() {
    TempStr path = ProfileDataPathTemp();
    TempStr dir = path::GetDirTemp(Str(path));
    TempStr pattern = path::JoinTemp(Str(dir), StrL("tumatraPDF-data_*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pattern))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return;
    }
    int addedBooks = 0;
    int addedDayRows = 0;
    int copies = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            continue;
        }
        TempStr fileName = path::GetBaseNameTemp(ToUtf8Temp(WStr(fd.cFileName)));
        if (!fileName || str::Eq(fileName, kProfileDataFileName)) {
            continue; // primary itself
        }
        copies++;
        TempStr filePath = path::JoinTemp(Str(dir), ToUtf8Temp(WStr(fd.cFileName)));
        Str copyJson = file::ReadFile(Str(filePath));
        if (!copyJson || !ProfBlockInterior(copyJson)) {
            logf("[profile] conflicted-copy %s unparseable, skipped\n", Str(fileName));
            continue;
        }
        // books: adopt keys absent from primary (never overwrite existing rows)
        Str booksSec = ProfSectionInterior(copyJson, "books");
        if (booksSec) {
            ProfForEachMember(booksSec, [&](Str rawKey, Str valueTok, Str interior, bool isObj) {
                if (!isObj) {
                    return;
                }
                if (ProfFindBook(rawKey)) {
                    return;
                }
                ProfileBook b;
                b.streamKey = ProfUnescapeKeyDup(rawKey);
                // the Flashcard parsers mutate via TrimWSInPlace (memmove) — parse from a copy
                TempStr bookCopy = str::DupTemp(interior);
                b.docName = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docName"));
                b.docPath = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docPath"));
                FlashcardStudyParseJsonInto(bookCopy, b.study);
                gProfile.books.Append(b);
                addedBooks++;
                gProfile.dirty = true;
            });
        }
        // day rows: adopt (dateKey, machine) pairs absent from primary sections
        for (const char* secName : {"readingStats", "fcStats"}) {
            Vec<ProfDayMachine> tempDays;
            ProfParseDaySection(copyJson, secName, tempDays);
            Vec<ProfDayMachine>& target = (secName[0] == 'r') ? gProfile.readingDaily : gProfile.studyDaily;
            for (int i = 0; i < len(tempDays); i++) {
                ProfDayMachine& e = tempDays[i];
                if (!ProfDayPairPresent(target, e.dateKey, Str(e.machine))) {
                    target.Append(e);
                    e.machine = nullptr; // ownership transferred to primary
                    addedDayRows++;
                    gProfile.dirty = true;
                }
            }
            ProfFreeDays(tempDays);
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    logf("[profile] conflicted-copy merge: +%d book(s), +%d day row(s) from %d copy/copies\n", addedBooks, addedDayRows,
         copies);
}

// ---- F7: export / import ----

// Export primary + backup/ + stats/ + study/ subtrees to destDir. Create dest recursively.
// overwriteExisting=false (default): refuse when dest primary exists (logs reason).
// overwriteExisting=true: overwrite dest primary atomically (temp + MoveFileExW REPLACE_EXISTING).
// Returns true only when the primary was written. Logs counts (json / backup / stats / study).
bool ProfileDataExportToDir(const char* destDir, bool overwriteExisting) {
    if (!destDir || len(Str(destDir)) == 0) {
        return false;
    }
    TempStr primarySrc = ProfileDataPathTemp();
    if (!file::Exists(Str(primarySrc))) {
        logf("[profile] export: primary missing, nothing to export\n");
        return false;
    }
    if (!dir::CreateAll(Str(destDir))) {
        logf("[profile] export: failed to create dest dir '%s'\n", Str(destDir));
        return false;
    }
    TempStr destPrimary = path::JoinTemp(Str(destDir), kProfileDataFileName);
    if (file::Exists(Str(destPrimary))) {
        if (!overwriteExisting) {
            logf("[profile] export: dest primary already exists '%s', refusing (overwriteExisting=false)\n",
                 Str(destPrimary));
            return false;
        }
        // overwriteExisting=true: write to temp + atomic replace (mirroring ProfSaveInner)
        TempStr tmpPath = str::JoinTemp(Str(destPrimary), StrL(".tmp-export"));
        if (!file::Copy(Str(tmpPath), Str(primarySrc), false)) {
            logf("[profile] export: failed to copy primary to temp '%s'\n", Str(tmpPath));
            return false;
        }
        WCHAR* tmpW = CWStrTemp(ToWStrTemp(Str(tmpPath)));
        WCHAR* dstW = CWStrTemp(ToWStrTemp(Str(destPrimary)));
        BOOL ok = MoveFileExW(tmpW, dstW, MOVEFILE_REPLACE_EXISTING);
        if (!ok) {
            remove(destPrimary.s);
            ok = rename(tmpPath.s, destPrimary.s) == 0;
        }
        if (!ok) {
            logf("[profile] export: failed to replace dest primary '%s'\n", Str(destPrimary));
            return false;
        }
    } else {
        // dest primary doesn't exist: simple copy
        if (!file::Copy(Str(destPrimary), Str(primarySrc), false)) {
            logf("[profile] export: failed to copy primary to '%s'\n", Str(destPrimary));
            return false;
        }
    }
    // export backup/ subtree (OVERWRITE)
    int copiedJson = 1;
    int copiedBackup = 0;
    TempStr backupSrc = path::JoinTemp(ProfBackupDirTemp(), StrL("")); // backup/ dir
    if (file::Exists(Str(backupSrc))) {
        copiedBackup = ProfCopyDirTree(Str(backupSrc), path::JoinTemp(Str(destDir), StrL("backup")));
    }
    // export stats/ subtree (OVERWRITE)
    int copiedStats = 0;
    TempStr statsSrc = path::JoinTemp(path::GetDirTemp(Str(primarySrc)), StrL("stats"));
    if (file::Exists(Str(statsSrc))) {
        copiedStats = ProfCopyDirTree(Str(statsSrc), path::JoinTemp(Str(destDir), StrL("stats")));
    }
    // export study/ subtree (OVERWRITE)
    int copiedStudy = 0;
    TempStr studySrc = path::JoinTemp(path::GetDirTemp(Str(primarySrc)), StrL("study"));
    if (file::Exists(Str(studySrc))) {
        copiedStudy = ProfCopyDirTree(Str(studySrc), path::JoinTemp(Str(destDir), StrL("study")));
    }
    logf("[profile] export: %d json, %d backup, %d stats, %d study -> '%s'\n", copiedJson, copiedBackup, copiedStats,
         copiedStudy, Str(destDir));
    return true;
}

// Import profile JSON from srcJsonPath.
// replace=true: move current primary to <profileDir>\tumatraPDF-data_1.json.pre-import,
//               copy src → primary, reload profile.
// replace=false: merge newest-wins-adopt-absent (book keys + day-row pairs), dirty+save.
// src must parse (ProfBlockInterior). Old-format files without checksum are fine — pure parse adopt.
// Guard gForTesting outside (UI layer), not here.
bool ProfileDataImportFromJson(const char* srcJsonPath, bool replace) {
    if (!srcJsonPath || len(Str(srcJsonPath)) == 0) {
        return false;
    }
    Str srcJson = file::ReadFile(Str(srcJsonPath));
    if (!srcJson || !ProfBlockInterior(srcJson)) {
        logf("[profile] import: src unparseable '%s'\n", Str(srcJsonPath));
        return false;
    }

    // A5: validate source checksum before any modification (if present)
    TempStr storedChecksum = ProfReadChecksumTemp(srcJson);
    if (len(storedChecksum) > 0) {
        TempStr expectedChecksum = ProfComputeChecksumTemp(srcJson);
        if (!expectedChecksum || !str::Eq(Str(storedChecksum), Str(expectedChecksum))) {
            logf("[profile] import: src checksum mismatch — refusing import '%s'\n", Str(srcJsonPath));
            return false;
        }
    } else {
        logf("[profile] import: src checksum absent — skipping verify (old-format file)\n");
    }

    TempStr primaryDst = ProfileDataPathTemp();
    TempStr profileDir = path::GetDirTemp(Str(primaryDst));
    if (replace) {
        // A1: move current primary to .pre-import (OVERWRITE old .pre-import if exists)
        TempStr preImport = path::JoinTemp(Str(profileDir), StrL("tumatraPDF-data_1.json.pre-import"));
        if (file::Exists(Str(primaryDst))) {
            if (!file::Copy(Str(preImport), Str(primaryDst), false)) { // dontOverwrite=false -> overwrite
                logf("[profile] import: failed to pre-import backup '%s'\n", Str(preImport));
                return false;
            }
        }
        // A1: install imported file ATOMICALLY (temp + MoveFileExW REPLACE_EXISTING)
        TempStr tmpPath = str::JoinTemp(Str(primaryDst), StrL(".tmp-import"));
        if (!file::Copy(Str(tmpPath), Str(srcJsonPath), false)) {
            logf("[profile] import: failed to copy src to temp '%s'\n", Str(tmpPath));
            return false;
        }
        WCHAR* tmpW = CWStrTemp(ToWStrTemp(Str(tmpPath)));
        WCHAR* dstW = CWStrTemp(ToWStrTemp(Str(primaryDst)));
        BOOL ok = MoveFileExW(tmpW, dstW, MOVEFILE_REPLACE_EXISTING);
        if (!ok) {
            remove(primaryDst.s);
            ok = rename(tmpPath.s, primaryDst.s) == 0;
        }
        if (!ok) {
            logf("[profile] import: failed to replace primary '%s'\n", Str(primaryDst));
            return false;
        }
        // drop in-memory state, reload from primary
        gProfile.loaded = false;
        ProfFreeBooks(gProfile.books);
        ProfFreeDays(gProfile.readingDaily);
        ProfFreeDays(gProfile.studyDaily);
        ProfFreeDocs(gProfile.perDoc);
        ::free(gProfileThisMachine);
        gProfileThisMachine = nullptr;
        ProfileDataEnsureLoaded();
        logf("[profile] import: replaced primary from '%s', reloaded\n", Str(srcJsonPath));
        return true;
    }
    // merge: per-item merge with proper rules.
    // The profile format has NO per-item timestamp (books/day-rows carry none).
    // Books: merge PER STATE KEY using newest-wins by lastReviewedAt (same as live merge).
    // Day rows: cumulative totals per (dateKey, machine) -> keep MAX of sec and cards independently.
    int addedBooks = 0;
    int mergedBooks = 0;
    int addedDayRows = 0;
    int mergedDayRows = 0;
    // books: merge per study-state key using lastReviewedAt (same as ProfileDataMergeStudyDoc)
    Str booksSec = ProfSectionInterior(srcJson, "books");
    if (booksSec) {
        ProfForEachMember(booksSec, [&](Str rawKey, Str valueTok, Str interior, bool isObj) {
            if (!isObj) {
                return;
            }
            // the Flashcard parsers mutate via TrimWSInPlace (memmove) — parse
            // from a copy so the iterator's buffer stays intact
            TempStr bookCopy = str::DupTemp(interior);
            ProfileBook* b = ProfFindBook(rawKey);
            if (!b) {
                // absent -> adopt fully
                ProfileBook nb;
                nb.streamKey = ProfUnescapeKeyDup(rawKey);
                nb.docName = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docName"));
                nb.docPath = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docPath"));
                FlashcardStudyParseJsonInto(bookCopy, nb.study);
                gProfile.books.Append(nb);
                addedBooks++;
                gProfile.dirty = true;
                return;
            }
            // present: merge per state key (newest lastReviewedAt wins)
            // docName/docPath: prefer imported when non-empty
            char* importedDocName = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docName"));
            char* importedDocPath = FlashcardStudyParseJsonStringFieldDup(bookCopy, StrL("docPath"));
            if (importedDocName && *importedDocName) {
                ::free(b->docName);
                b->docName = importedDocName;
            } else {
                ::free(importedDocName);
            }
            if (importedDocPath && *importedDocPath) {
                ::free(b->docPath);
                b->docPath = importedDocPath;
            } else {
                ::free(importedDocPath);
            }
            // parse imported study states into a temporary doc
            FlashcardStudyDoc importedDoc;
            FlashcardStudyParseJsonInto(bookCopy, importedDoc);
            bool hasAnyTimestamps = false;
            for (int j = 0; j < len(importedDoc.states); j++) {
                if (importedDoc.states[j].state.lastReviewedAt > 0) {
                    hasAnyTimestamps = true;
                    break;
                }
            }
            if (!hasAnyTimestamps) {
                // imported book carries NO timestamps -> keep local states, adopt only missing ones
                for (int j = 0; j < len(importedDoc.states); j++) {
                    const FlashcardStudyDoc::StateEntry& se = importedDoc.states[j];
                    bool found = false;
                    for (int k = 0; k < len(b->study.states); k++) {
                        if (b->study.states[k].key == se.key) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        b->study.states.Append(se);
                        mergedBooks++;
                        gProfile.dirty = true;
                    }
                }
            } else {
                // merge per state key: newest lastReviewedAt wins (same as live merge)
                for (int j = 0; j < len(importedDoc.states); j++) {
                    const FlashcardStudyDoc::StateEntry& se = importedDoc.states[j];
                    bool merged = false;
                    for (int k = 0; k < len(b->study.states); k++) {
                        if (b->study.states[k].key != se.key) {
                            continue;
                        }
                        // newer review wins (equal timestamps -> incoming, keeps parity)
                        if (se.state.lastReviewedAt >= b->study.states[k].state.lastReviewedAt) {
                            b->study.states[k].state = se.state;
                            merged = true;
                            mergedBooks++;
                            gProfile.dirty = true;
                        }
                        break;
                    }
                    if (!merged) {
                        b->study.states.Append(se);
                        mergedBooks++;
                        gProfile.dirty = true;
                    }
                }
            }
            importedDoc.states.Clear(); // free temp states
        });
    }
    // day rows: readingStats + fcStats (cumulative totals -> MAX on sec and cards independently)
    for (const char* secName : {"readingStats", "fcStats"}) {
        Vec<ProfDayMachine> tempDays;
        ProfParseDaySection(srcJson, secName, tempDays);
        Vec<ProfDayMachine>& target = (secName[0] == 'r') ? gProfile.readingDaily : gProfile.studyDaily;
        for (int i = 0; i < len(tempDays); i++) {
            ProfDayMachine& e = tempDays[i];
            int foundIdx = -1;
            for (int j = 0; j < len(target); j++) {
                if (target[j].dateKey == e.dateKey && str::EqI(Str(target[j].machine), Str(e.machine))) {
                    foundIdx = j;
                    break;
                }
            }
            if (foundIdx < 0) {
                // absent -> adopt
                target.Append(e);
                e.machine = nullptr; // ownership transferred
                addedDayRows++;
                gProfile.dirty = true;
            } else {
                // present -> MAX on sec and cards independently (cumulative totals never decrease)
                bool changed = false;
                if (e.sec > target[foundIdx].sec) {
                    target[foundIdx].sec = e.sec;
                    changed = true;
                }
                if (e.cards > target[foundIdx].cards) {
                    target[foundIdx].cards = e.cards;
                    changed = true;
                }
                if (changed) {
                    mergedDayRows++;
                    gProfile.dirty = true;
                }
            }
        }
        ProfFreeDays(tempDays);
    }
    if (gProfile.dirty) {
        ProfileDataSaveNow();
    }
    logf(
        "[profile] import: merge from '%s': +%d book(s), ~%d merged book state(s), +%d day row(s), ~%d merged day "
        "row(s)\n",
        Str(srcJsonPath), addedBooks, mergedBooks, addedDayRows, mergedDayRows);
    return true;
}

static void ProfParseDaySection(Str json, const char* section, Vec<ProfDayMachine>& out) {
    Str sec = ProfSectionInterior(json, section);
    if (!sec) {
        return;
    }
    // one member per day: "YYYYMMDD": { machine rows }
    ProfForEachMember(sec, [&](Str rawKey, Str valueTok, Str dayInterior, bool isObj) {
        if (!isObj) {
            return;
        }
        char kbuf[24]{};
        int n = std::min(len(rawKey), (int)(dimof(kbuf) - 1));
        memcpy(kbuf, rawKey.s, (size_t)n);
        i64 dateKey = _strtoi64(kbuf, nullptr, 10);
        if (dateKey < 19000101) {
            return;
        }
        // day rows: "machine": number (reading) | {"sec","cards"} (study)
        // ProfNumField trims slices of its input (memmove) — parse each row
        // from a copy so the iterators' buffer stays intact (otherwise only
        // the FIRST day of a multi-day profile parsed)
        ProfForEachMember(dayInterior, [&](Str machKey, Str valTok, Str rowInterior, bool isRowObj) {
            ProfDayMachine e;
            e.dateKey = (int)dateKey;
            e.machine = ProfUnescapeKeyDup(machKey);
            TempStr rowCopy = str::DupTemp(rowInterior);
            if (isRowObj) {
                e.sec = (int)ProfNumField(rowCopy, "sec", 0);
                e.cards = (int)ProfNumField(rowCopy, "cards", 0);
            } else {
                char vbuf[32]{};
                int vn = std::min(len(valTok), (int)(dimof(vbuf) - 1));
                memcpy(vbuf, valTok.s, (size_t)vn);
                e.sec = (int)_strtoi64(vbuf, nullptr, 10);
            }
            out.Append(e);
        });
    });
}

// perDoc section: "\"<docPath>\": {\"readingSec\": n, \"fcStudySec\": n, \"fcCards\": n}"
static void ProfParseInfoSection(Str json, Vec<ProfDocEntry>& out) {
    Str sec = ProfSectionInterior(json, "perDoc");
    if (!sec) {
        return;
    }
    ProfForEachMember(sec, [&](Str rawKey, Str valueTok, Str interior, bool isObj) {
        if (!isObj) {
            return;
        }
        ProfDocEntry e;
        e.docPath = ProfUnescapeKeyDup(rawKey);
        // ProfNumField trims (memmove) — parse from a copy to keep the
        // iterator's buffer intact (multi-entry perDoc sections)
        TempStr entryCopy = str::DupTemp(interior);
        e.readingSec = (int)ProfNumField(entryCopy, "readingSec", 0);
        e.fcStudySec = (int)ProfNumField(entryCopy, "fcStudySec", 0);
        e.fcCards = (int)ProfNumField(entryCopy, "fcCards", 0);
        out.Append(e);
    });
}

// ---- F7: integrity checksum for tumatraPDF-data_1.json ----
// Canonical scheme (symmetric write/verify, fixed 2026-12-12):
//   The writer emits "checksum": "<32 x '0'>" (kProfChecksumPlaceholder),
//   hashes the file text AS WRITTEN (placeholder already in place), then
//   substitutes the real MD5 hex in place (same 32-char span). The verifier
//   replaces the stored hex with the SAME placeholder and hashes the result,
//   so both sides hash byte-identical text and the app can verify its own
//   files. (The old blanker ate a different span at write time vs verify time,
//   so no file the app wrote could ever verify.)
//   A checksum mismatch is a corruption SIGNAL, not a gate: a file whose
//   content parses is always loaded and the rejected bytes are preserved
//   aside — discarding a parseable profile here silently destroyed user data.

// 32-char placeholder written in place of the checksum before hashing.
// NOTE: StrL() only works on string LITERALS (sizeof-1); on the const char*
// variable it would produce len 7 — hence the separate literal macro.
#define kProfChecksumPlaceholderLit "00000000000000000000000000000000"
static const char* kProfChecksumPlaceholder = kProfChecksumPlaceholderLit;

// Locate the "checksum" string value. On success [valStart, valEnd) is the
// value content between the quotes (valEnd = index of the closing quote).
// NOTE: pure pointer scan — never TrimWSInPlace on a slice of json, because
// TrimWSInPlace memmoves the underlying buffer and would corrupt the very
// text we are about to hash (that asymmetry is what broke write vs verify).
static bool ProfLocateChecksumValue(Str json, int& valStart, int& valEnd) {
    TempStr quoted = ProfQuotedNameTemp("checksum");
    int idx = str::IndexOf(json, quoted);
    if (idx < 0) {
        return false;
    }
    const char* p = json.s + idx + len(quoted);
    const char* end = json.s + len(json);
    while (p < end && str::IsWs(*p)) {
        p++;
    }
    if (p >= end || *p != ':') {
        return false;
    }
    p++;
    while (p < end && str::IsWs(*p)) {
        p++;
    }
    if (p >= end || *p != '"') {
        return false;
    }
    p++; // skip the opening quote
    valStart = (int)(p - json.s);
    while (p < end && *p != '"') {
        p++;
    }
    if (p >= end) {
        return false;
    }
    valEnd = (int)(p - json.s); // closing quote
    return true;
}

// Extract the checksum value from JSON text. Empty Str when absent/malformed.
static TempStr ProfReadChecksumTemp(Str json) {
    int valStart = 0, valEnd = 0;
    if (!ProfLocateChecksumValue(json, valStart, valEnd)) {
        return Str();
    }
    int n = std::min(valEnd - valStart, 64);
    char buf[65]{};
    memcpy(buf, json.s + valStart, (size_t)n);
    // copy into the temp arena — returning Str(buf, n) would point at a stack
    // buffer that is dead by the time the caller reads it
    str::Builder sb(n);
    sb.Append(Str(buf, n));
    return sb.TakeStr();
}

// Copy of json with the checksum value content replaced by the 32-char
// placeholder (the quotes are kept). Used by BOTH sides of the verify so the
// hashed text is identical.
static TempStr ProfBlankChecksumTemp(Str json) {
    int valStart = 0, valEnd = 0;
    if (!ProfLocateChecksumValue(json, valStart, valEnd)) {
        return Str(json); // no checksum field -> nothing to blank
    }
    str::Builder sb(len(json));
    sb.Append(Str(json.s, valStart));                    // up to first value char
    sb.Append(StrL(kProfChecksumPlaceholderLit));        // canonical placeholder (32 chars)
    sb.Append(Str(json.s + valEnd, len(json) - valEnd)); // from closing quote on
    return sb.TakeStr();
}

// Compute MD5 checksum of json with the checksum value blanked to the placeholder.
static TempStr ProfComputeChecksumTemp(Str json) {
    TempStr blanked = ProfBlankChecksumTemp(json);
    if (!blanked) {
        return Str();
    }
    u8 digest[16];
    CalcMD5Digest(blanked, digest);
    return str::MemToHexTemp(Str((const char*)digest, dimofi(digest)));
}

// Replace the checksum value content with hex (in place, same span).
static TempStr ProfSubstChecksumTemp(Str json, Str hex) {
    int valStart = 0, valEnd = 0;
    if (!ProfLocateChecksumValue(json, valStart, valEnd)) {
        return Str(json);
    }
    str::Builder sb(len(json) + len(hex));
    sb.Append(Str(json.s, valStart));                    // up to first value char
    sb.Append(hex);                                      // the real digest
    sb.Append(Str(json.s + valEnd, len(json) - valEnd)); // from closing quote on
    return sb.TakeStr();
}

// Normalize the LEGACY malformed checksum field. Files written by the old
// writer have the shape "checksum":""<hex>" (empty value, hex bare between
// quotes, then a stray quote). That stray quote desynchronizes
// ProfBlockInterior's string scanner: it opens a bogus string that swallows
// the rest of the file, so the app could not parse its own profile and every
// save dropped the books/perDoc. Rewrite the region to the balanced
// "checksum": "<hex>" so every parser (and the checksum verify) sees
// well-formed text. Idempotent; balanced fields are returned unchanged.
static TempStr ProfNormalizeChecksumFieldTemp(Str json) {
    TempStr quoted = ProfQuotedNameTemp("checksum");
    int idx = str::IndexOf(json, quoted);
    if (idx < 0) {
        return Str(json);
    }
    const char* p = json.s + idx + len(quoted);
    const char* end = json.s + len(json);
    while (p < end && str::IsWs(*p)) {
        p++;
    }
    if (p >= end || *p != ':') {
        return Str(json);
    }
    p++;
    while (p < end && str::IsWs(*p)) {
        p++;
    }
    if (p >= end || *p != '"') {
        return Str(json);
    }
    const char* q1 = p; // opening quote of the value
    if (q1 + 1 >= end || q1[1] != '"') {
        return Str(json); // already a balanced non-empty value
    }
    // q1[1] is a second quote: either a balanced empty value ("") or the legacy
    // malformed shape (""<hex>"). Distinguish by what follows up to the next quote.
    const char* r = q1 + 2;
    while (r < end && *r != '"') {
        r++;
    }
    if (r >= end) {
        return Str(json);
    }
    int n = (int)(r - (q1 + 2));
    if (n != 32) {
        return Str(json); // balanced empty value ("" followed by , or \n etc.)
    }
    bool allHex = true;
    for (int i = 0; i < n; i++) {
        char c = q1[2 + i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            allHex = false;
            break;
        }
    }
    if (!allHex) {
        return Str(json);
    }
    // legacy malformed: drop the second quote so the 32 hex chars become the value
    str::Builder sb(len(json));
    sb.Append(Str(json.s, (int)((q1 + 1) - json.s))); // up to the second quote
    sb.Append(Str(q1 + 2, n));                        // the hex
    sb.Append(Str(r, (int)(end - r)));                // from the closing quote on
    return sb.TakeStr();
}

// count members of a JSON object section (books / readingStats / fcStats / perDoc)
static int ProfSectionMemberCount(Str json, const char* name) {
    Str sec = ProfSectionInterior(json, name);
    if (!sec) {
        return 0;
    }
    int n = 0;
    ProfForEachMember(sec, [&](Str, Str, Str, bool) { n++; });
    return n;
}

// "how much data does this profile carry" — used to pick the RICHEST load
// candidate and to guard saves against losing data (a stale read on a synced
// drive returns an older, poorer profile; it must never win or be written)
struct ProfRichness {
    i64 perDocTotal = 0; // sum of readingSec + fcStudySec + fcCards over perDoc
    int books = 0;
    int dayRows = 0;
};

static ProfRichness ProfRichnessOf(Str json) {
    ProfRichness r{};
    if (!json || !ProfBlockInterior(json)) {
        return r;
    }
    // the section parsers trim via TrimWSInPlace (memmove) — work on a copy
    TempStr copy = str::DupTemp(json);
    r.books = ProfSectionMemberCount(copy, "books");
    r.dayRows = ProfSectionMemberCount(copy, "readingStats") + ProfSectionMemberCount(copy, "fcStats");
    Str sec = ProfSectionInterior(copy, "perDoc");
    if (sec) {
        ProfForEachMember(sec, [&](Str, Str, Str interior, bool isObj) {
            if (!isObj) {
                return;
            }
            TempStr e = str::DupTemp(interior);
            r.perDocTotal +=
                ProfNumField(e, "readingSec", 0) + ProfNumField(e, "fcStudySec", 0) + ProfNumField(e, "fcCards", 0);
        });
    }
    return r;
}

// true when 'a' carries strictly more data than 'b'
static bool ProfRicherThan(const ProfRichness& a, const ProfRichness& b) {
    if (a.perDocTotal != b.perDocTotal) {
        return a.perDocTotal > b.perDocTotal;
    }
    return (a.books + a.dayRows) > (b.books + b.dayRows);
}

// Preserve a rejected (checksum-mismatched but parseable) profile aside as
// <profilePath>.corrupt-<yyyymmdd-hhmmss>.json so a later save or a backup
// fallback can never destroy the original bytes. Failures are logged only.
static void ProfPreserveRejectedProfile(Str json, TempStr profilePath) {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    TempStr aside = fmt("%s.corrupt-%04d%02d%02d-%02d%02d%02d.json", Str(profilePath), st.wYear, st.wMonth, st.wDay,
                        st.wHour, st.wMinute, st.wSecond);
    if (!file::WriteFile(Str(aside), json)) {
        logf("[profile] WARNING: failed to preserve rejected profile as '%s'\n", Str(aside));
    } else {
        logf("[profile] rejected profile preserved as '%s'\n", Str(aside));
    }
}

// ---- F4: profileDataDir setter — ensure dir exists + migrate on dir change ----

// recursively copy every file in srcDir into dstDir (dstDir is created).
// Never deletes anything in srcDir; files already in dstDir are OVERWRITTEN.
// Returns number of files copied.
static int ProfCopyDirTree(Str srcDir, TempStr dstDir) {
    dir::CreateAll(Str(dstDir));
    int copied = 0;
    TempStr pat = path::JoinTemp(srcDir, StrL("*.*"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
    if (h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    do {
        TempStr name = ToUtf8Temp(WStr(fd.cFileName));
        if (str::Eq(Str(name), StrL(".")) || str::Eq(Str(name), StrL(".."))) {
            continue;
        }
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            copied += ProfCopyDirTree(path::JoinTemp(srcDir, name), path::JoinTemp(Str(dstDir), name));
            continue;
        }
        TempStr srcFile = path::JoinTemp(srcDir, name);
        TempStr dstFile = path::JoinTemp(Str(dstDir), name);
        if (file::Copy(Str(dstFile), Str(srcFile), false)) { // dontOverwrite=false -> overwrite
            copied++;
        } else {
            logf("[profile] F4: failed to copy '%s' -> '%s'\n", Str(srcFile), Str(dstFile));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return copied;
}

// ensure the profile dir exists (mkdir + logf when created) and, when
// profileDataDir points at a folder other than the default app-data dir,
// migrate the existing profile (+ backup/ subtree + stats/ + study/) into it on first load.
// Only migrates when the new dir has no primary profile file
// (overwrite-vs-use-existing is an explicit deferred UX decision). Never
// deletes the source. Returns the (ensured) profile file path.
static TempStr ProfEnsureProfileDirAndMigrate() {
    TempStr newPath = ProfileDataPathTemp(); // <newDir>\tumatraPDF-data_1.json
    TempStr newDir = path::GetDirTemp(Str(newPath));
    TempStr oldDir = GetAppDataDirTemp(); // previous/default location
    if (!newDir || !oldDir || str::Eq(Str(newDir), Str(oldDir))) {
        // default app-data dir: nothing to migrate, just make sure it exists
        if (newDir && !dir::CreateAll(Str(newDir))) {
            logf("[profile] F4: could not create profile dir '%s'\n", Str(newDir));
        }
        ProfSetLastMigrationStatus(fmt("Nothing to migrate from %s (same directory)", Str(oldDir)));
        return newPath;
    }
    bool created = !file::Exists(Str(newDir));
    if (created && !dir::CreateAll(Str(newDir))) {
        logf("[profile] F4: could not create profile dir '%s'\n", Str(newDir));
        return newPath;
    }
    if (created) {
        logf("[profile] F4: created profile dir '%s'\n", Str(newDir));
    }
    // new dir already has a primary profile -> keep it, no migration
    TempStr primaryDst = path::JoinTemp(Str(newDir), kProfileDataFileName);
    if (file::Exists(Str(primaryDst))) {
        logf("[profile] F4: new dir already has primary profile, keeping it (no migrate)\n");
        ProfSetLastMigrationStatus(fmt("Kept existing profile in %s (your old data was not merged)", Str(newDir)));
        return newPath;
    }
    // old dir must hold data to migrate from
    TempStr primarySrc = path::JoinTemp(Str(oldDir), kProfileDataFileName);
    if (!file::Exists(Str(primarySrc))) {
        logf("[profile] F4: no primary profile in old dir '%s', nothing to migrate\n", Str(oldDir));
        ProfSetLastMigrationStatus(fmt("Nothing to migrate from %s", Str(oldDir)));
        return newPath;
    }
    // copy every tumatraPDF-data_*.json from oldDir to newDir (incl. conflicted copies) — OVERWRITE
    int copiedJson = 0;
    TempStr pat = path::JoinTemp(Str(oldDir), StrL("tumatraPDF-data_*.json"));
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW(CWStrTemp(ToWStrTemp(Str(pat))), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                continue;
            }
            TempStr name = ToUtf8Temp(WStr(fd.cFileName));
            TempStr srcFile = path::JoinTemp(Str(oldDir), name);
            TempStr dstFile = path::JoinTemp(Str(newDir), name);
            if (file::Copy(Str(dstFile), Str(srcFile), false)) { // dontOverwrite=false -> overwrite
                copiedJson++;
            } else {
                logf("[profile] F4: failed to copy '%s' -> '%s'\n", Str(srcFile), Str(dstFile));
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    // copy the backup/ subtree (slot dirs with tumatraPDF-data_1.json + stamps) — OVERWRITE
    int copiedBackup = 0;
    TempStr oldBackup = path::JoinTemp(Str(oldDir), StrL("backup"));
    if (file::Exists(Str(oldBackup))) {
        copiedBackup = ProfCopyDirTree(Str(oldBackup), path::JoinTemp(Str(newDir), StrL("backup")));
    }
    // copy the stats/ subtree (reading-stats.txt, flashcard-stats.txt, study-sessions.txt, study-sessions.seeded) —
    // OVERWRITE
    int copiedStats = 0;
    TempStr oldStats = path::JoinTemp(Str(oldDir), StrL("stats"));
    if (file::Exists(Str(oldStats))) {
        copiedStats = ProfCopyDirTree(Str(oldStats), path::JoinTemp(Str(newDir), StrL("stats")));
    }
    // copy the study/ subtree (per-book <md5>.json + its backup/) — OVERWRITE
    int copiedStudy = 0;
    TempStr oldStudy = path::JoinTemp(Str(oldDir), StrL("study"));
    if (file::Exists(Str(oldStudy))) {
        copiedStudy = ProfCopyDirTree(Str(oldStudy), path::JoinTemp(Str(newDir), StrL("study")));
    }
    logf("[profile] F4: migrated profile from '%s' to '%s' (%d json, %d backup, %d stats, %d study; source kept)\n",
         Str(oldDir), Str(newDir), copiedJson, copiedBackup, copiedStats, copiedStudy);
    // A6: record migration status for ProfileDataLastMigrationStatusTemp()
    ProfSetLastMigrationStatus(
        fmt("Migrated profile + backups + stats + study from %s to %s", Str(oldDir), Str(newDir)));
    return newPath;
}

// A6: return human-readable status of the LAST startup data migration (F4 + F5).
// Safe to call before/after load; never crashes.
// Returns a BORROWED Str view of the internally owned string;
// callers must NOT free it. F4 sentence first, then F5 sentence, separated by a space.
TempStr ProfileDataLastMigrationStatusTemp() {
    str::Builder sb;
    if (gLastMigrationStatus) {
        sb.Append(Str(gLastMigrationStatus));
    }
    if (gLastPortableImportStatus) {
        if (sb.len > 0) {
            sb.AppendChar(' ');
        }
        sb.Append(Str(gLastPortableImportStatus));
    }
    return sb.TakeStr();
}

static void ProfileDataEnsureLoaded() {
    if (gProfile.loaded) {
        return;
    }
    gProfile.loaded = true;
    gProfileThisMachine = ProfMachineNameDup();
    // F4: ensure the profile dir exists and, on a dir change, migrate the
    // existing profile (+ backup/) from the old location before reading the
    // primary file from the new location.
    TempStr path = ProfEnsureProfileDirAndMigrate();
    // F5: one-time Portable→Install import (after F4 migrate, before reading
    // primary / reconcile). Only runs when the installed profile is empty and
    // the portable exe-adjacent location has data worth adopting.
    ProfImportPortableInstall();
    // T1: one-time import of loose history sidecars into the .tmt container
    // (copy-only; loose files kept as read fallback). Runs at first profile
    // load; idempotent (no-op when the container already exists). Safe in
    // test runs: tests point the app at a temp app-data dir via -appdata.
    sidecar::SidecarMigrateLegacy();
    logf("[profile] loading %s\n", Str(path));
    // Round 4: consider BOTH copies of the profile — the container entry AND the
    // loose data-root file. A candidate that fails to parse or fails the checksum
    // is not usable; a stub (no day rows, no perDoc, <= 1 book) must never shadow
    // a valid profile. If exactly one candidate is usable, it wins (and is
    // re-persisted into the container); if both are usable, the newer wins (the
    // per-entry mtime rule) unless one is a stub.
    Vec<u8> profileBytes;
    Str json;
    TempStr containerPath = sidecar::SidecarContainerPathTemp();
    TempStr loosePath = Str(path);
    Str containerJson;
    if (file::Exists(Str(containerPath))) {
        // raw entry read (no P3 preemption) so the richness comparison sees the
        // container's OWN bytes as a candidate
        if (sidecar::SidecarReadRaw("profile/tumatraPDF-data_1.json", profileBytes) && profileBytes.els) {
            containerJson = Str(reinterpret_cast<const char*>(profileBytes.els), (int)profileBytes.len);
        }
    }
    Str looseJson = file::ReadFile(Str(loosePath));
    // F7-legacy: normalize the old malformed checksum field ("checksum":""<hex>")
    // to the balanced "checksum": "<hex>" BEFORE any parse and BEFORE the
    // checksum verify, so ProfBlockInterior and the verifier see the same
    // well-formed text.
    if (containerJson) {
        containerJson = ProfNormalizeChecksumFieldTemp(containerJson);
    }
    if (looseJson) {
        looseJson = ProfNormalizeChecksumFieldTemp(looseJson);
    }
    // TEST-ONLY hook (inert unless set): TUMATRAPDF_TEST_STALE_PROFILE=<path>
    // makes BOTH candidate reads return an older/poorer profile — simulates a
    // fully stale view of a cloud-synced folder. Used by probe V20 (the save
    // monotonicity guard must then abort the replace).
    {
        const char* sp = getenv("TUMATRAPDF_TEST_STALE_PROFILE");
        if (sp && *sp) {
            Str alt = file::ReadFile(Str(sp));
            if (alt) {
                alt = ProfNormalizeChecksumFieldTemp(alt);
                containerJson = alt;
                looseJson = alt;
                logf("[profile] TEST HOOK: stale read of the profile from '%s'\n", Str(sp));
            }
        }
    }
    auto candUsable = [&](Str j) {
        if (!j || !ProfBlockInterior(j)) {
            return false;
        }
        TempStr stored = ProfReadChecksumTemp(j);
        if (len(stored) > 0) {
            TempStr exp = ProfComputeChecksumTemp(j);
            if (!exp || !str::Eq(Str(stored), Str(exp))) {
                return false;
            }
        }
        return true;
    };
    auto candIsStub = [&](Str j) {
        if (!j || !ProfBlockInterior(j)) {
            return false;
        }
        // ProfSectionInterior trims via TrimWSInPlace which MEMMOVES the buffer,
        // so count on a copy to keep the candidate's bytes intact for the verify
        TempStr copy = str::DupTemp(j);
        return ProfSectionMemberCount(copy, "readingStats") == 0 && ProfSectionMemberCount(copy, "fcStats") == 0 &&
               ProfSectionMemberCount(copy, "perDoc") == 0 && ProfSectionMemberCount(copy, "books") <= 1;
    };
    bool readFromContainer = false;
    bool cParse = containerJson && ProfBlockInterior(containerJson);
    bool lParse = looseJson && ProfBlockInterior(looseJson);
    bool cOk = candUsable(containerJson); // parses + checksum verifies (or absent)
    bool lOk = candUsable(looseJson);
    bool cStub = cParse && candIsStub(containerJson);
    bool lStub = lParse && candIsStub(looseJson);
    if (cParse && lParse) {
        if (cStub != lStub) {
            // a stub must NEVER shadow a content-bearing copy, whatever the checksums say
            readFromContainer = cStub ? false : true;
            logf(
                "[profile] a stub profile copy was ignored in favor of the other copy (containerStub=%d "
                "looseStub=%d)\n",
                (int)cStub, (int)lStub);
        } else {
            // the RICHEST candidate wins (a fresher but poorer copy — e.g. a
            // stale read on a synced drive — must not win); equal data ->
            // checksum-verifying -> freshest (entry FILETIME vs loose mtime,
            // ties -> the container, the canonical store)
            ProfRichness rc = ProfRichnessOf(containerJson);
            ProfRichness rl = ProfRichnessOf(looseJson);
            if (ProfRicherThan(rc, rl)) {
                readFromContainer = true;
                logf("[profile] container entry is richer (perDoc %lld vs %lld) — using it\n",
                     (long long)rc.perDocTotal, (long long)rl.perDocTotal);
            } else if (ProfRicherThan(rl, rc)) {
                readFromContainer = false;
                logf("[profile] loose profile is richer (perDoc %lld vs %lld) — using it\n", (long long)rl.perDocTotal,
                     (long long)rc.perDocTotal);
            } else if (cOk != lOk) {
                // a checksum-failing candidate never wins over a verifying one
                readFromContainer = cOk;
            } else {
                readFromContainer = sidecar::SidecarProfileEntryWins();
            }
        }
    } else if (cParse) {
        readFromContainer = true;
    } else if (lParse) {
        readFromContainer = false;
        logf("[profile] container profile entry unparseable — using the loose profile\n");
    }
    if (readFromContainer && containerJson) {
        json = containerJson;
    }
    if (!json && looseJson) {
        json = looseJson;
        if (file::Exists(Str(containerPath))) {
            // Re-import into container (dirty-guard makes it a no-op if bytes match)
            sidecar::SidecarWrite("profile/tumatraPDF-data_1.json", reinterpret_cast<const u8*>(json.s), json.len);
        }
    }
    Str rawJson = json;
    bool primaryParsedOk = json && ProfBlockInterior(json);
    bool healNeeded = false; // set on a non-fatal checksum mismatch of a parsed profile
    // F7: integrity checksum verification (only when checksum token present).
    // Absent/empty checksum token (old-format files) => skip verify, log once.
    // A MISMATCH IS NON-FATAL: the content parsed OK, so it is kept — the
    // rejected bytes are preserved aside before anything can overwrite them.
    // (Previously a mismatch set primaryParsedOk=false, which threw away a
    // perfectly good profile and overwrote it with a stale backup slot.)
    if (primaryParsedOk) {
        TempStr storedChecksum = ProfReadChecksumTemp(json);
        if (len(storedChecksum) > 0) {
            TempStr expectedChecksum = ProfComputeChecksumTemp(json);
            if (!expectedChecksum || !str::Eq(Str(storedChecksum), Str(expectedChecksum))) {
                // NON-FATAL mismatch on a PARSEABLE profile: keep the content and
                // HEAL it — mark dirty so the next save re-persists it (loose +
                // container) with a FRESH checksum the verifier can reproduce.
                // NO .corrupt aside here: the profile was loaded and is usable
                // (an aside is written only when the file is genuinely unusable,
                // in the !primaryParsedOk branch below).
                logf(
                    "[profile] checksum mismatch — loading parsed content anyway, will re-save with a fresh checksum "
                    "(ts=%lld)\n",
                    (long long)ProfNumField(json, "lastWriteTs", 0));
                gProfile.dirty = true; // heal
                healNeeded = true;
                // container copy: if the entry came from the container and the
                // loose profile parses + verifies (or has no checksum), prefer it
                if (readFromContainer) {
                    Str looseCopy = file::ReadFile(Str(loosePath));
                    if (looseCopy) {
                        looseCopy = ProfNormalizeChecksumFieldTemp(looseCopy);
                    }
                    if (looseCopy && ProfBlockInterior(looseCopy)) {
                        TempStr looseStored = ProfReadChecksumTemp(looseCopy);
                        bool looseOk = len(looseStored) == 0;
                        if (!looseOk) {
                            TempStr looseExpected = ProfComputeChecksumTemp(looseCopy);
                            looseOk = looseExpected && str::Eq(Str(looseStored), Str(looseExpected));
                        }
                        if (looseOk) {
                            logf("[profile] container profile entry failed verify — using loose profile instead\n");
                            json = looseCopy;
                            sidecar::SidecarWrite("profile/tumatraPDF-data_1.json", reinterpret_cast<const u8*>(json.s),
                                                  json.len);
                        }
                    }
                }
            } else {
                logf("[profile] checksum OK (ts=%lld)\n", (long long)ProfNumField(json, "lastWriteTs", 0));
            }
        } else {
            logf("[profile] checksum absent — skipping verify (old-format file)\n");
        }
    }
    if (!primaryParsedOk) {
        // genuinely unusable (unparseable) primary: preserve the rejected bytes
        // aside before the backup-slot fallback can overwrite them
        if (rawJson) {
            ProfPreserveRejectedProfile(rawJson, loosePath);
        }
        // file missing or corrupt: try newest valid backup slot before legacy import
        bool recovered = false;
        for (int i = 0; i < kProfBackupSlots; i++) {
            TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", i));
            TempStr srcPath = path::JoinTemp(Str(slotDir), kProfileDataFileName);
            if (!file::Exists(Str(srcPath))) {
                continue;
            }
            Str slotJson = file::ReadFile(Str(srcPath));
            if (slotJson && ProfBlockInterior(slotJson)) {
                logf("[profile] main file corrupt — recovered from backup slot %d\n", i);
                json = slotJson;
                recovered = true;
                break;
            }
        }
        if (!recovered) {
            ProfImportLegacy();
            gProfile.dirty = true;
            ProfPullHistory();
            ProfSaveInner();
            ProfMaybeBackup();
            gProfile.dirty = false;
            ProfReconcileSidecars();
            ProfMergeConflictedCopies();
            return;
        }
    }
    // cloud-revert detection: newest backup slot strictly newer than the primary
    if (primaryParsedOk) {
        i64 primaryTs = ProfNumField(json, "lastWriteTs", 0);
        gProfile.lastWriteTs = primaryTs;
        i64 newestBackupTs = 0;
        for (int i = 0; i < kProfBackupSlots; i++) {
            i64 t = ProfSlotLastWriteTs(i);
            if (t > newestBackupTs) {
                newestBackupTs = t;
            }
        }
        if (newestBackupTs > primaryTs) {
            gCloudRevertPending = true;
            logf("[profile] cloud revert detected: primary ts=%lld older than backup ts=%lld\n", (long long)primaryTs,
                 (long long)newestBackupTs);
        }
    }
    ProfParseBooks(json, gProfile.books);
    ProfParseDaySection(json, "readingStats", gProfile.readingDaily);
    ProfParseDaySection(json, "fcStats", gProfile.studyDaily);
    ProfParseInfoSection(json, gProfile.perDoc);
    logf("[profile] loaded: %d book(s), %d reading day(s), %d study day(s)\n", len(gProfile.books),
         len(gProfile.readingDaily), len(gProfile.studyDaily));
    ProfReconcileSidecars();
    ProfMergeConflictedCopies();
    // remember how much data the loaded profile carried (save-guard baseline)
    gLoadedBooks = len(gProfile.books);
    gLoadedDayRows = len(gProfile.readingDaily) + len(gProfile.studyDaily);
    gLoadedPerDocTotal = 0;
    for (int i = 0; i < len(gProfile.perDoc); i++) {
        gLoadedPerDocTotal +=
            gProfile.perDoc[i].readingSec + gProfile.perDoc[i].fcStudySec + gProfile.perDoc[i].fcCards;
    }
    if (healNeeded && primaryParsedOk) {
        // HEAL immediately at load (not on some later save, which may never
        // come in portable mode): re-persist BOTH stores — the loose file AND
        // the container entry — with the SAME fresh balanced checksum, so the
        // next launch verifies (checksum OK) and the two stores never diverge.
        logf("[profile] healing: re-saving the profile with a fresh checksum to both stores\n");
        ProfileDataSaveNow(); // loose via ProfSaveInner + container via the P3 block
    }
}

// ---- merge / update books ----

static ProfileBook* ProfFindBook(Str keyHex) {
    if (!keyHex.s || len(keyHex) == 0) {
        return nullptr;
    }
    for (int i = 0; i < len(gProfile.books); i++) {
        if (str::EqI(Str(gProfile.books[i].streamKey), keyHex)) {
            return &gProfile.books[i];
        }
    }
    return nullptr;
}

// deep copy: never bit-copy the caller's Vec (it may keep appending in place)
static void ProfCopyStates(const FlashcardStudyDoc& src, FlashcardStudyDoc& dst) {
    dst.version = src.version;
    dst.states.Clear();
    for (int i = 0; i < len(src.states); i++) {
        dst.states.Append(src.states[i]);
    }
}

static void ProfSetBookIdentity(ProfileBook& b, const char* pdfPath) {
    ::free(b.docName);
    b.docName = str::Dup(path::GetBaseNameTemp(Str(pdfPath))).s;
    if (!*b.docName) {
        ::free(b.docName);
        b.docName = nullptr;
    }
    ::free(b.docPath);
    b.docPath = str::Dup(pdfPath).s;
}

static void ProfReplaceBookByKey(const char* pdfPath, const FlashcardStudyDoc& doc, TempStr keyT) {
    ProfileBook* b = ProfFindBook(keyT);
    if (!b) {
        ProfileBook nb;
        nb.streamKey = str::Dup(Str(keyT)).s;
        gProfile.books.Append(nb);
        b = &gProfile.books[len(gProfile.books) - 1];
    }
    ProfSetBookIdentity(*b, pdfPath);
    ProfCopyStates(doc, b->study);
    gProfile.dirty = true;
}

// the caller just SAVED this book's study states into the legacy storage; the
// profile row is a full replace (this doc is the fresh source of those states)
void ProfileDataUpdateStudyDoc(const char* pdfPath, const FlashcardStudyDoc& doc) {
    if (!pdfPath) {
        return;
    }
    ProfileDataEnsureLoaded();
    ProfReplaceBookByKey(pdfPath, doc, ProfBookKeyTemp(pdfPath));
    gProfile.dirty = true;
    ProfileDataSaveNow();
}

// the caller loaded a book from the legacy storage; newest-wins merge per
// state key so two machines' histories converge instead of clobbering each other
void ProfileDataMergeStudyDoc(const char* pdfPath, const FlashcardStudyDoc& doc) {
    if (!pdfPath) {
        return;
    }
    ProfileDataEnsureLoaded();
    TempStr keyT = ProfBookKeyTemp(pdfPath);
    ProfileBook* b = ProfFindBook(keyT);
    if (!b) {
        // first contact with this book: adopt fully (replace path)
        ProfReplaceBookByKey(pdfPath, doc, keyT);
        ProfileDataSaveNow();
        return;
    }
    for (int j = 0; j < len(doc.states); j++) {
        const FlashcardStudyDoc::StateEntry& se = doc.states[j];
        bool merged = false;
        for (int k = 0; k < len(b->study.states); k++) {
            if (b->study.states[k].key != se.key) {
                continue;
            }
            // newer review wins (equal timestamps → incoming, keeps parity)
            if (se.state.lastReviewedAt >= b->study.states[k].state.lastReviewedAt) {
                b->study.states[k].state = se.state;
                merged = true;
            }
            break;
        }
        if (!merged) {
            b->study.states.Append(se);
        }
    }
    ProfSetBookIdentity(*b, pdfPath);
    gProfile.dirty = true;
    ProfileDataSaveNow();
}

// Profile study states (b->study.states) are stored in INSERTION ORDER (not sorted).
// They are only ever iterated / merged / copied; NEVER binary-searched.
// The per-book FlashcardStudyDoc returned by ProfileDataGetStudyDoc is sorted by
// FlashcardStudyLoad before use. Do NOT "fix" the profile side to be sorted —
// the invariant is enforced at the consumer (FlashcardStudyLoad / parse), not here.

// hand the profile study states back to the book loader (legacy file absent)
bool ProfileDataGetStudyDoc(const char* pdfPath, FlashcardStudyDoc& out) {
    ProfileDataEnsureLoaded();
    if (!pdfPath) {
        return false;
    }
    TempStr keyT = ProfBookKeyTemp(pdfPath);
    ProfileBook* b = ProfFindBook(keyT);
    if (!b) {
        return false;
    }
    ProfCopyStates(b->study, out);
    return len(out.states) > 0;
}

void ProfileDataClearStudyDocs() {
    ProfileDataEnsureLoaded();
    ProfFreeBooks(gProfile.books);
    logf("[profile] cleared all book study states\n");
    gProfile.dirty = true;
    ProfileDataSaveNow();
}

// rebuild the books from the legacy dir (adopt/resync/recover path): REPLACE,
// not merge — the disk snapshot is a known point-in-time
void ProfileDataReimportStudyFiles() {
    ProfileDataEnsureLoaded();
    ProfFreeBooks(gProfile.books);
    ProfImportBooksFromDir(gProfile.books, FlashcardStudyDir());
    logf("[profile] reimported %d book(s) from legacy dir\n", len(gProfile.books));
    gProfile.dirty = true;
    ProfileDataSaveNow();
}

// ---- day rows ----

static bool ProfRowIsOtherMachine(const ProfDayMachine& e) {
    return !ProfIsThisMachine(Str(e.machine));
}

static int ProfSumDay(Vec<ProfDayMachine>& v, int dateKey, bool cards) {
    int sum = 0;
    for (int i = 0; i < len(v); i++) {
        const ProfDayMachine& e = v[i];
        if (e.dateKey == dateKey && ProfRowIsOtherMachine(e)) {
            sum += cards ? e.cards : e.sec;
        }
    }
    return sum;
}

static int ProfSumAll(Vec<ProfDayMachine>& v, bool cards) {
    int sum = 0;
    for (int i = 0; i < len(v); i++) {
        if (ProfRowIsOtherMachine(v[i])) {
            sum += cards ? v[i].cards : v[i].sec;
        }
    }
    return sum;
}

// replaces THIS machine's row wholesale: the caller passes the live module
// total for that day, not a delta
static void ProfUpsertDay(Vec<ProfDayMachine>& v, int dateKey, int sec, int cards) {
    if (sec < 0) {
        sec = 0;
    }
    if (cards < 0) {
        cards = 0;
    }
    for (int i = 0; i < len(v); i++) {
        ProfDayMachine& e = v[i];
        if (e.dateKey == dateKey && ProfIsThisMachine(Str(e.machine))) {
            e.sec = sec;
            e.cards = cards;
            gProfile.dirty = true;
            return;
        }
    }
    ProfDayMachine e;
    e.dateKey = dateKey;
    e.sec = sec;
    e.cards = cards;
    e.machine = str::Dup(Str(gProfileThisMachine)).s;
    v.Append(e);
    gProfile.dirty = true;
}

void ProfileDataUpsertReadingDay(int dateKey, int sec) {
    ProfileDataEnsureLoaded();
    ProfUpsertDay(gProfile.readingDaily, dateKey, sec, 0);
}

void ProfileDataUpsertStudyDay(int dateKey, int sec, int cards) {
    ProfileDataEnsureLoaded();
    ProfUpsertDay(gProfile.studyDaily, dateKey, sec, cards);
}

// merged = live local module + profile rows of ALL machines (this machine's
// profile row is combined with MAX, never sum; other machines' rows are summed).
// Helper: own-machine profile row value for a given dateKey
static int ProfOwnMachineDaySec(const Vec<ProfDayMachine>& v, int dateKey) {
    for (int i = 0; i < len(v); i++) {
        if (v[i].dateKey == dateKey && ProfIsThisMachine(Str(v[i].machine))) {
            return v[i].sec;
        }
    }
    return 0;
}

static int ProfOwnMachineDayCards(const Vec<ProfDayMachine>& v, int dateKey) {
    for (int i = 0; i < len(v); i++) {
        if (v[i].dateKey == dateKey && ProfIsThisMachine(Str(v[i].machine))) {
            return v[i].cards;
        }
    }
    return 0;
}

// merged = live local module + profile rows of ALL machines (this machine's
// profile row is combined with MAX, never sum; other machines' rows are summed).
int ProfileDataReadingDaySec(int dateKey) {
    ProfileDataEnsureLoaded();
    int live = ReadingStatsGetDaySec(dateKey);
    int ownProfile = ProfOwnMachineDaySec(gProfile.readingDaily, dateKey);
    int otherProfile = ProfSumDay(gProfile.readingDaily, dateKey, false);
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

int ProfileDataReadingTotalSec() {
    ProfileDataEnsureLoaded();
    int live = ReadingStatsGetTotalSec();
    int ownProfile = 0;
    for (int i = 0; i < len(gProfile.readingDaily); i++) {
        if (ProfIsThisMachine(Str(gProfile.readingDaily[i].machine))) {
            ownProfile += gProfile.readingDaily[i].sec;
        }
    }
    int otherProfile = ProfSumAll(gProfile.readingDaily, false);
    // For total: sum of MAX(live day, ownProfile day) + other machines' days
    // Since we don't have per-day breakdown of live total, approximate with MAX(live, ownProfile) + other
    // But the precise way: live total is sum of live days; ownProfile total is sum of own profile days.
    // We want sum over days of MAX(liveDay, ownProfileDay) + otherDays.
    // Without per-day live breakdown, use MAX(live, ownProfile) + other as a safe lower bound.
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

int ProfileDataStudyDaySec(int dateKey) {
    ProfileDataEnsureLoaded();
    int live = FlashcardStatsGetDaySec(dateKey);
    int ownProfile = ProfOwnMachineDaySec(gProfile.studyDaily, dateKey);
    int otherProfile = ProfSumDay(gProfile.studyDaily, dateKey, false);
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

int ProfileDataStudyDayCards(int dateKey) {
    ProfileDataEnsureLoaded();
    int live = FlashcardStatsGetDayCards(dateKey);
    int ownProfile = ProfOwnMachineDayCards(gProfile.studyDaily, dateKey);
    int otherProfile = ProfSumDay(gProfile.studyDaily, dateKey, true);
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

int ProfileDataStudyTotalSec() {
    ProfileDataEnsureLoaded();
    int live = FlashcardStatsGetTotalSec();
    int ownProfile = 0;
    for (int i = 0; i < len(gProfile.studyDaily); i++) {
        if (ProfIsThisMachine(Str(gProfile.studyDaily[i].machine))) {
            ownProfile += gProfile.studyDaily[i].sec;
        }
    }
    int otherProfile = ProfSumAll(gProfile.studyDaily, false);
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

int ProfileDataStudyTotalCards() {
    ProfileDataEnsureLoaded();
    int live = FlashcardStatsGetTotalCards();
    int ownProfile = 0;
    for (int i = 0; i < len(gProfile.studyDaily); i++) {
        if (ProfIsThisMachine(Str(gProfile.studyDaily[i].machine))) {
            ownProfile += gProfile.studyDaily[i].cards;
        }
    }
    int otherProfile = ProfSumAll(gProfile.studyDaily, true);
    return (live > ownProfile ? live : ownProfile) + otherProfile;
}

// ---- save (atomic; mirrors FlashcardStudySave) ----

static void ProfWriteDaySection(FILE* f, const char* name, Vec<ProfDayMachine>& v) {
    fprintf(f, ",\n  \"%s\": {\n", name);
    bool firstDay = true;
    for (int i = 0; i < len(v); i++) {
        ProfDayMachine& e = v[i];
        if (!firstDay) {
            fprintf(f, ",\n");
        }
        firstDay = false;
        fprintf(f, "    \"%d\": {", e.dateKey);
        if (e.cards > 0) {
            fprintf(f, "\"%s\": {\"sec\": %d, \"cards\": %d}}", e.machine, e.sec, e.cards);
        } else {
            fprintf(f, "\"%s\": %d}", e.machine, e.sec);
        }
    }
    fprintf(f, "\n  }");
}

static void ProfEnsureFreshDocRow(const char* docPath, int readingSec, int fcStudySec, int fcCards) {
    if (!docPath || !*docPath) {
        return;
    }
    for (int i = 0; i < len(gProfile.perDoc); i++) {
        ProfDocEntry& e = gProfile.perDoc[i];
        if (str::EqI(Str(e.docPath), docPath)) {
            // take the CURRENT FileState numbers, not the max (a reset when a
            // file was removed must propagate)
            e.readingSec = readingSec;
            e.fcStudySec = fcStudySec;
            e.fcCards = fcCards;
            return;
        }
    }
    ProfDocEntry e;
    e.docPath = str::Dup(Str(docPath)).s;
    e.readingSec = readingSec;
    e.fcStudySec = fcStudySec;
    e.fcCards = fcCards;
    gProfile.perDoc.Append(e);
}

// YYYYMMDD for "today" in local time (bucket key; matches the stats sidecars)
static int ProfTodayDateKey() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return (int)st.wYear * 10000 + (int)st.wMonth * 100 + (int)st.wDay;
}

// increment one per-document counter row in gProfile.perDoc, keyed by docPath
// (full path, same key the perDoc snapshot uses). Each field clamped to >= 0.
static void ProfIncDocEntry(const char* docPath, int readingDelta, int fcStudyDelta, int fcCardsDelta) {
    if (!docPath || !*docPath) {
        return;
    }
    for (int i = 0; i < len(gProfile.perDoc); i++) {
        ProfDocEntry& e = gProfile.perDoc[i];
        if (str::EqI(Str(e.docPath), docPath)) {
            e.readingSec += readingDelta;
            e.fcStudySec += fcStudyDelta;
            e.fcCards += fcCardsDelta;
            if (e.readingSec < 0) {
                e.readingSec = 0;
            }
            if (e.fcStudySec < 0) {
                e.fcStudySec = 0;
            }
            if (e.fcCards < 0) {
                e.fcCards = 0;
            }
            gProfile.dirty = true;
            return;
        }
    }
    ProfDocEntry e;
    e.docPath = str::Dup(Str(docPath)).s;
    e.readingSec = readingDelta;
    e.fcStudySec = fcStudyDelta;
    e.fcCards = fcCardsDelta;
    gProfile.perDoc.Append(e);
    gProfile.dirty = true;
}

// current own-machine day value from a profile day section (dateKey + machine keyed)
static int ProfDayRead(const Vec<ProfDayMachine>& v, int dateKey, bool cards) {
    for (int i = 0; i < len(v); i++) {
        if (v[i].dateKey == dateKey && str::EqI(Str(v[i].machine), gProfileThisMachine)) {
            return cards ? v[i].cards : v[i].sec;
        }
    }
    return 0;
}

// incremental live ticks: per-document counters + today's own-machine day row.
// mark dirty only; save cadence is the existing flush / shutdown (not per tick).
void ProfileDataAddReadingSec(const char* pdfPath, int sec) {
    if (!pdfPath || !*pdfPath || sec <= 0) {
        return;
    }
    if (sec > 24 * 3600) {
        sec = 24 * 3600;
    }
    ProfileDataEnsureLoaded();
    ProfIncDocEntry(pdfPath, sec, 0, 0);
    int today = ProfTodayDateKey();
    ProfileDataUpsertReadingDay(today, ProfDayRead(gProfile.readingDaily, today, false) + sec);
}

void ProfileDataAddFlashcardSec(const char* pdfPath, int sec) {
    if (!pdfPath || !*pdfPath || sec <= 0) {
        return;
    }
    if (sec > 24 * 3600) {
        sec = 24 * 3600;
    }
    ProfileDataEnsureLoaded();
    ProfIncDocEntry(pdfPath, 0, sec, 0);
    int today = ProfTodayDateKey();
    ProfileDataUpsertStudyDay(today, ProfDayRead(gProfile.studyDaily, today, false) + sec,
                              ProfDayRead(gProfile.studyDaily, today, true));
}

void ProfileDataAddFlashcardCard(const char* pdfPath) {
    if (!pdfPath || !*pdfPath) {
        return;
    }
    ProfileDataEnsureLoaded();
    ProfIncDocEntry(pdfPath, 0, 0, 1);
    int today = ProfTodayDateKey();
    ProfileDataUpsertStudyDay(today, ProfDayRead(gProfile.studyDaily, today, false),
                              ProfDayRead(gProfile.studyDaily, today, true) + 1);
}

// list profile books for the Config flashcard list: docName/docPath from the
// profile, totalCards/dueCount/lastReviewedAt from the in-memory states,
// syncStatus from PDF presence on disk. Owned strings are freed by the caller
// (ConfigFreeDocs), same contract as json-derived rows.
int ProfileDataListBooks(Vec<FlashcardStudyDocInfo>& out) {
    ProfileDataEnsureLoaded();
    i64 now = (i64)time(nullptr) * 1000;
    for (int i = 0; i < len(gProfile.books); i++) {
        ProfileBook& b = gProfile.books[i];
        FlashcardStudyDocInfo info{};
        info.fileName = nullptr; // profile-only rows have no json file name
        info.docName = b.docName ? str::Dup(Str(b.docName)).s : nullptr;
        info.docPath = b.docPath ? str::Dup(Str(b.docPath)).s : nullptr;
        Vec<FlashcardStudyDoc::StateEntry>& states = b.study.states;
        info.totalCards = len(states);
        for (int j = 0; j < len(states); j++) {
            const FlashcardStudyState& st = states[j].state;
            if (st.rating != 0 && st.nextReviewAt <= now) {
                info.dueCount++;
            }
            if (st.lastReviewedAt > info.lastReviewedAt) {
                info.lastReviewedAt = st.lastReviewedAt;
            }
        }
        if (!info.docName) {
            info.docName = str::Dup(StrL("")).s;
        }
        if (info.docPath && len(info.docPath) > 0) {
            info.syncStatus = file::Exists(Str(info.docPath)) ? 1 : 2;
        }
        out.Append(info);
    }
    return len(out);
}

// remove one book row (and its perDoc section) keyed by full pdfPath; dirty +
// save via the normal cadence (not per call). false when the book is absent.
bool ProfileDataDeleteBook(const char* pdfPath) {
    if (!pdfPath || !*pdfPath) {
        return false;
    }
    ProfileDataEnsureLoaded();
    bool found = false;
    for (int i = 0; i < len(gProfile.books); i++) {
        if (gProfile.books[i].docPath && str::EqI(Str(gProfile.books[i].docPath), Str(pdfPath))) {
            ProfFreeBook(gProfile.books[i]);
            gProfile.books.RemoveAt(i);
            found = true;
            break;
        }
    }
    for (int i = 0; i < len(gProfile.perDoc); i++) {
        if (gProfile.perDoc[i].docPath && str::EqI(Str(gProfile.perDoc[i].docPath), Str(pdfPath))) {
            ::free(gProfile.perDoc[i].docPath);
            gProfile.perDoc.RemoveAt(i);
            break;
        }
    }
    if (found) {
        gProfile.dirty = true;
        ProfileDataSaveNow();
        logf("[profile] deleted book '%s'\n", Str(pdfPath));
    }
    return found;
}

// pull the per-document counters from gFileHistory (settings FileState stores)
static void ProfPullHistory() {
    for (int i = 0; i < gFileHistory.states->len; i++) {
        FileState* fs = gFileHistory.Get(i);
        if (!fs || !fs->filePath.s) {
            continue;
        }
        ProfEnsureFreshDocRow(fs->filePath.s, fs->readingTimeSec, fs->flashcardStudyTimeSec, fs->flashcardCardsDone);
    }
}

// Merge on-disk profile day rows (readingStats + fcStats) into in-memory
// gProfile.readingDaily / studyDaily taking MAX per (dateKey, machine).
// Called before each save so a stale snapshot cannot erase another instance's day rows.
// If the file cannot be read/parsed, skips the merge (does not fail the save).
static void ProfMergeOnDiskDayRows() {
    TempStr path = ProfileDataPathTemp();
    if (!file::Exists(Str(path))) {
        return;
    }
    Str json = file::ReadFile(Str(path));
    if (json) {
        json = ProfNormalizeChecksumFieldTemp(json); // legacy checksum shape must parse too
    }
    if (!json || !ProfBlockInterior(json)) {
        return;
    }
    // readingStats
    Vec<ProfDayMachine> tempReading;
    ProfParseDaySection(json, "readingStats", tempReading);
    for (int i = 0; i < len(tempReading); i++) {
        ProfDayMachine& e = tempReading[i];
        int foundIdx = -1;
        for (int j = 0; j < len(gProfile.readingDaily); j++) {
            if (gProfile.readingDaily[j].dateKey == e.dateKey &&
                str::EqI(Str(gProfile.readingDaily[j].machine), Str(e.machine))) {
                foundIdx = j;
                break;
            }
        }
        if (foundIdx < 0) {
            gProfile.readingDaily.Append(e);
            e.machine = nullptr; // ownership transferred
            gProfile.dirty = true;
        } else {
            if (e.sec > gProfile.readingDaily[foundIdx].sec) {
                gProfile.readingDaily[foundIdx].sec = e.sec;
                gProfile.dirty = true;
            }
        }
    }
    ProfFreeDays(tempReading);

    // fcStats
    Vec<ProfDayMachine> tempStudy;
    ProfParseDaySection(json, "fcStats", tempStudy);
    for (int i = 0; i < len(tempStudy); i++) {
        ProfDayMachine& e = tempStudy[i];
        int foundIdx = -1;
        for (int j = 0; j < len(gProfile.studyDaily); j++) {
            if (gProfile.studyDaily[j].dateKey == e.dateKey &&
                str::EqI(Str(gProfile.studyDaily[j].machine), Str(e.machine))) {
                foundIdx = j;
                break;
            }
        }
        if (foundIdx < 0) {
            gProfile.studyDaily.Append(e);
            e.machine = nullptr; // ownership transferred
            gProfile.dirty = true;
        } else {
            if (e.sec > gProfile.studyDaily[foundIdx].sec) {
                gProfile.studyDaily[foundIdx].sec = e.sec;
                gProfile.dirty = true;
            }
            if (e.cards > gProfile.studyDaily[foundIdx].cards) {
                gProfile.studyDaily[foundIdx].cards = e.cards;
                gProfile.dirty = true;
            }
        }
    }
    ProfFreeDays(tempStudy);
}

// Returns true on success, false on failure (logs details).
// On failure, caller must NOT clear gProfile.dirty so the next save retries.
static bool ProfSaveInner() {
    TempStr path = ProfileDataPathTemp();
    TempStr dir = path::GetDirTemp(Str(path));
    if (dir) {
        dir::CreateAll(Str(dir));
    }

    // merge on-disk day rows (MAX per dateKey+machine) so a stale snapshot
    // cannot erase another instance's day rows
    ProfMergeOnDiskDayRows();

    // Round 8 monotonicity guard: never write a profile with LESS data than the
    // on-disk file or the loaded profile. A stale read on a cloud-synced folder
    // returns an older, poorer profile — saving it would silently drop the
    // per-book reading breakdown (live: perDoc 61255 -> 36510 on the real G:\\).
    {
        ProfRichness nw;
        nw.books = len(gProfile.books);
        nw.dayRows = len(gProfile.readingDaily) + len(gProfile.studyDaily);
        for (int i = 0; i < len(gProfile.perDoc); i++) {
            nw.perDocTotal +=
                gProfile.perDoc[i].readingSec + gProfile.perDoc[i].fcStudySec + gProfile.perDoc[i].fcCards;
        }
        ProfRichness diskR{};
        Str diskJson = file::ReadFile(Str(path));
        if (diskJson) {
            diskJson = ProfNormalizeChecksumFieldTemp(diskJson);
            diskR = ProfRichnessOf(diskJson);
        }
        ProfRichness loadedR;
        loadedR.perDocTotal = gLoadedPerDocTotal;
        loadedR.books = gLoadedBooks;
        loadedR.dayRows = gLoadedDayRows;
        const ProfRichness& base = ProfRicherThan(diskR, loadedR) ? diskR : loadedR;
        if ((base.perDocTotal > 0 || base.books > 0 || base.dayRows > 0) && ProfRicherThan(base, nw)) {
            logf(
                "[profile] save ABORTED: the profile would lose data (perDoc %lld->%lld, books %d->%d, dayRows "
                "%d->%d) — keeping the file on disk\n",
                (long long)base.perDocTotal, (long long)nw.perDocTotal, base.books, nw.books, base.dayRows, nw.dayRows);
            return false; // dirty stays set; a later save with a good read can retry
        }
    }

    TempStr tmpPath = str::JoinTemp(Str(path), StrL(".tmp"));
    // Build the body in the OS temp dir (OUTSIDE any cloud-synced folder): a
    // synced folder (Google Drive) can serve a SHORT read-back of a file that
    // was just written there, and deriving the expected bytes from such a
    // read-back destroyed the profile (live bug). The local temp read-back is
    // complete; its length is cross-checked against the on-disk file size.
    WCHAR osTmpDir[MAX_PATH]{};
    GetTempPathW(MAX_PATH, osTmpDir);
    WCHAR bodyTmpW[MAX_PATH]{};
    GetTempFileNameW(osTmpDir, L"prof", 0, bodyTmpW);
    TempStr bodyTmp = ToUtf8Temp(WStr(bodyTmpW));
    FILE* f = _wfopen(CWStrTemp(ToWStrTemp(Str(bodyTmp))), L"wb");
    if (!f) {
        logf("[profile] save ERROR: failed to open '%s'\n", Str(bodyTmp));
        return false;
    }

    fprintf(f, "{\n");
    fprintf(f, "  \"version\": %d,\n", kProfileDataVersion);
    fprintf(f, "  \"lastWriteTs\": %lld,\n", (long long)time(nullptr));
    fprintf(f, "  \"machine\": ");
    FlashcardStudyWriteJsonStringLit(f, gProfileThisMachine ? Str(gProfileThisMachine) : StrL("?"));
    fprintf(f, ",\n  \"checksum\": \"%s\"\n", kProfChecksumPlaceholder);

    // books (keeps the legacy "states" shape so the shared parser applies)
    fprintf(f, ",\n  \"books\": {");
    for (int i = 0; i < len(gProfile.books); i++) {
        ProfileBook& b = gProfile.books[i];
        if (i > 0) {
            fprintf(f, ",\n");
        }
        fprintf(f, "\n    \"%s\": {\n      \"docName\": ", b.streamKey);
        FlashcardStudyWriteJsonStringLit(f, b.docName ? Str(b.docName) : StrL(""));
        fprintf(f, ",\n      \"docPath\": ");
        FlashcardStudyWriteJsonStringLit(f, b.docPath ? Str(b.docPath) : StrL(""));
        fprintf(f, ",\n      \"states\": {");
        for (int j = 0; j < len(b.study.states); j++) {
            if (j > 0) {
                fprintf(f, ",\n");
            }
            fprintf(f, "\n        \"%llu\": ", (unsigned long long)b.study.states[j].key);
            FlashcardStudyWriteJsonValue(f, b.study.states[j].state);
        }
        fprintf(f, "\n      }\n    }");
    }
    fprintf(f, "\n  }");

    ProfWriteDaySection(f, "readingStats", gProfile.readingDaily);
    ProfWriteDaySection(f, "fcStats", gProfile.studyDaily);

    fprintf(f, ",\n  \"perDoc\": {");
    for (int i = 0; i < len(gProfile.perDoc); i++) {
        ProfDocEntry& e = gProfile.perDoc[i];
        if (i > 0) {
            fprintf(f, ",\n");
        }
        fprintf(f, "\n    ");
        FlashcardStudyWriteJsonStringLit(f, Str(e.docPath));
        fprintf(f, ": {\"readingSec\": %d, \"fcStudySec\": %d, \"fcCards\": %d}", e.readingSec, e.fcStudySec,
                e.fcCards);
    }
    fprintf(f, "\n  }\n}\n");

    fclose(f);

    // the on-disk size of the local temp file (NOT a read-back) is the expected
    // length; a read-back that returns fewer bytes is a short read (synced-drive
    // behaviour) and must abort the save
    u64 expectedLen = 0;
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (GetFileAttributesExW(CWStrTemp(ToWStrTemp(Str(bodyTmp))), GetFileExInfoStandard, &fad)) {
        expectedLen = fad.nFileSizeLow;
    }
    Str fileContent = file::ReadFile(Str(bodyTmp));
    // TEST-ONLY hook (inert unless set): simulate a short read-back of the temp
    // file (TUMATRAPDF_TEST_SHORT_READ_PROFILE_TMP=<bytes>). Used by
    // tests/ad-hoc-profile-checksum.ts V17/V19.
    {
        const char* sr = getenv("TUMATRAPDF_TEST_SHORT_READ_PROFILE_TMP");
        if (sr && *sr && fileContent) {
            int n = atoi(sr);
            if (n >= 0 && n < len(fileContent)) {
                fileContent = Str(fileContent.s, n);
                logf("[profile] TEST HOOK: short read-back of %s -> %d bytes\n", Str(bodyTmp), n);
            }
        }
    }
    if (!fileContent || (expectedLen > 0 && (u64)len(fileContent) != expectedLen)) {
        logf(
            "[profile] save ERROR: short read-back of the temp profile (%d of %llu bytes) — ABORTING, keeping the old "
            "file\n",
            len(fileContent), (unsigned long long)expectedLen);
        file::Delete(Str(bodyTmp));
        return false; // dirty stays set; the next save retries
    }
    file::Delete(Str(bodyTmp));

    // F7: compute integrity checksum over the in-memory content (the placeholder
    // is already in place, blanking is the identity), then substitute the real
    // checksum IN MEMORY.
    TempStr withChecksum;
    {
        TempStr hexChecksum = ProfComputeChecksumTemp(fileContent);
        if (hexChecksum) {
            withChecksum = ProfSubstChecksumTemp(fileContent, hexChecksum);
        }
    }
    if (!withChecksum) {
        logf("[profile] save ERROR: could not build checksummed content for '%s'\n", Str(path));
        return false;
    }

    // TEST-ONLY hook (inert unless the env var is set): simulates a cloud-sync
    // client (e.g. Google Drive) truncating the temp file to N bytes after
    // EVERY write of it (persistent interference). Used by
    // tests/ad-hoc-profile-checksum.ts V14-V16 to prove the verify-then-replace
    // below rejects the fragment.
    auto applyTestHook = [&]() {
        const char* tr = getenv("TUMATRAPDF_TEST_TRUNCATE_PROFILE_TMP");
        if (tr && *tr) {
            int n = atoi(tr);
            Str cur = file::ReadFile(Str(tmpPath));
            if (cur && n >= 0 && n < len(cur)) {
                file::WriteFile(Str(tmpPath), Str(cur.s, n));
                logf("[profile] TEST HOOK: truncated %s to %d bytes\n", Str(tmpPath), n);
            }
        }
    };
    // ONE-SHOT write of the complete in-memory bytes into the target-dir temp
    if (!file::WriteFile(Str(tmpPath), Str(withChecksum))) {
        logf("[profile] save ERROR: failed to write '%s'\n", Str(tmpPath));
        return false;
    }
    applyTestHook();

    // VERIFY-THEN-REPLACE: a cloud-sync client can truncate the .tmp between our
    // write and the read-back. Read the temp back and require the EXACT bytes we
    // wrote (length + content + self-consistent checksum). Retry a few times,
    // then ABORT — never replace a valid file with a fragment.
    bool verified = false;
    for (int attempt = 1; attempt <= 3 && !verified; attempt++) {
        Str rb = file::ReadFile(Str(tmpPath));
        if (rb && len(rb) == len(withChecksum) && memcmp(rb.s, withChecksum.s, (size_t)len(withChecksum)) == 0) {
            TempStr stored = ProfReadChecksumTemp(rb);
            TempStr exp = ProfComputeChecksumTemp(rb);
            if (len(stored) > 0 && exp && str::Eq(Str(stored), Str(exp))) {
                verified = true;
            }
        }
        if (!verified) {
            logf("[profile] save WARNING: temp read-back mismatch (attempt %d) — rewriting '%s'\n", attempt,
                 Str(tmpPath));
            file::WriteFile(Str(tmpPath), Str(withChecksum));
            applyTestHook(); // the sync client truncates again
        }
    }
    if (!verified) {
        logf(
            "[profile] save ERROR: '%s' could not be verified after write — ABORTING the replace, keeping the old "
            "file\n",
            Str(tmpPath));
        file::Delete(Str(tmpPath));
        return false; // dirty stays set; the next save retries
    }

    // MOVEFILE_REPLACE_EXISTING makes the swap single-step; fall back to
    // remove+rename if the replace fails (antivirus / Drive holding a handle)
    WCHAR* tmpW = CWStrTemp(ToWStrTemp(Str(tmpPath)));
    WCHAR* dstW = CWStrTemp(ToWStrTemp(Str(path)));
    BOOL ok = MoveFileExW(tmpW, dstW, MOVEFILE_REPLACE_EXISTING);
    if (!ok) {
        remove(path.s);
        ok = rename(tmpPath.s, path.s) == 0;
    }
    if (!ok) {
        logf("[profile] save ERROR: failed to replace '%s'\n", Str(path));
        return false;
    }

    // post-replace verification: the target on disk must be exactly the
    // verified bytes; if a sync client truncated it, restore from a backup slot
    {
        Str tgt = file::ReadFile(Str(path));
        if (!tgt || len(tgt) != len(withChecksum)) {
            logf(
                "[profile] save ERROR: post-replace verify failed for '%s' (len %d != %d) — restoring from backup "
                "slot\n",
                Str(path), tgt ? len(tgt) : -1, len(withChecksum));
            for (int i = 0; i < kProfBackupSlots; i++) {
                TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", i));
                TempStr srcPath = path::JoinTemp(Str(slotDir), kProfileDataFileName);
                Str slotJson = file::ReadFile(Str(srcPath));
                if (slotJson && ProfBlockInterior(slotJson)) {
                    if (file::Copy(Str(path), Str(srcPath), false)) {
                        logf("[profile] restored '%s' from backup slot %d\n", Str(path), i);
                    }
                    break;
                }
            }
        }
    }
    logf("[profile] saved %d book(s), %d reading day(s), %d study day(s)\n", len(gProfile.books),
         len(gProfile.readingDaily), len(gProfile.studyDaily));
    return true;
}

void ProfileDataSaveNow() {
    ProfileDataEnsureLoaded();
    if (!gProfile.dirty) {
        return;
    }
    // Round 4 stub-guard: never write an empty in-memory profile over a valid
    // on-disk one (the live data loss: a stub shadowed the good profile and was
    // then saved over BOTH copies).
    if (len(gProfile.books) == 0 && len(gProfile.readingDaily) == 0 && len(gProfile.studyDaily) == 0 &&
        len(gProfile.perDoc) == 0) {
        TempStr diskPath = ProfileDataPathTemp();
        Str diskJson = file::ReadFile(Str(diskPath));
        if (diskJson) {
            diskJson = ProfNormalizeChecksumFieldTemp(diskJson);
            if (ProfBlockInterior(diskJson) &&
                (ProfSectionMemberCount(diskJson, "books") > 1 ||
                 ProfSectionMemberCount(diskJson, "readingStats") > 0 ||
                 ProfSectionMemberCount(diskJson, "fcStats") > 0 || ProfSectionMemberCount(diskJson, "perDoc") > 0)) {
                logf(
                    "[profile] save SKIPPED: in-memory profile is empty but the on-disk profile has content (stub "
                    "guard)\n");
                return;
            }
        }
    }
    ProfPullHistory();
    if (!ProfSaveInner()) {
        // do NOT clear dirty; next save will retry
        return;
    }
    ProfMaybeBackup();
    gProfile.dirty = false;

    // P3: also persist the profile into the .tmt container (dirty-guard makes
    // it a no-op when bytes unchanged). A failed container write is logged but
    // never aborts the profile save.
    {
        TempStr path = ProfileDataPathTemp();
        Str profileJson = file::ReadFile(Str(path));
        if (profileJson) {
            bool wrote = sidecar::SidecarWrite("profile/tumatraPDF-data_1.json",
                                               reinterpret_cast<const u8*>(profileJson.s), profileJson.len);
            if (!wrote) {
                logfa("[profile] save ERROR: failed to write profile to sidecar container\n");
            }
        }
    }
}

// ---- rolling backups: 9 slots x 8h (generalized from the flashcards' 3x1d) ----

static TempStr ProfBackupDirTemp() {
    TempStr path = ProfileDataPathTemp();
    TempStr dir = path::GetDirTemp(Str(path));
    return path::JoinTemp(Str(dir), StrL("backup"));
}

// lastWriteTs recorded inside one backup slot's snapshot ("lastWriteTs": n),
// 0 when the slot is absent or unparseable
static i64 ProfSlotLastWriteTs(int slotIdx) {
    TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", slotIdx));
    TempStr srcPath = path::JoinTemp(Str(slotDir), kProfileDataFileName);
    if (!file::Exists(Str(srcPath))) {
        return 0;
    }
    Str slotJson = file::ReadFile(Str(srcPath));
    if (!slotJson || !ProfBlockInterior(slotJson)) {
        return 0;
    }
    return ProfNumField(slotJson, "lastWriteTs", 0);
}

// cheap guard: the slot for the current 8h period is refreshed when its stamp
// does not record this period yet (wall-clock derived so it survives reboots)
static void ProfMaybeBackup() {
    TempStr livePath = ProfileDataPathTemp();
    if (!file::Exists(Str(livePath))) {
        return;
    }
    time_t now = time(nullptr);
    i64 period = (i64)(now / kProfBackupSlotSec);
    int slotIdx = (int)(period % kProfBackupSlots);
    TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", slotIdx));
    TempStr stampPath = path::JoinTemp(Str(slotDir), StrL("stamp.txt"));
    if (file::Exists(Str(stampPath))) {
        Str old = file::ReadFile(Str(stampPath));
        if (old && ProfNumField(old, "period", -1) == period) {
            return;
        }
    }
    dir::CreateAll(Str(slotDir));
    TempStr dst = path::JoinTemp(Str(slotDir), kProfileDataFileName);
    file::Copy(Str(dst), Str(livePath), false);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    TempStr stampBody = fmt("{\n  \"date\": \"%04d-%02d-%02d %02d:%02d\",\n  \"period\": %lld\n}\n", st.wYear,
                            st.wMonth, st.wDay, st.wHour, st.wMinute, period);
    TempStr tmpp = path::JoinTemp(Str(slotDir), StrL("stamp.tmp"));
    file::WriteFile(Str(tmpp), Str(stampBody));
    DeleteFileW(CWStrTemp(ToWStrTemp(Str(stampPath))));
    MoveFileExW(CWStrTemp(ToWStrTemp(Str(tmpp))), CWStrTemp(ToWStrTemp(Str(stampPath))), MOVEFILE_REPLACE_EXISTING);
    TempStr stampText = fmt("%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    logf("[profile] backup slot %02d refreshed (%s)\n", slotIdx, Str(stampText));
}

int ProfileDataBackupCount() {
    ProfileDataEnsureLoaded();
    int n = 0;
    for (int i = 0; i < kProfBackupSlots; i++) {
        TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", i));
        TempStr stampPath = path::JoinTemp(Str(slotDir), StrL("stamp.txt"));
        if (file::Exists(Str(stampPath))) {
            n++;
        }
    }
    return n;
}

// date+time stamp of one backup slot ("YYYY-MM-DD HH:MM"), nullptr when unused
TempStr ProfileDataBackupStampTemp(int slotIdx) {
    ProfileDataEnsureLoaded();
    if (slotIdx < 0 || slotIdx >= kProfBackupSlots) {
        return nullptr;
    }
    TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", slotIdx));
    TempStr stampPath = path::JoinTemp(Str(slotDir), StrL("stamp.txt"));
    Str body = file::ReadFile(Str(stampPath));
    if (!body) {
        return nullptr;
    }
    return FlashcardStudyParseJsonStringFieldDup(body, StrL("date"));
}

// restore one slot's snapshot over the live file and re-parse it
bool ProfileDataRecoverBackupSlot(int slotIdx) {
    ProfileDataEnsureLoaded();
    if (slotIdx < 0 || slotIdx >= kProfBackupSlots) {
        return false;
    }
    TempStr slotDir = path::JoinTemp(ProfBackupDirTemp(), fmt("%02d", slotIdx));
    TempStr srcPath = path::JoinTemp(Str(slotDir), kProfileDataFileName);
    TempStr dstPath = ProfileDataPathTemp();
    if (!file::Copy(Str(dstPath), Str(srcPath), false)) {
        return false;
    }
    // drop in-memory state so the next access re-parses the recovered snapshot
    gProfile.loaded = false;
    ProfFreeBooks(gProfile.books);
    ProfFreeDays(gProfile.readingDaily);
    ProfFreeDays(gProfile.studyDaily);
    ProfFreeDocs(gProfile.perDoc);
    ::free(gProfileThisMachine);
    gProfileThisMachine = nullptr;
    logf("[profile] recovered backup slot %02d\n", slotIdx);
    ProfileDataEnsureLoaded();
    ProfileDataSaveNow();
    return true;
}

// ---- cloud revert detection ----

// returns + clears the "newest backup is strictly newer than primary" flag
bool ProfileDataConsumeCloudRevertPending() {
    bool pending = gCloudRevertPending;
    gCloudRevertPending = false;
    return pending;
}

// primary file's lastWriteTs (unix seconds), 0 when not loaded/absent
i64 ProfileDataCloudRevertPrimaryTs() {
    ProfileDataEnsureLoaded();
    TempStr path = ProfileDataPathTemp();
    Str json = file::ReadFile(Str(path));
    if (!json || !ProfBlockInterior(json)) {
        return 0;
    }
    return ProfNumField(json, "lastWriteTs", 0);
}

// newest backup slot's lastWriteTs (unix seconds), 0 when none
i64 ProfileDataCloudRevertNewestBackupTs() {
    ProfileDataEnsureLoaded();
    i64 best = 0;
    for (int i = 0; i < kProfBackupSlots; i++) {
        i64 t = ProfSlotLastWriteTs(i);
        if (t > best) {
            best = t;
        }
    }
    return best;
}

// index of the newest backup slot, -1 when none
int ProfileDataCloudRevertNewestBackupSlot() {
    ProfileDataEnsureLoaded();
    int bestIdx = -1;
    i64 best = 0;
    for (int i = 0; i < kProfBackupSlots; i++) {
        i64 t = ProfSlotLastWriteTs(i);
        if (t > best) {
            best = t;
            bestIdx = i;
        }
    }
    return bestIdx;
}
