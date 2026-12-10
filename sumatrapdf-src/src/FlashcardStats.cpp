/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

// Flashcard study-time statistics: seconds spent studying flashcards with
// study mode active, per document (FileState.flashcardStudyTimeSec, persisted with
// the normal file-history settings) and per calendar day (sidecar file
// "flashcard-stats.txt" under the data root's stats\ subdir — s64-R9o unified
// storage; one "YYYYMMDD <sec> <cards>" line per day, deliberately plain text,
// no JSON dependency). Cards rated are
// counted alongside the seconds (FileState.flashcardCardsDone per document,
// third sidecar column per day; 2-column lines from before the count existed
// parse with cards=0).

#include "base/Base.h"
#include "base/File.h"

#include "Settings.h" // FileState (FileHistory.h relies on it being declared)
#include "AppSettings.h"
#include "GlobalPrefs.h"
#include "DocController.h" // MarkdownModel fwd (WindowTab.h relies on it)
#include "FileHistory.h"
#include "WindowTab.h"
#include "MainWindow.h"
#include "TabGroupsManage.h"
#include "ProfileData.h"
#include "FlashcardStats.h"
#include "SidecarContainer.h"

struct DailyEntry {
    int dateKey; // YYYYMMDD
    int sec;
    int cards; // cards rated that day (0 for entries written before the count)
};

// dual-write gate: when false, skip writing the legacy sidecar file but keep
// streaming day rows into the single-file profile store (unconditional)
static bool kProfDualWriteSidecars = true;

static struct {
    Vec<DailyEntry> daily; // kept sorted by dateKey
    int dirtySec = 0;      // unsaved seconds (write threshold)
    int dirtyCards = 0;    // unsaved rated cards (secondary write threshold)
    bool loaded = false;   // sidecar parsed
} gFlashcardStats;

// YYYYMMDD for "today" in local time (bucket key; matches the heatmap layout)
static int DateKeyToday() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return (int)st.wYear * 10000 + (int)st.wMonth * 100 + (int)st.wDay;
}

// canonical sidecar entry name: stats/flashcard-stats.txt (relative to the
// data root, stored verbatim inside the .tmt container).
static const char* kFlashcardStatsEntry = "stats/flashcard-stats.txt";

// read the entry bytes, preferring the .tmt container, falling back to the
// frozen loose legacy file (read-only, never writes back).
static bool ReadFlashcardStats(Vec<u8>& out) {
    return sidecar::SidecarRead(kFlashcardStatsEntry, out);
}

static void FlashcardStatsLoadIfNeeded() {
    if (gFlashcardStats.loaded) {
        return;
    }
    gFlashcardStats.loaded = true;
    // read the entry: container wins, else the frozen loose legacy fallback.
    Vec<u8> bytes;
    if (!ReadFlashcardStats(bytes) || !bytes.els) {
        return;
    }
    Str d(reinterpret_cast<const char*>(bytes.els), (int)bytes.len);
    StrVec lines;
    Split(&lines, d, StrL("\n"), true);
    for (Str line : lines) {
        char buf[64]{};
        int lenCopy = std::min(len(line), (int)(dimof(buf) - 1));
        memcpy(buf, line.s, (size_t)lenCopy);
        char* p1 = nullptr;
        long dateKeyL = strtol(buf, &p1, 10);
        long secL = 0;
        long cardsL = 0;
        int n = 0;
        if (p1 != buf) {
            n = 1;
            char* p2 = p1;
            secL = strtol(p2, &p2, 10);
            if (p2 != p1) {
                n = 2;
                char* p3 = p2;
                cardsL = strtol(p3, &p3, 10);
                if (p3 != p2) {
                    n = 3;
                }
            }
        }
        if (n >= 2 && dateKeyL > 19000101 && secL >= 0) {
            DailyEntry e{(int)dateKeyL, (int)secL, (int)(n == 3 ? cardsL : 0)};
            gFlashcardStats.daily.Append(e);
        }
    }
    // keep sorted by dateKey (simple insertion since the file is small)
    for (int i = 1; i < len(gFlashcardStats.daily); i++) {
        DailyEntry e = gFlashcardStats.daily[i];
        int j = i - 1;
        while (j >= 0 && gFlashcardStats.daily[j].dateKey > e.dateKey) {
            gFlashcardStats.daily[j + 1] = gFlashcardStats.daily[j];
            j--;
        }
        gFlashcardStats.daily[j + 1] = e;
    }
}

// Merge on-disk sidecar into in-memory daily vector (MAX on sec and cards per dateKey).
// Called before each flush so a stale snapshot cannot erase another instance's day rows.
// If the file cannot be read, falls back to in-memory list only.
static void FlashcardStatsMergeOnDiskMax() {
    Vec<u8> bytes;
    if (!ReadFlashcardStats(bytes) || !bytes.els) {
        return;
    }
    Str d(reinterpret_cast<const char*>(bytes.els), (int)bytes.len);
    StrVec lines;
    Split(&lines, d, StrL("\n"), true);
    for (Str line : lines) {
    char buf[64]{};
    int lenCopy = std::min(len(line), (int)(dimof(buf) - 1));
    memcpy(buf, line.s, (size_t)lenCopy);
    char* p1 = nullptr;
    long dateKeyL = strtol(buf, &p1, 10);
    long secL = 0;
    long cardsL = 0;
    int n = 0;
    if (p1 != buf) {
        n = 1;
        char* p2 = p1;
        secL = strtol(p2, &p2, 10);
        if (p2 != p1) {
            n = 2;
            char* p3 = p2;
            cardsL = strtol(p3, &p3, 10);
            if (p3 != p2) {
                n = 3;
            }
        }
    }
    if (n >= 2 && dateKeyL > 19000101 && secL >= 0) {
        int dateKey = (int)dateKeyL;
        int sec = (int)secL;
        int cards = (n == 3) ? (int)cardsL : 0;
        // merge: MAX per dateKey for both sec and cards
        bool found = false;
        for (int i = 0; i < len(gFlashcardStats.daily); i++) {
            if (gFlashcardStats.daily[i].dateKey == dateKey) {
                if (sec > gFlashcardStats.daily[i].sec) {
                    gFlashcardStats.daily[i].sec = sec;
                }
                if (cards > gFlashcardStats.daily[i].cards) {
                    gFlashcardStats.daily[i].cards = cards;
                }
                found = true;
                break;
            }
        }
        if (!found) {
            DailyEntry e{dateKey, sec, cards};
            gFlashcardStats.daily.Append(e);
        }
    }
}
// re-sort
for (int i = 1; i < len(gFlashcardStats.daily); i++) {
    DailyEntry e = gFlashcardStats.daily[i];
    int j = i - 1;
    while (j >= 0 && gFlashcardStats.daily[j].dateKey > e.dateKey) {
        gFlashcardStats.daily[j + 1] = gFlashcardStats.daily[j];
        j--;
    }
    gFlashcardStats.daily[j + 1] = e;
}
}

static void FlashcardStatsAddDaily(float sec) {
    FlashcardStatsLoadIfNeeded();
    int key = DateKeyToday();
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        if (gFlashcardStats.daily[i].dateKey == key) {
            gFlashcardStats.daily[i].sec += (int)sec;
            return;
        }
    }
    DailyEntry e{key, (int)sec, 0};
    gFlashcardStats.daily.Append(e);
}

// count one rated (studied) card: +1 to the rating card's owning document's
// FileState.flashcardCardsDone and to today's sidecar bucket.
// Accumulator spaces: `tab` = per-document (FileState/profile perDoc);
// gFlashcardStats.daily / dirtyCards = window/machine-level sidecar (not
// per-doc). The daily bucket is credited even when tab is null.
void FlashcardStatsAddCard(WindowTab* tab) {
    if (tab && tab->filePath) {
        FileState* fs = gFileHistory.FindByPath(tab->filePath);
        if (fs) {
            fs->flashcardCardsDone += 1;
            ProfileDataAddFlashcardCard(tab->filePath.s);
        }
    }
    FlashcardStatsLoadIfNeeded();
    int key = DateKeyToday();
    bool foundToday = false;
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        if (gFlashcardStats.daily[i].dateKey == key) {
            gFlashcardStats.daily[i].cards += 1;
            foundToday = true;
            break;
        }
    }
    if (!foundToday) {
        // fresh day: the seconds tick may not have credited a whole second
        // yet, so the entry can legitimately not exist — create it with the
        // card count only
        DailyEntry e{key, 0, 1};
        gFlashcardStats.daily.Append(e);
    }
    // the flush also persists the per-document FileState (settings write is
    // driven by the normal save cadence)
    gFlashcardStats.dirtyCards += 1;
    if (gFlashcardStats.dirtyCards >= 20) {
        FlashcardStatsFlush(true);
    }

    {
        MainWindow* ownerWin = tab ? tab->win : nullptr;
        Str group = GetWindowActiveTabGroup(ownerWin);
        if (group.s && *group.s) {
            ProfileDataAddSessionCard(group, ownerWin ? ownerWin->windowInstanceId : 0);
        }
    }
}

void FlashcardStatsAddSeconds(MainWindow* win, WindowTab* tab, float sec) {
    if (sec <= 0.0f) {
        return;
    }
    // Accumulator spaces: win->flashcardStatsAccumSec is a per-window
    // sub-second carry (so two windows' ticks don't interleave into one
    // carry). Whole seconds are credited per-document via the OWNING tab
    // passed by the caller (studyOrder[curIdx].tab), never via
    // win->CurrentTab() — see FlashcardStats.h. The daily bucket + dirtySec
    // stay window/machine-level.
    win->flashcardStatsAccumSec += sec;
    int whole = (int)win->flashcardStatsAccumSec;
    if (whole <= 0) {
        return;
    }
    win->flashcardStatsAccumSec -= (float)whole;

    {
        MainWindow* ownerWin = tab ? tab->win : win;
        Str group = GetWindowActiveTabGroup(ownerWin);
        if (group.s && *group.s) {
            ProfileDataAddSessionStudySec(group, whole, ownerWin->windowInstanceId);
        }
    }

    // per-document time (FileState is the same store the open-count uses)
    if (tab && tab->filePath) {
        FileState* fs = gFileHistory.FindByPath(tab->filePath);
        if (fs) {
            fs->flashcardStudyTimeSec += whole;
            fs->lastActivityTs = (int)time(nullptr);
            ProfileDataAddFlashcardSec(tab->filePath.s, whole);
            // Track the active book for Home page "last read" pin.
            // Use the owning window (tab->win) since the tab may belong to a different window.
            MainWindow* ownerWin = tab->win;
            str::ReplaceWithCopy(&ownerWin->lastActiveBookPath, tab->filePath);
        }
    }
    FlashcardStatsAddDaily((float)whole);
    gFlashcardStats.dirtySec += whole;
    if (gFlashcardStats.dirtySec >= 60) {
        FlashcardStatsFlush(false);
    }
}

void FlashcardStatsFlush(bool force) {
    ProfileDataFlushSessionsIfNeeded();
    if (!force && gFlashcardStats.dirtySec == 0 && gFlashcardStats.dirtyCards == 0) {
        return;
    }
    FlashcardStatsLoadIfNeeded();
    // merge on-disk sidecar (MAX per dateKey for sec and cards) so a stale
    // snapshot cannot erase another instance's day rows
    FlashcardStatsMergeOnDiskMax();
    str::Builder sb;
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        DailyEntry& e = gFlashcardStats.daily[i];
        sb.Append(fmt("%d %d %d\r\n", e.dateKey, e.sec, e.cards));
    }
    Str data = sb.TakeStr();
    bool ok = true;
    // write to the .tmt container (canonical store). Loose legacy files stay
    // frozen backup — never written.
    ok = sidecar::SidecarWrite(kFlashcardStatsEntry, reinterpret_cast<const u8*>(data.s), data.len);
    if (!ok) {
        logfa("[stats] flashcard sidecar container write FAILED: '%s'\n", Str(kFlashcardStatsEntry));
    }
    str::Free(data);
    if (!ok) {
        // do NOT clear dirtySec/dirtyCards; next flush will retry the sidecar write
        // but CONTINUE to profile upsert so the day reaches the second copy
    } else {
        gFlashcardStats.dirtySec = 0;
        gFlashcardStats.dirtyCards = 0;
    }
    // stream the day rows into the profile store too (own-machine rows)
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        ProfileDataUpsertStudyDay(gFlashcardStats.daily[i].dateKey, gFlashcardStats.daily[i].sec,
                                  gFlashcardStats.daily[i].cards);
    }
    ProfileDataSaveNow();
}

int FlashcardStatsGetDaySec(int dateKey) {
    FlashcardStatsLoadIfNeeded();
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        if (gFlashcardStats.daily[i].dateKey == dateKey) {
            return gFlashcardStats.daily[i].sec;
        }
    }
    return 0;
}

// cards rated on the given day (YYYYMMDD); 0 when none
int FlashcardStatsGetDayCards(int dateKey) {
    FlashcardStatsLoadIfNeeded();
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        if (gFlashcardStats.daily[i].dateKey == dateKey) {
            return gFlashcardStats.daily[i].cards;
        }
    }
    return 0;
}

// all-time flashcard study time, independent of the per-document FileState entries:
// summing the daily buckets means a renamed/deleted/moved document cannot lose
// the time it contributed (the sidecar is keyed by date, not by path)
int FlashcardStatsGetTotalSec() {
    FlashcardStatsLoadIfNeeded();
    int total = 0;
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        total += gFlashcardStats.daily[i].sec;
    }
    return total;
}

// all-time count of rated cards (sum of every daily bucket — the master total,
// independent of any document's FileState, so renamed/deleted/moved books
// cannot lose the cards they contributed)
int FlashcardStatsGetTotalCards() {
    FlashcardStatsLoadIfNeeded();
    int total = 0;
    for (int i = 0; i < len(gFlashcardStats.daily); i++) {
        total += gFlashcardStats.daily[i].cards;
    }
    return total;
}

void FlashcardStatsOnSessionEnd() {
    FlashcardStatsFlush(true);
}
