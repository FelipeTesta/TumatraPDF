/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: Simplified BSD (see COPYING.BSD) */

namespace lzma {

struct FileInfo {
    // public data
    u32 compressedSize = 0;
    u32 uncompressedSize = 0;
    u32 uncompressedCrc32 = 0;
    FILETIME ftModified = {};
    Str name;
    const u8* compressedData = nullptr;
};

// translations + marked + mermaid + in-app manual assets share one LzSA
#define MAX_LZMA_ARCHIVE_FILES 256

struct SimpleArchive {
    int filesCount;
    FileInfo files[MAX_LZMA_ARCHIVE_FILES];
};

bool ParseSimpleArchive(const u8* archiveHeader, int dataLen, SimpleArchive* archiveOut);
int GetIdxFromName(SimpleArchive* archive, Str name);
u8* GetFileDataByIdx(SimpleArchive* archive, int idx, Arena* a);
u8* GetFileDataByName(SimpleArchive* archive, Str fileName, Arena* a);
bool ExtractFiles(Str archivePath, Str dstDir, Str* files, Arena* a);

// write an LzSA archive holding the given name->payload entries; payloads are
// compressed per entry with LZMA (stored raw when compression does not help).
// entryTimes (optional, one per entry) lets the caller preserve each entry's
// original ftModified across rewrites; null => every entry stamped with now.
bool WriteSimpleArchive(Str archivePath, Vec<Str>& names, Vec<Vec<u8>>& payloads, const FILETIME* entryTimes = nullptr);

} // namespace lzma
