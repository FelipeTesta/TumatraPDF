/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

// Reading-time statistics (FASE B "Stats"): seconds spent reading with
// auto-scroll active, per document (FileState.readingTimeSec, persisted with
// the normal file-history settings) and per calendar day (sidecar file
// "reading-stats.txt" under the data root's stats\ subdir — s64-R9o unified
// storage; one "YYYYMMDD <sec>" line per day, deliberately plain text, no JSON
// dependency).

#include "base/Base.h"
#include "base/File.h"

#include "Settings.h" // FileState (FileHistory.h relies on it being declared)
#include "AppSettings.h"
#include "GlobalPrefs.h"
#include "DocController.h" // MarkdownModel fwd (WindowTab.h relies on it)
#include "FileHistory.h"
#include "WindowTab.h"
#include "MainWindow.h"
#include "ProfileData.h"
#include "TabGroupsManage.h"
#include "ReadingStats.h"
#include "SidecarContainer.h"

struct DailyEntry {
    int dateKey; // YYYYMMDD
    int sec;
};

static struct {
    Vec<DailyEntry> daily; // kept sorted by dateKey
    int dirtySec = 0;      // unsaved seconds (write threshold)
    bool loaded = false;   // sidecar parsed
} gReadingStats;

// YYYYMMDD for "today" in local time (bucket key; matches the heatmap layout)
static int DateKeyToday() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    return (int)st.wYear * 10000 + (int)st.wMonth * 100 + (int)st.wDay;
}

// canonical sidecar entry name: stats/reading-stats.txt (relative to the
// data root, stored verbatim inside the .tmt container).
static const char* kReadingStatsEntry = "stats/reading-stats.txt";

// read the entry bytes, preferring the .tmt container, falling back to the
// frozen loose legacy file (read-only, never writes back).
static bool ReadReadingStats(Vec<u8>& out) {
    return sidecar::SidecarRead(kReadingStatsEntry, out);
}

static void ReadingStatsLoadIfNeeded() {
    if (gReadingStats.loaded) {
        return;
    }
    gReadingStats.loaded = true;
    // read the entry: container wins, else the frozen loose legacy fallback.
    Vec<u8> bytes;
    if (!ReadReadingStats(bytes) || !bytes.els) {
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
        int n = 0;
        if (p1 != buf) {
            n = 1;
            char* p2 = p1;
            secL = strtol(p2, &p2, 10);
            if (p2 != p1) {
                n = 2;
            }
        }
        if (n == 2 && dateKeyL > 19000101 && secL >= 0) {
            DailyEntry e{(int)dateKeyL, (int)secL};
            gReadingStats.daily.Append(e);
        }
    }
    // keep sorted by dateKey (simple insertion since the file is small)
    for (int i = 1; i < len(gReadingStats.daily); i++) {
        DailyEntry e = gReadingStats.daily[i];
        int j = i - 1;
        while (j >= 0 && gReadingStats.daily[j].dateKey > e.dateKey) {
            gReadingStats.daily[j + 1] = gReadingStats.daily[j];
            j--;
        }
        gReadingStats.daily[j + 1] = e;
    }
}

// Merge on-disk sidecar into in-memory daily vector (MAX on sec per dateKey).
// Called before each flush so a stale snapshot cannot erase another instance's day rows.
// If the file cannot be read, falls back to in-memory list only.
static void ReadingStatsMergeOnDiskMax() {
    Vec<u8> bytes;
    if (!ReadReadingStats(bytes) || !bytes.els) {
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
        int n = 0;
        if (p1 != buf) {
            n = 1;
            char* p2 = p1;
            secL = strtol(p2, &p2, 10);
            if (p2 != p1) {
                n = 2;
            }
        }
        if (n == 2 && dateKeyL > 19000101 && secL >= 0) {
            int dateKey = (int)dateKeyL;
            int sec = (int)secL;
            // merge: MAX per dateKey
            bool found = false;
            for (int i = 0; i < len(gReadingStats.daily); i++) {
                if (gReadingStats.daily[i].dateKey == dateKey) {
                    if (sec > gReadingStats.daily[i].sec) {
                        gReadingStats.daily[i].sec = sec;
                    }
                    found = true;
                    break;
                }
            }
            if (!found) {
                DailyEntry e{dateKey, sec};
                gReadingStats.daily.Append(e);
            }
        }
    }
    // re-sort
    for (int i = 1; i < len(gReadingStats.daily); i++) {
        DailyEntry e = gReadingStats.daily[i];
        int j = i - 1;
        while (j >= 0 && gReadingStats.daily[j].dateKey > e.dateKey) {
            gReadingStats.daily[j + 1] = gReadingStats.daily[j];
            j--;
        }
        gReadingStats.daily[j + 1] = e;
    }
}

static void ReadingStatsAddDaily(float sec) {
    ReadingStatsLoadIfNeeded();
    int key = DateKeyToday();
    for (int i = 0; i < len(gReadingStats.daily); i++) {
        if (gReadingStats.daily[i].dateKey == key) {
            gReadingStats.daily[i].sec += (int)sec;
            return;
        }
    }
    DailyEntry e{key, (int)sec};
    gReadingStats.daily.Append(e);
}

void ReadingStatsAddSeconds(MainWindow* win, float sec) {
    if (!win || sec <= 0.0f) {
        return;
    }
    // ticks arrive at ~64Hz with ~0.01s each — accumulate the fractional part
    // and only credit whole seconds (the stores hold Int seconds)
    win->readingStatsAccumSec += sec;
    int whole = (int)win->readingStatsAccumSec;
    if (whole <= 0) {
        return;
    }
    win->readingStatsAccumSec -= (float)whole;

    {
        Str group = GetWindowActiveTabGroup(win);
        if (group.s && *group.s) {
            ProfileDataAddSessionReadingSec(group, whole, win->windowInstanceId);
        }
    }

    // per-document time (FileState is the same store the open-count uses)
    WindowTab* tab = win->CurrentTab();
    if (tab && tab->filePath) {
        FileState* fs = gFileHistory.FindByPath(tab->filePath);
        if (fs) {
            fs->readingTimeSec += whole;
            fs->lastActivityTs = (int)time(nullptr);
            ProfileDataAddReadingSec(tab->filePath.s, whole);
            // Track the active book for Home page "last read" pin.
            str::ReplaceWithCopy(&win->lastActiveBookPath, tab->filePath);
        }
    }
    ReadingStatsAddDaily((float)whole);
    gReadingStats.dirtySec += whole;
    if (gReadingStats.dirtySec >= 60) {
        ReadingStatsFlush(false);
    }
}

void ReadingStatsTickWebview(MainWindow* win) {
    u64 now = GetTickCount64();
    u64 prev = win->readingStatsLastTick;
    win->readingStatsLastTick = now;
    if (prev == 0) {
        return; // first tick: just arm the base, credit nothing
    }
    // the rAF loop scrolls continuously; credit the real elapsed wall-clock,
    // capped so a laptop-sleep gap never inflates a reading session
    float dt = (float)(now - prev) / 1000.0f;
    if (dt > 0.0f && dt <= 1.5f) {
        ReadingStatsAddSeconds(win, dt);
    }
}

void ReadingStatsResetTick(MainWindow* win) {
    win->readingStatsLastTick = 0;
}

void ReadingStatsFlush(bool force) {
    ProfileDataFlushSessionsIfNeeded();
    if (!force && gReadingStats.dirtySec == 0) {
        return;
    }
    ReadingStatsLoadIfNeeded();
    // merge on-disk sidecar (MAX per dateKey) so a stale snapshot cannot erase
    // another instance's day rows
    ReadingStatsMergeOnDiskMax();
    str::Builder sb;
    for (int i = 0; i < len(gReadingStats.daily); i++) {
        DailyEntry& e = gReadingStats.daily[i];
        sb.Append(fmt("%d %d\r\n", e.dateKey, e.sec));
    }
    Str data = sb.TakeStr();
    bool ok = true;
    // write to the .tmt container (canonical store). Loose legacy files stay
    // frozen backup — never written.
    ok = sidecar::SidecarWrite(kReadingStatsEntry, reinterpret_cast<const u8*>(data.s), data.len);
    if (!ok) {
        logfa("[stats] reading sidecar container write FAILED: '%s'\n", Str(kReadingStatsEntry));
    }
    str::Free(data);
    if (!ok) {
        // do NOT clear dirtySec; next flush will retry the sidecar write
        // but CONTINUE to profile upsert so the day reaches the second copy
    } else {
        gReadingStats.dirtySec = 0;
    }
    // stream the day rows into the profile store too (own-machine rows); the
    // profile save flushes AFTER, in the same cadence
    for (int i = 0; i < len(gReadingStats.daily); i++) {
        ProfileDataUpsertReadingDay(gReadingStats.daily[i].dateKey, gReadingStats.daily[i].sec);
    }
    ProfileDataSaveNow();
}

int ReadingStatsGetDaySec(int dateKey) {
    ReadingStatsLoadIfNeeded();
    for (int i = 0; i < len(gReadingStats.daily); i++) {
        if (gReadingStats.daily[i].dateKey == dateKey) {
            return gReadingStats.daily[i].sec;
        }
    }
    return 0;
}

// all-time reading time, independent of the per-document FileState entries:
// summing the daily buckets means a renamed/deleted/moved document cannot lose
// the time it contributed (the sidecar is keyed by date, not by path)
int ReadingStatsGetTotalSec() {
    ReadingStatsLoadIfNeeded();
    int total = 0;
    for (int i = 0; i < len(gReadingStats.daily); i++) {
        total += gReadingStats.daily[i].sec;
    }
    return total;
}
