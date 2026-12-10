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

TempStr SidecarContainerPathTemp() {
    TempStr root = ProfileDataGetDataRootTemp();
    return path::JoinTemp(root, StrL("tumatraPDF-sidecar.tmt"));
}

// one-time lazy migration of loose legacy sidecars into the container.
// called on first read/write/exists so gGlobalPrefs is already initialized.
static bool gMigrated = false;
static void EnsureMigrated() {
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
        if (str::Eq(name, StrL("stats/reading-stats.txt")) || str::Eq(name, StrL("stats/flashcard-stats.txt"))) {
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

// read an entry: container wins (LzSA), else loose loose fallback (read-only).
bool SidecarRead(const char* name, Vec<u8>& out) {
    EnsureMigrated();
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
        // corrupt container: fall back to loose files (never crash)
    }
    return ReadFromLoose(nm, out);
}

bool SidecarExists(const char* name) {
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
    EnsureMigrated();
    Str nm(name);
    TempStr containerPath = SidecarContainerPathTemp();

    // load existing container
    Vec<Str> names;
    Vec<Vec<u8>> payloads;
    Str container = file::ReadFile(Str(containerPath));
    if (container.s) {
        lzma::SimpleArchive archive;
        if (lzma::ParseSimpleArchive((const u8*)container.s, container.len, &archive)) {
            for (int i = 0; i < archive.filesCount; i++) {
                lzma::FileInfo& fi = archive.files[i];
                // copy the name out (container Str is local, will be destroyed)
                names.Append(str::Dup(Str(fi.name.s, (int)fi.name.len)).s);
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
    if (idx >= 0) {
        names[idx] = nm;
        payloads[idx] = payload;
    } else {
        names.Append(nm);
        payloads.Append(payload);
    }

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
    if (!lzma::WriteSimpleArchive(Str(tempPath), names, payloads)) {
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

int SidecarMigrateLegacy() {
    TempStr containerPath = SidecarContainerPathTemp();
    if (file::Exists(Str(containerPath))) {
        return 0; // already migrated
    }
    int imported = 0;

    // the two stats sidecars: stats/reading-stats.txt, stats/flashcard-stats.txt
    const char* statsNames[] = {"stats/reading-stats.txt", "stats/flashcard-stats.txt"};
    for (int i = 0; i < 2; i++) {
        Vec<TempStr> paths;
        LoosePathsTemp(StrL(statsNames[i]), paths);
        for (int j = 0; j < len(paths); j++) {
            Str p = Str(paths[j]);
            if (!file::Exists(p)) {
                continue;
            }
            Vec<u8> data;
            if (!ReadFileBytes(p, data) || len(data) == 0) {
                continue;
            }
            if (SidecarWrite(statsNames[i], data.els, len(data))) {
                imported++;
            }
            break; // import from first existing loose location
        }
    }

    // study-sessions.txt: stats/study-sessions.txt
    {
        Vec<TempStr> paths;
        LoosePathsTemp(StrL("stats/study-sessions.txt"), paths);
        for (int j = 0; j < len(paths); j++) {
            Str p = Str(paths[j]);
            if (!file::Exists(p)) {
                continue;
            }
            Vec<u8> data;
            if (!ReadFileBytes(p, data) || len(data) == 0) {
                continue;
            }
            if (SidecarWrite("stats/study-sessions.txt", data.els, len(data))) {
                imported++;
            }
            break;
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

    // study/backup/1d/*.json backups are deliberately NOT imported: they are
    // recovery copies, not primary data; including them would bloat the
    // container and duplicate content already present once per book.

    logf("[sidecar] migrated %d legacy sidecar entry(ies) into container\n", imported);
    return imported;
}

} // namespace sidecar