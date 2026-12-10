/* Copyright 2022 the SumatraPDF project authors (see AUTHORS file).
   License: GPLv3 */

// MakeLzSA creates LzSA archives as described in utils/LzmaSimpleArchive.cpp
// Such archives use LZMA compression with an x86 bytecode filter which produces
// best results for installer payloads. See ../makefile.msvc for a use case.
// The actual archive writer lives in src/base/LzmaSimpleArchive.cpp (WriteSimpleArchive);
// this tool only reads files from disk and hands their contents to it.

#define __STDC_LIMIT_MACROS
#include "base/Base.h"
#include "base/ByteReaderWriter.h"
#include "base/CmdLineArgsIter.h"
#include "base/File.h"
#include "base/DirScan.h"
#include "base/Win.h"
#include "base/LzmaSimpleArchive.h"

namespace lzsa {

// reads each file in `files` (starting at skipFiles) into memory and writes an
// LzSA archive with the given in-archive names. file paths may end in a colon
// followed by the desired path in the archive (required for absolute paths).
bool CreateArchive(Str archivePath, StrVec& files, size_t skipFiles = 0) {
    Vec<Str> names;
    Vec<Vec<u8>> payloads;

    for (int i = (int)skipFiles; i < len(files); i++) {
        TempStr filePath = str::DupTemp(files[i]);
        Str sep = str::SliceFromCharLast(filePath, ':');
        TempStr utf8Name;
        if (sep) {
            utf8Name = str::DupTemp(Str(sep.s + 1));
            *sep.s = '\0';
            filePath.len = (int)(sep.s - filePath.s);
        } else {
            utf8Name = str::DupTemp(filePath);
        }

        str::TransCharsInPlace(utf8Name, StrL("/"), StrL("\\"));
        if ('/' == utf8Name.s[0] || str::Contains(utf8Name, StrL("../"))) {
            fprintf(stderr, "In-archive name must not be an absolute path: %s\n", utf8Name.s);
            return false;
        }

        Str fileData = file::ReadFile(filePath);
        if (!(u8*)fileData.s) {
            fprintf(stderr, "Failed to read \"%s\" for archiving\n", filePath.s);
            return false;
        }
        Vec<u8> payload;
        payload.Append(reinterpret_cast<const u8*>(fileData.s), fileData.len);
        names.Append(utf8Name);
        payloads.Append(payload);
    }

    return lzma::WriteSimpleArchive(archivePath, names, payloads);
}

bool CreateArchiveFromDir(Str archivePath, Str dir) {
    StrVec files;
    int n = dir.len;
    DirIter di{dir};
    di.recurse = true;
    di.includeFiles = true;
    di.includeDirs = false;
    for (DirIterEntry* de : di) {
        Str path = de->filePath;
        Str archiveName = Str(path.s + n, path.len - n);
        if (archiveName && (archiveName.s[0] == '\\' || archiveName.s[0] == '/')) {
            archiveName = Str(archiveName.s + 1, archiveName.len - 1);
        }
        TempStr s = str::JoinTemp(path, StrL(":"), archiveName);
        files.Append(s);
    }
    return CreateArchive(archivePath, files, 0);
}

} // namespace lzsa

#define FailIf(cond, msg, ...)                  \
    if (cond) {                                 \
        fprintf(stderr, msg "\n", __VA_ARGS__); \
        return errorStep;                       \
    }

static void MyParseCmdLine(WStr cmdLine, StrVec& args) {
    int nArgs = 0;
    WCHAR** argsArr = CommandLineToArgvW(cmdLine.s, &nArgs);
    for (int i = 0; i < nArgs; i++) {
        Str arg = ToUtf8Temp(argsArr[i]);
        args.Append(arg);
    }
    LocalFree((void*)argsArr);
}

int mainVerify(Str archivePath) {
    int errorStep = 1;
    Str fileData = file::ReadFile(archivePath);
    FailIf(!(u8*)fileData.s, "Failed to read \"%s\"", archivePath.s);
    errorStep++;

    lzma::SimpleArchive lzsa;
    bool ok = lzma::ParseSimpleArchive((const u8*)fileData.s, fileData.len, &lzsa);
    FailIf(!ok, "\"%s\" is no valid LzSA file", archivePath.s);
    errorStep++;

    for (int i = 0; i < lzsa.filesCount; i++) {
        auto data = lzma::GetFileDataByIdx(&lzsa, i, nullptr);
        AutoCall freeData(free, (void*)data);
        FailIf(!data, "Failed to extract data for \"%s\"", lzsa.files[i].name.s);
        errorStep++;
    }

    printf("Verified all %d archive entries\n", lzsa.filesCount);
    return 0;
}

int printUsage(Str exeName) {
    int errorStep = 0;
    FailIf(true,
           "Usage:\n  %s <archive.lzsa>\n    verify archive\n  %s <archive.lzsa> <filename>[:<in-archive name>] "
           "[...]\n    "
           "create archive from files\n  %s <archive.lzsa> <dir>\n    create archive from directory",
           exeName.s, exeName.s, exeName.s);
}

int main(__unused int argc, __unused char** argv) {
#ifdef DEBUG
    // report memory leaks on stderr
    _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
    _CrtSetDbgFlag(_CRTDBG_ALLOC_MEM_DF | _CRTDBG_LEAK_CHECK_DF);
#endif

    StrVec args;
    MyParseCmdLine(GetCommandLine(), args);
    int errorStep = 1;

    auto exeName = path::GetBaseNameTemp(args[0]);

    int nArgs = len(args);
    if (nArgs < 2) {
        return printUsage(exeName);
    }

    Str archiveName = args[1];
    if (nArgs == 2 && file::Exists(archiveName)) {
        return mainVerify(archiveName);
    }

    if (nArgs == 3) {
        auto dir = args[2];
        if (dir::Exists(dir)) {
            bool ok = lzsa::CreateArchiveFromDir(archiveName, dir);
            if (!ok) {
                return printUsage(exeName);
            }
            return 0;
        }
    }

    if (nArgs < 3) {
        return printUsage(exeName);
    }
    errorStep++;

    bool ok = lzsa::CreateArchive(archiveName, args, 2);
    FailIf(!ok, "Failed to create \"%s\"", args[1].s);

    return 0;
}
