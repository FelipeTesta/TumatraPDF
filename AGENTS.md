# 0. Non-negotiables

- NEVER use PowerShell `Set-Content` / `WriteAllText` for file content — corrupts UTF-8 accented characters. Use Edit tool.
- Byte-safe text surgery if ever forced through shell: a `bun` script (`readFileSync`/`writeFileSync` in utf8) or the Edit tool — never PS text cmdlets. After ANY scripted write, verify with `git diff` that only the intended lines changed.
- Mojibake scan after bulk edits: `git ls-files` + check for U+FFFD (0xEF 0xBF 0xBD) — historical damage lived in LOG.md/Version-history.md (all fixed s29b; remaining "?" chars like "saves to gGlobalPrefs" are pre-existing ANSI-era losses, not recoverable from git).
- NEVER use `2>nul` (creates undeletable `nul` file on NTFS). Use `2>/dev/null`.
- NEVER use `&&` in shell — PowerShell 5.1 doesn't support it. Use `;` or `cmd1; if ($?) { cmd2 }`.
- NEVER hardcode command IDs — use `cmdId("CmdName")` from `tests/util.ts`. IDs shift when commands are added/removed.
- NEVER commit automatically — wait for explicit command.
- NEVER include `base/Base.h` in `.h` files — causes 300+ redefinition errors.
- NEVER put prose comments in `.h` files — put them on the definition in `.cpp`.
- ALWAYS use `Tree-Sitter` and `serena` tools for mapping.
- ALWAYS use `#ifndef`/`#define` guards, NOT `#pragma once`.
- ALWAYS run `clang-format` on `.cpp`/`.c`/`.h` files after edits (before build).
- ALWAYS pass `-for-testing` when launching for ad-hoc testing.
- ALWAYS read \FLOW\ .dot files
- EVERY new UI (Win32 dialogs, toolbars, VirtWnd overlays, native or web surfaces) MUST be theme-sensitive — correct in dark AND light theme. Button-class controls with visual styles IGNORE WM_CTLCOLOR* text colors — use the repo canonical pattern: per-control `SetWindowTheme(hwnd, L"", L"")` (classic path) + `WM_CTLCOLORSTATIC`/`WM_CTLCOLOREDIT` answered with Theme tokens (precedents: FindBar, FlashcardToolbar FilterOptionsWndProc, ProfileBackupWnd). Never hardcode colors. Screenshot verification in BOTH themes before declaring done (Design_Guidelines §6.2)

# 0b. USE tree-sitter for exploration & debugging (MANDATORY)

The **tree-sitter MCP** tools (`tree-sitter_register_project_tool`, `find_usage`,
`find_text`, `run_query`, `get_symbols`, `analyze_project`) are the project's
primary way to explore code, trace symbol references, and debug. **ALWAYS reach
for tree-sitter BEFORE grep/read-walking.** It indexes the whole tree once
(`name "tumatrapdf"`, root = repo) and answers symbol/call-site questions in one
call, saving huge context and avoiding manual greps.

Rules:

- Register the project once per session: `tree-sitter_register_project_tool(name="tumatrapdf", path="<repo>")`. If `find_usage`/`find_text` return empty or stale, `tree-sitter_clear_cache` + re-`register_project_tool` (scans may be cached from a prior session).
- To map who calls a function / what a symbol reaches: `tree-sitter_find_usage(symbol, language="cpp")`.
- To find a code pattern with context: `tree-sitter_find_text(pattern, context_lines=N)`.
- **Trace call-sites of shared/ambiguous types (page numbers, coordinates, engine handles) with tree-sitter, not manual greps** — this repo has pervasive dual namespaces (virtual vs physical pageNo, screen vs page coords) that silently break features when mixed (see Two Columns v2).
- The user has repeatedly had to insist that agents use tree-sitter — **do not skip it**. If a task involves "map", "trace", "where is X called", "audit call-sites", use tree-sitter FIRST.
- Project must be registered before use; the server forgets the project between sessions (empty `list_projects_tool`).

Recommended flow: register → `analyze_project` → `get_symbols` / `get_ast` / `get_dependencies` → `find_usage` → `run_query` (advanced). Semantic questions tree-sitter cannot answer (which overload/namespace a name resolves to, every call-site of a shared type across files, compiler diagnostics for one TU): use the **Serena MCP** (clangd backend) — see §6b.
Warning: `tree-sitter_find_text` AVOID repo-wide on this large C++ tree with vendored subfolders (`mupdf/`, `ext/`) — risk MCP timeout (-32001). Scope with `file_pattern` or use targeted grep.

# 1. Overview

TumatraPDF is a fork of SumatraPDF (upstream baseline ~912ecf2, Aug 2026) — Windows C++ PDF reader, Win32 API. All fork features = direct patches in `sumatrapdf-src/src/` (`src/features/` aspirational, never existed). Own string/container types in `sumatrapdf-src/src/base/` (no STL).

## Informativo hierarchy (single source of truth)

| File                                                 | Role                                                                                                                                                                                                                                   | Audience     |
| ---------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- | ------------ |
| `AGENTS.md` (root)                                   | ONLY governing doc — rules for agents editing code. Wins ALL conflicts                                                                                                                                                                 | agents       |
| `README.md` (root)                                   | ONLY showcase — TumatraPDF features vs forked SumatraPDF                                                                                                                                                                               | users/kjk    |
| `BUILD.md` / `MERGE.md`                              | working docs: build, upstream sync                                                                                                                                                                                                     | agents       |
| `LOG.md` / `TODO.md`                                 | changelog (append-only, never rewrite) / active backlog                                                                                                                                                                                | agents       |
| `CHANGELOG.md` (root)                                | per-version public changelog (v1.0.x releases, Keep a Changelog style, release checklist)                                                                                                                                              | agents/users |
| `LICENSE` / `SECURITY.md` / `CONTRIBUTING.md` (root) | GitHub community-health files: GPL-3.0 (verbatim text), vuln reporting, contributor ground rules                                                                                                                                       | users        |
| `update.txt` (root)                                  | update metadata served to running apps (`Latest:` + download URLs) — bumped by the release workflow, do NOT hand-edit except the URL keys                                                                                              | agents       |
| `FLASHCARD_ALGORITHM.md` (root)                      | the official SuperMemo/SM-2 spec + our scheduler map + the completion plan                                                                                                                                                       | agents       |
| `Design_Guidelines.md` (root)                        | conventions + known traps distilled from sessions. **§6 / §6.2 = UI rules for Win32 dialogs, panels, toolbar, overlays — read before ANY visible UI change; §6.2 ends with the mandatory screenshot verification loop (dark + light)** | agents       |
| `DEBUG.md` (root)                                    | Win32 toolbar/UI debugging toolchain — win-automation + control pipe pattern for secondary toolbars (Arch Tools, Edit, Flashcard)                                                                                                      | agents       |
| `FLOW/*.dot`                                         | process maps only (never code architecture — §0b)                                                                                                                                                                                      | agents       |
| `TEMP/`                                              | deprecated informativos (gitignored)                                                                                                                                                                                                   | —            |
| `sumatrapdf-src/agents.md`, `sumatrapdf-src/docs/**` | upstream SumatraPDF reference, verbatim                                                                                                                                                                                                | upstream     |

Any other `.md` in subfolders = deprecated (→ `TEMP/`) or upstream reference. Root `AGENTS.md` overrides anything found in subfolders.

Use `tree-sitter` tools (§0b) to understand project structure.

# 2. Setup / Build / Test / Debug

Repo root has NO `cmd/` — all build/test commands run with workdir = `sumatrapdf-src/`. Details: BUILD.md.

```
Build:              bun cmd/build.ts                      → out/dbg64/TumatraPDF.exe (auto-deploys to ../Compiled/)
Test build:         bun cmd/build-test.ts
Unit tests:         bun cmd/run-unit-tests.ts -dbg        (or -rel / -asan)
Debug:              windbgx -Q -o -g out/dbg64/TumatraPDF.exe
```

VS command-line tools (`cl.exe`, `msbuild.exe`) must be in PATH. Fallback: `MSBuild.exe sumatrapdf-src\vs2022\TumatraPDF.sln /t:TumatraPDF /p:Configuration=Debug /p:Platform=x64 /m`.

## Debug Methods
Tools: `Tree-sitter`, `Lemma`, `Serena`, ...\FLOW\'.dot' files;
For complex debuggin wich cant be solved in two temptatives, do:
  0. Read: `Lemma session start`, `lemma memories`, '.md' and '.dot' files;
  1. create a \FLOW\DEBUG\`tool_debug`.dot;
  2. fill it with the whole tree of functions and symbols related;
  3. fill hipothesis from bug origin;
  4. keep files updated until bug is solved;
  5. document bug solving methods and session learnings for next agents;

# 3. Project Layout

```
TumatraPDF/                   # repo root
├── sumatrapdf-src/           # forked upstream tree
│   ├── src/                  # all source code (fork patches live here)
│   ├── src/base/             # custom string/helper/container types (Str, Vec, StrVec)
│   ├── ext/, mupdf/          # vendored deps (no clang-format)
│   ├── cmd/                  # bun build/codegen scripts
│   ├── tests/                # bun tests
│   └── docs/md/              # upstream documentation
├── Compiled/                 # deployed TumatraPDF.exe (gitignored)
├── FLOW/                     # process .dot maps
├── TEMP/                     # deprecated informativos (gitignored)
├── .tmp_compare/             # upstream baseline for merge diffs (gitignored)
└── *.md                      # root informativos (hierarchy §1)
```

# 4. C/C++ Code Conventions

## Include order in `.cpp` files (CRITICAL — wrong order = 300+ cascade errors)

1. `#include "base/Base.h"` — ALWAYS first (PCH)
2. Other `base/` headers (Crypto.h, File.h, etc.)
3. `wingui/` headers (UIModels.h, Layout.h, WinGui.h, etc.)
4. Project headers in dependency order: `Settings.h` → `DisplayMode.h` → `DocController.h` → `DocProperties.h` → `TreeModel.h` → `EngineBase.h` → `DisplayModel.h` → `mupdf/pdf.h` → `EngineMupdf.h`
5. Other project headers (SumatraPDF.h, MainWindow.h, WindowTab.h, etc.)
6. **The file's own header — ALWAYS LAST**

## Headers are NOT self-sufficient

- Headers rely on `.cpp` providing types via PCH
- `Commands.h` has NO include guard (generated raw `enum {}`) — NEVER include from another header

## String conventions

- `Str`/`WStr` = `{char*/wchar_t*, int len}` — not NUL-terminated by default
- String literals: use `StrL("...")`/`WStrL(L"...")` (compile-time length), not `Str("...")` (runtime strlen)
- `fmt("format", ...)` — type-safe formatter, returns `TempStr`. Pass `Str` objects for `%s`, not `.s`
- `logf`/`logfa` — format via `fmt()` then route through `log()`/`loga()`
- For C/Win32 APIs: `CStrTemp(Str)` → `char*`, `CWStrTemp(WStr)` → `WCHAR*` (NUL-terminated copy in temp arena)
- Prefer `len(x)` over `x.len` (uniform, works for all containers)

## Comments

- Prose function comments go in `.cpp` only, not `.h`
- Struct/class/enum/macro/constant comments stay in `.h`
- Example: declaration in `Foo.h` (no comment), definition in `Foo.cpp` (comment above)

# 5. Adding New Things

## New command

1. Add to `cmd/gen-commands.ts` (at end, before `CmdNone`)
2. `bun cmd/gen-code.ts` → regenerates `src/Commands.h` and `src/Commands.cpp`
3. Document in `docs/md/Commands.md`
4. Add to **New commands** list in next version section of `docs/md/Version-history.md`

## New cmd-line flag

1. Add to `cmd/gen-flags.ts`
2. `bun cmd/gen-code.ts` → regenerates `src/Flags.cpp`
3. Implement handling in `Flags.cpp`
4. Document in `docs/md/Command-line-arguments.md`
5. Add to **New command-line arguments** list in `docs/md/Version-history.md`

## New advanced setting

1. Add definition in `cmd/gen-settings.ts`
2. `bun cmd/gen-code.ts` → regenerates `src/Settings.h` and `src/Settings.cpp`

## Generated code warnings

- DocProp name maps (`// @gen-start docprop-*`), `gVirtKeysNum` (`// @gen-start virt-keys-num`): **don't hand-edit**. Edit data in `cmd/gen-code.ts`, run `bun cmd/gen-code.ts`.
- Embedded data: `.work/embedded.dat` packed by `bun cmd/pack-embedded.ts`. After editing manual sources, run `bun cmd/gen-docs.ts` before testing.

# 6. Testing

## Which tests to run

- Named issue fix → `bun tests/issue-<number>.ts`
- Change to tested code → grep `tests/` for related test, run that
- base/test_util work → `bun cmd/run-unit-tests.ts -dbg`
- Nothing covers it → manual check (`-for-testing`, screenshot). Don't run full suites.
- NEVER edit `tests/all.ts` to skip tests.

## Test file structure

- Script: `tests/issue-<number>.ts` (or `tests/issue-<number>-data/` for dirs)
- Export `async function testit(): Promise<void>` — THROWS on failure
- Standalone runner at end: `if (import.meta.main) { await runStandalone(testit); }`
- Shared helpers in `tests/util.ts` (`EXE`, `buildApp`, `runStandalone`, `cmdId`)
- Register in `tests/all.ts` (import `testit`, add to `tests` array)

## Ad-hoc tests

- Named `tests/ad-hoc-<name>.ts`, same structure as regular tests
- Do NOT register in `tests/all.ts`; register in `tests/before-release.ts`
- Run directly: `bun tests/ad-hoc-<name>.ts`

## Test guidelines

- Build same way as `cmd/build.ts` does (via `tests/util.ts`)
- Missing external tool (e.g. MiKTeX) → print message, skip, return normally
- Good test fails when fix is reverted
- GUI automation in Bun TypeScript (`tests/winapi.ts`, `tests/win-automation.ts`), not PowerShell
- Use `cmdId("CmdName")`, never hardcode numeric IDs
- Prefer `-dbg-control <named-pipe>` + `cmd/control.ts` over GUI automation
- Scratch files → `tests/tmp/` (gitignored) or `os.tmpdir()`
- Binary fixtures from source → commit source alongside (with regeneration instructions)
- Bug repro files → `C:\Users\kjk\OneDrive\!sumatra\bugs\bug-<no>*`
- A test NEVER opens a tracked repo file for writing: copy it into `sumatrapdf-src/tests/tmp/` first (`copyFixtureToTmp` in `tests/util.ts`)
- A test that creates annotations MUST copy the fixture and MUST NOT depend on a graceful quit (the modal "save changes?" prompt blocks the message loop) — drive the app through the control pipe and kill the process
- The fixture guard (`bun scripts/test-fixture-guard.ts -- <cmd>`) must pass; a tracked file modified by the test suite FAILS the build

# 6c. Verification standard — every implementation batch

## THE GATE COMMAND: `bun scripts/verify-batch.ts` (repo root)

- What it does: 6 bounded steps — changed-files report; encoding check (no BOM / UTF-16 / U+FFFD on changed text files); generated-file check (.vcxproj `<ClCompile Include=` count vs `main`, no invalid `...\\` path segment); clean build (`sumatrapdf-src/out` wiped, then `bun cmd/build-test.ts`); run each requested test with a bounded timeout (fail on non-zero exit OR on a silent SKIP of its main assertion); fixture guard (`test-fixture-guard.ts -- <test command>`); flow-map check (`flow-sync.ts`, report only, fail only on NEW dangling refs, no auto-stamp).
- How long: build ~10 s warm, up to 15 min cold; each test ≤ 5 min; whole gate ≤ ~30 min with build.
- A batch is NOT done until the gate is green. The agent MUST run it and paste its output into the handoff artifact. A batch that skips the gate is rejected by the architect.

## REQUIRED CHECKLIST (numbered; each with the concrete command/tool)

Derived from the 10 real regressions of the 2026-12-05/06 session (each lesson cited):

1. **Fail-before check on OLD code.** Run the test/probe against the pre-change base first — it must FAIL proving the subject is exercised; then confirm it PASSES with the fix. Catches lesson 3 (vacuous green: prewarm test skipped its assertion when budget was 0 → green without proving anything). A test that cannot exercise its subject must FAIL, never skip.
2. **No silent skip.** Every test asserts something; if it cannot reach its subject it exits non-zero (SKIP is a FAIL in the gate).
3. **Feature-isolation table for new UI / new state.** Before touching anything, write a table: which HWNDs / globals / settings you OWN, which existing surfaces you MUST NOT touch, and the coexistence assertion (e.g. "chapter label owns its own overlay HWND; must NOT read/write win->autoScroll.hwndEtaLabel"). Catches lesson 1 (flashcard chapter label hijacked the autoscroll ETA overlay HWND → ETA stopped working).
4. **Writer/reader table for new state (R2).** List EVERY writer and EVERY reader of each new invariant/state field/flag/cache, and whether each preserves the invariant. Catches happy-path-only invariants.
5. **Clean build + related tests + regression suites.** Wipe `sumatrapdf-src/out` (stale PCHs/objects caused a false "build ok"), run `bun cmd/build-test.ts`, then the related test and the full regression suite below. Catches lesson 5 (stale-object link passed only because out/ still had old objects).
6. **Encoding check.** No BOM / UTF-16 / U+FFFD / mojibake in any changed file — checked by the gate (`step 1`). Catches lesson 6 (PowerShell `>` wrote BOM/UTF-16 into sources twice, incl. a tracked test file). Never use PowerShell `>` for file content (AGENTS.md §0).
7. **Generated-file check.** Generated files only via `bun cmd/gen-code.ts` / premake regen — never hand-edited. When a `.vcxproj` changed, compare its `<ClCompile Include=` count against `git show main:<path>` (gate `step 2`) and fail if it DROPPED; also fail on any `...\\` path segment. Then build CLEAN. Catches lessons 4 (premake regen stripped fork sources: 246 vs 261) + 8 (hand-edited generated code drift).
8. **Fixture guard + no tracked file written by a test.** `bun scripts/test-fixture-guard.ts -- <test command>` must pass; a test never opens a tracked repo file for writing (copy to `tests/tmp/` first). Catches lesson 2b (partially committed nuget package) indirectly and the fixture-guard contract.
9. **Flow-map / doc sync when the process changed.** `bun scripts/flow-sync.ts --strip-lines --stamp --baseline`; report, do not auto-stamp in the gate (stamping is the author's job). Catches process drift.
10. **Artifact exists and was re-read against the files.** The handoff artifact must exist; its content re-read against the actual FILES before acceptance. Catches lesson 9 (agents claimed DONE with no artifact / fabricated artifact section).
11. **Pre-existing claim needs a base-run proof.** A test called "pre-existing" must be run against a clean base worktree and shown to fail identically. Catches lesson 7.

## REGRESSION SUITES (always run)

Concrete test files (names verified on disk 2026-12-07; gate reports any that do not exist instead of silently skipping):

- `sumatrapdf-src/tests/ad-hoc-fc-invariant-hermetic.ts`
- `sumatrapdf-src/tests/ad-hoc-tab-session.ts`
- `sumatrapdf-src/tests/ad-hoc-tab-session-e2e.ts`
- `sumatrapdf-src/tests/ad-hoc-tab-menu.ts`
- `sumatrapdf-src/tests/ad-hoc-update-dialog.ts`
- `sumatrapdf-src/tests/issue-tc2-annot-page.ts`
- `sumatrapdf-src/tests/ad-hoc-fc-toolbar.ts`
- `sumatrapdf-src/tests/ad-hoc-session-window-stats.ts`
- `sumatrapdf-src/tests/ad-hoc-fc-prewarm-cross-tab.ts`
- `sumatrapdf-src/tests/ad-hoc-fc-filter-session-docs.ts`
- `sumatrapdf-src/tests/ad-hoc-fc-chapter-label.ts`
- `sumatrapdf-src/tests/ad-hoc-save-existing-pdf.ts`

## ENFORCEMENT

- The handoff contract (§13b) requires the gate output pasted into the artifact; the architect's acceptance includes the gate result.
- CI runs the release dry-run (`.github/workflows/verify.yml`) on every push to `main` — proves the release path before a tag (catches lessons 2a/2b).
- A batch that skips the gate is rejected by the architect.

## Two-mode operation (iteration vs landing)

- ITERATION (while developing a batch):
  `bun scripts/verify-batch.ts --fast <the batch's related tests>` → must be green;
  this is what the agent pastes into the artifact during the loop. Skips the clean
  build and runs only the given tests (minutes, not tens of minutes).
- LANDING (the commit that lands the batch, and before a release):
  the FULL gate `bun scripts/verify-batch.ts` (clean build + the whole regression
  suite) → ONCE, not on every iteration → its output goes into the handoff artifact.
- The full gate runs once per landed batch; iterating uses --fast with the related
  tests only.


# 6b. Debug tooling inventory

(moved from README 2026-09-23; research 2026-08-16, paths relative to `sumatrapdf-src/`)

- **Build/run:** `cmd/build.ts` (vs2022\TumatraPDF.sln /t:TumatraPDF → `out/dbg64/TumatraPDF.exe`), `cmd/run.ts` (build + launch)
- **Runtime control:** `-dbg-control <pipe>` + `cmd/control.ts` — Test* commands (Ping/Quit/TestSearch/TestToc/TestToolbarButtons/TestAIChat)
- **UI automation:** `tests/winapi.ts`, `tests/win-automation.ts` — FFI win32, postMessage cross-process, `captureWindowToPng` (works occluded)
- **Flags:** `-for-testing -console -log -stress-test -bench -render -extract-text -set-color-range`
- **Static analysis:** `cmd/clang-tidy.ts`, `cmd/cppcheck.ts`, `cmd/analyze.ts` (MSVC `/analyze` sweep → `out/analyze/{msvc-analyze.log,warnings-summary.txt}`). CI: root `.github/workflows/codeql.yml` (CodeQL c-cpp, push/PR/weekly, advisory) + `static-analysis.yml` (weekly MSVC `/analyze`, artifacts only, never fails). The workflows under `sumatrapdf-src/.github/` are INERT — repo root is TumatraPDF. Details: BUILD.md § Static analysis
- **Semantic navigation:** `bun cmd/gen-compile-commands.ts` → `compile_commands.json` (gitignored; MUST live in `sumatrapdf-src/` — `compile_flags.txt` there shadows a root-level DB), then `clangd --check=<file>` for diagnostics, or the **Serena MCP** (clangd backend, `--project` = `sumatrapdf-src`; tools `find_symbol`, `find_referencing_symbols`, `get_symbols_overview`, `get_diagnostics_for_file`). Use for semantic questions tree-sitter can't answer (which overload/namespace, all call-sites of a shared type); keep tree-sitter for structure/AST. Details: BUILD.md § Semantic navigation
- **Serena on THIS tree (s36-s recipe — verified working)**: unscoped `find_symbol` parses all 282 TUs → 240s MCP timeout. ALWAYS pass `relative_path` (scoped search); warm up with `get_symbols_overview` on one file first. `.serena/project.yml` is tuned: `ls_workspace_folders: ["./src"]` + `ignored_paths` for `mupdf/ext/out/.vs/packages/tests-tmp/.work` (clangd still reads vendored headers via `-I`). Working calls: overview / scoped find_symbol / find_referencing_symbols (cross-file) / diagnostics (`{}` = clean parse).
- **Build-time profiling:** `cmd/build-times.ts` ranks the slowest TUs by cl front-end/back-end time (parses `CL.command.1.tlog`, re-runs each TU with `/Bt+`), writes `out/build-times.txt`. s36-v baseline: compile is 36 s / 238 TUs (slowest 2.14 s, PCH effective), edit-build-test loop ~10 s — no optimization needed.
- **Logging:** `SumatraLog.h/.cpp` auto-log → `%LOCALAPPDATA%\SumatraPDF\<hash>\sumatra-log.txt`, rotation >5MB; tags `[fc]` `[arch]` `[autoscroll]` `[md]` `[webview]`

**Known issues (fix when touched):**

- `cmd/build-asan.ts` references `SumatraPDF.sln`/`SumatraPDF-static` — ASan pipeline broken
- `.vscode/launch.json`/`tasks.json` target `SumatraPDF-dll.exe`/`SumatraPDF.sln` — no F5 debug in VS Code
- `-dbg-control` lacks commands for custom feature state (crop rect, trim, autoscroll ETA, contrast/invert)

**premake TRAP (FIXED s36-w):** `bin/premake5.exe vs2022` regenerates `vs2022/*.vcxproj` — the fork sources are now listed in `premake5.files.lua` (`sumatrapdf_files()`) and the asan `/DEPENDENTLOADFLAG:0xA00` exception is encoded in `premake5.lua` (beta8 ignores `not` filters — use positive platform lists), so a regen no longer strips fork sources or breaks ASan startup. After a regen, delete stale PCHs (`out/<cfg>/obj/**/*.pch`) — they cause one-time `C1853` errors. If upstream premake5.lua/files.lua change in a MERGE, re-run the coverage check (vcxproj vs lua patterns) before regenerating.

# 7. Windows Shell Safety

The Bash tool runs under Git Bash (MSYS2), **not** cmd.exe:

- NEVER: `2>nul` → `2>/dev/null`
- NEVER: `rmdir /s /q` → `rm -rf`
- NEVER: `del` → `rm`
- NEVER: `dir` → `ls`
- NEVER: `&&` → `;` or `cmd1; if ($?) { cmd2 }`
- Windows-native commands: wrap in `cmd /c "..."`
- Always use Unix-style commands and paths

# 8. File Editing & Formatting

- C/C++ files under `src/`: run `clang-format` after edits, before build
- Do NOT clang-format vendored code (`mupdf/`, `ext/`)
- TS/JS/JSON/MD files: `bunx prettier --write <files>`
  - Settings: `.prettierrc.json` (printWidth 120, endOfLine lf)
  - Format only files you touched (most `cmd/`/`tests/` predate config)

# 9. Commit & PR Conventions

- Issue fix commits: first line ends with `(fixes #<issue-no>)`
- AI-assisted commits: append `prompt: <concise user prompt>` at very end
- Version history (`docs/md/Version-history.md`):
  - Features/behavior changes in prose (mention menus, shortcuts, user-visible effects)
  - NO bug fixes (commit message + GitHub issue records them)
  - Consolidated **New commands** and **New command-line arguments** lists at end of version section

# 10. Safety & Permissions

- Auto-build on edit: YES (use `cmd/build-test.ts` or `cmd/build.ts`)
- Auto-test after fix: YES (run related test only, not full suite)
- Auto-commit: NEVER
- Auto-push: NEVER
- Edit vendored code (`ext/`, `mupdf/`): minimal, match local style, no clang-format
- Edit generated code (`Commands.h`, `Settings.h`, `Flags.cpp`): NO — edit gen scripts and re-run
- Edit `.work/` artifacts: only via build scripts
- Git checkpoint before major changes: YES

# 11. LOG.md Conventions

LOG.md uses [Keep a Changelog](https://keepachangelog.com/en/1.1.0/) format. Actual entry style in this repo: `## YYYY-MM-DD (sN) — Short Title` with `### Fixed/Added/Changed/Verified/Notes` (no `[Unreleased]` section — history only, newest first).

- Header: `## YYYY-MM-DD (sN) — Short Title`
- Categories: Fixed, Added, Changed, Verified, Removed, Notes
- Concise bullets, describe WHY, reference commits when relevant
- Update at end of sessions, before checkpoints, when starting/stopping feature branches
- Language: English + caveman (§13) — always

# 12. Project Learnings

_Living document — append patterns/gotchas discovered during development._

- **2026-09-14**: `#include "DisplayModel.h"` alone causes 49 cascade errors. Use `#include "DocController.h"` + `win->ctrl->CurrentPageNo()` when only pageNo is needed.
- **2026-09-14**: Use `str::Builder sb;` (not `StrBuilder`), `sb.AppendChar(';')` member function, `sb.TakeStr()` returns Str.
- **2026-09-14**: Nested structs need full qualification: `MainWindow::ArchToolsState::ArchScaleState`.
- **2026-09-12**: `Commands_Flashcard.cpp` requires exact include order: Settings.h → DocController.h → DocProperties.h → TreeModel.h → EngineBase.h → DisplayModel.h → EngineMupdf.h. Missing TreeModel.h before EngineBase.h causes 30+ cascade errors.
- **2026-09-12**: `AddUniquePageNo` is static in SumatraPDF.cpp — must reimplement locally if needed.
- **2026-10-09**: `Commands_ArchTools.cpp` needs the same chain as Commands_Flashcard.cpp (DocController → DocProperties → TreeModel → EngineBase → DisplayModel) to touch DisplayModel members (`viewportCropV2Enabled` etc.) — C2027 otherwise.
- **2026-10-09**: `tests/winapi.ts` `getClientRect` returns `{left,top,right,bottom}` — NOT dx/dy; `.dx` → NaN → `packCoords` masks to 0 → synthetic clicks land at (0,0).
- **2026-10-16 (D8 audit, recurring bug family)**: **coordinate-space mismatch** is a recurring bug class here. Convention — which space each API speaks:
  - `DisplayModel::CvtToScreen/CvtFromScreen`: PAGE coords ↔ CANVAS-CLIENT coords (includes scroll+zoom). Heaviest users: Canvas.cpp (~43 calls), DisplayModel.cpp (~26), Selection, Commands_Edit, ReadAloudHighlight, SearchAndDDE.
  - `VirtWnd` tree: `ev.pt` (after `BubbleMouse`, VirtWnd.cpp:595) and `OnSetCursor(Point)`/`GetTooltipTemp(Point)` args are **LOCAL to the target's bounds**; `ptWindow` and `ctx.bounds`/`VirtWnd::bounds` are **ROOT-relative**. Rects computed in `Paint` from `ctx.bounds` are root-space → hit-test with `pt + bounds.{x,y}` (the canonical local→root bridge; see HomeStatsWnd OnMouseUp/Move/SetCursor). Trim precedent: same class (page/viewport Y mixing), R4 unified 3 drag-line math copies → `TrimComputeLineInfoForPage`.
  - E2E posted coords may arrive DPI-virtualized ×1.25 (non-deterministic) — verify with page-top-border invariants, not assumed raw pixels.
  - RULE: before any hit-test, name the space of BOTH operands out loud (local / root / client / page). Mixed = bug.
- **2026-10-18 (flashcard multi-page grouping)**: a PDF annotation cannot live on two pages, so ANY "one logical thing spanning pages" must be stored as N annotations + an in-file grouping key. Convention used for cross-page clozes: a shared token in the annotation AUTHOR (`TumatraPDF-Flashcard#%08X`, via `pdf_set_annot_author` = MuPDF `/T`, which survives save; other keys are not guaranteed to be written back). Do NOT put such a token in the annotation CONTENT: `RebuildCommentsFromAnnotationsInner` (EngineMupdf.cpp) turns any annot with non-empty contents into a page tooltip/comment. **TRAP**: identity checks on our annotations must use `str::StartsWith(Author(a), StrL("TumatraPDF-Flashcard"))`, never `str::Eq` — exact equality silently drops tagged annots (hit Canvas.cpp ctrl+click→List panel and the EditAnnotations filter that hides flashcard annots). Grouped cards: `Flashcard::extraPages` (secondary pages); primary page fields (`pageNo/bounds/rects`) stay the lowest page so nav/key/sort keep working.

- **2026-11-04**: `MenuItemFromPoint` returns the item POSITION (0-based), never a command id — convert with `GetMenuItemID`. Burned 4 right-click rounds (s36-cg..s36-cl); pattern in Design_Guidelines §6 menus.
- **2026-11-14 (s64-R9s)**: `TB_GETBUTTONINFOW`/`TB_GETBUTTONINFO` return the button INDEX on success and -1 on failure — a truthy test silently skips button index 0 (the first text button of a toolbar: Edit "+Text" stayed truncated). Use `TbGetButtonInfo(...) >= 0` / `< 0`; never `TB_GETBUTTONINFO` raw (ANSI message with a wide struct fails silently). Same class: explicit `cx` on BTNS_SHOWTEXT never survives comctl (re-derived from the STRING every layout pass) — bake the pad as leading SPACES in the label (Autoscroll/Study precedent), draw paths trim them, and keep the rewrite idempotent (no TBIF_TEXT re-send when already padded).
- **2026-11-04**: scratch GUI probes (`tests/snap-*.ts`, `tests/diag-*.ts`, `err.txt`) must live under `tests/tmp/` (gitignored) — never commit or leave untracked in `tests/`; clean at round end.

# 13. Informativos: English + Caveman (MANDATORY)

All project informativos (`README.md`, `LOG.md`, `TODO.md`, `BUILD.md`, `MERGE.md`, `FLOW/*.dot`, `FLASHCARD_ALGORITHM.md`) are written in **English, caveman-compressed — always**. No Portuguese in new content; translate PT on sight.

- Caveman: drop articles/filler/hedging, fragments OK. Preserve EXACTLY: code blocks, inline code, paths, commands, IDs, numbers, table layout, headings.
- TODO unfinished sections (`[ ]`, pending, awaiting-validation, future plans): translate only, NEVER compress. Done sections (`[x]`/`✅`/COMPLETE/resolved): translate + compress.
- Keep `FASE` (not PHASE) as phase identifier — matches LOG.md history.
- `FLOW/*.dot` = process maps only. Never hand-maintain code-architecture `.dot` — use tree-sitter (§0b).
  - References inside maps are checked: `bun scripts/flow-sync.ts` (CI `.github/workflows/flow-sync.yml`). It extracts file refs and symbols from every `FLOW/*.dot` (not `FLOW/DEBUG/`) and fails when a NEW one no longer exists. `FLOW/.sync-baseline.json` holds the pre-existing debt (ratchet — it may only shrink); `FLOW/.sync-allow.txt` holds intentional external names (Win32/WebView2 APIs, tools). After editing a map: `--stamp` (review date + hash of the referenced code) and `--baseline`. Never add line numbers (`Foo.cpp:338`) to labels — they rot; use `--strip-lines`. Repair queue: `FLOW/REPAIR-PLAN.md`.
- Deprecated informativos live in `TEMP/` (gitignored): `FLASHCARD_IMPLEMENTATION_PLAN.md`, `docs/TumatraPDF2/PLAN.md` (TumatraPDF2 discontinued), `sumatrapdf-src/LOG.md`, `sumatrapdf-src/readme.md`, `diff_sumatra.txt` — reference only, never extend.
- `README.es.md` = Spanish translation of `README.md` (user-facing, NOT caveman; neutral Spanish, no voseo). Exempt from the English rule — it mirrors the English text.
  - Tool/feature names NEVER translated (`Autoscroll`, `Trim`, `Hold`, `Study`, `List`, `Filter`, `Import`, `Session`, `Profile Sync`, `Arch Tools`, `Edit mode`, `Capture tool`, ...): the app UI has no Spanish localization. Translate only prose/instructions.
  - Every `README.md` edit invalidates the translation. Sync check: `bun scripts/readme-sync.ts` (exit 1 = drift); after updating the translation run `bun scripts/readme-sync.ts --update` to refresh the `<!-- readme-sync: source-blob=... -->` token + date line. CI: `.github/workflows/readme-sync.yml`. Pre-release: item in `TODO.md` § Release gate.

# 13b. Agent handoff contract (mandatory)

R1 acceptance table (mandatory). Brief enumerates acceptance criteria as numbered list. Report contains ONE ROW PER CRITERION: `criterion | how verified (command, or file:line read) | result | evidence`. Criterion with no row = NOT done — say so explicitly. No prose substitute for table.

R2 second question (mandatory, each new invariant/state field/flag/cache). List EVERY writer and EVERY reader of that state; state for each whether it preserves the invariant. Table: `path (file:line) | preserves invariant? yes/no | fix if no`. Catches happy-path-only invariant (defect: happy path sorted vector, early-return path did not → binary search missed states, duplicate key in JSON).

R3 "verified" = a command. Verification claim quotes command + output, or exact file:line + decisive code. Prose ("verified", "works", "it should") is not verification. Unchecked → explicit `NOT VERIFIED` block: what, why, what needed.

R4 Lemma is the handoff channel. Before reporting, agent writes ONE Lemma memory fragment (project `tumatrapdf`) containing: claim, evidence (file:line + decisive snippet), checks performed with output, R2 table, acceptance table, NOT VERIFIED list. Report then contains fragment id + at most 8 lines. Architect reads FRAGMENT not transcript — fragment self-contained; writing it IS part of verification. Format `## Title\n### Context\n...\n### Content\n...`, bullets, 30-2000 chars, ENGLISH. `memory_add({fragment})` → `{success:true,id:"<id>"}`; `guide_distill({memory_id:"<id>", guide:"verifying subagent work", category:"dev-tool"})` (param `memory_id` singular, not `source_memory_ids`; creates guide if missing); verify `guide_get({guide:"verifying subagent work"})` count>=1. §14 line added pointing to R4 — fragment IS the handoff.

R5 check fails before fix. For every fix that can fail, agent produces a check that FAILS on old code and PASSES on new (test, script, or deliberate break reverted after, FAIL output pasted). "Compiles" is not that check. If impossible → NOT VERIFIED block + manual procedure user runs.

R6 cost claims checked, not assumed. Complexity/performance claim checked against implementing code, exact numbers quoted ("O(C log C)" false for insertion sort). If wrong, fix claim in code comment AND commit message AND LOG entry (LOG entry states real complexity).

R7 architect verifies a sample. Architect personally verifies, in artifact (never report), every claim about: (a) data loss/corruption, (b) versions/migrations, (c) rarely executed path, (d) cost/complexity claim. Agent marks these in acceptance table.

Repo specifics: `FLOW/*.dot` + `scripts/flow-sync.ts`; `tests/` conventions (`cmdId()` not hardcoded ids); `bun cmd/gen-code.ts` for generated files; English+caveman doc text (§13).

# 14. Lemma memory lifecycle (MANDATORY)

- Every new session: lemma `session_start({task_type, technologies, initial_approach})` FIRST → loads relevant guides + preloaded memories
- Handoff: fragment IS the handoff — write ONE Lemma fragment before reporting per §13b R4; report contains fragment id + at most 8 lines; architect reads fragment not transcript.
- Before act: `memory_read`, query = keywords in English
- After finish: `memory_add` fragment `## Title\n### Context\n...\n### Content\n...`, 30-2000 chars, ENGLISH + `session_end({outcome, final_approach, lessons})`
- Never ask permission to save. Store fragments in ENGLISH for searchability.
- Details: `prompts/mcp-shared.md` §Lemma

# 15. context7 MCP (documentation lookup)

- Use when: asking about any library / framework / SDK / API / CLI tool / cloud service — even well-known ones (training data may be outdated, no recent changes)
- Do NOT use for: refactoring, writing scripts from scratch, debugging business logic, code review, general programming concepts
- Step 1: `resolve-library-id({libraryName, query})` → library name + full user query → pick best match (name similarity, benchmark score, version specificity, official source over community fork)
- Step 2: `query-docs({libraryId, query, language?})` → selected library ID + specific topic → up-to-date docs + code snippets
- Incorporate retrieved info into response; official sources first
- Details: `mcp_instructions` context7 server description

# 16. sequentialthinking MCP (structured reasoning)

- Tool: `sequentialthinking({thought, nextThoughtNeeded, thoughtNumber, totalThoughts, isRevision?, revisesThought?, branchFromThought?, branchId?, needsMoreThoughts?})`
- Use when: multi-step dependent tasks, debugging root cause, architecture planning, any task too complex for single-shot reasoning
- Workflow:
  1. thoughtNumber=1, totalThoughts=estimated, nextThoughtNeeded=true
  2. increment thoughtNumber per step
  3. nextThoughtNeeded=false on final step
  4. isRevision/revisesThought to correct earlier step
  5. branchFromThought/branchId to explore alternatives
- Does NOT execute code — only structures reasoning before action
- `arquiteto` agent has `sequentialthinking_*` enabled
- Details: `mcp_instructions` sequentialthinking server description