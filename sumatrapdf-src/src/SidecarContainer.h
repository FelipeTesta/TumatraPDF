#ifndef SidecarContainer_h
#define SidecarContainer_h

// Single-file .tmt container holding all history sidecars under the per-user
// data root (install + portable share one container). Phase 1: verbatim
// entries, no compression. Loose sidecars are kept as read fallback.
//
// Types (Vec, Str, TempStr, u8) are provided by the including .cpp via the
// base/Base.h precompiled header — this header intentionally does NOT
// include base/Base.h (see AGENTS.md §4).

namespace sidecar {

TempStr SidecarContainerPathTemp();
bool SidecarRead(const char* name, Vec<u8>& out);
// raw container-entry read: NO loose-fallback / P3 staleness preemption — used
// when the caller wants to compare the container's own bytes as a candidate
bool SidecarReadRaw(const char* name, Vec<u8>& out);
bool SidecarWrite(const char* name, const u8* data, size_t len);
bool SidecarExists(const char* name);
int SidecarMigrateLegacy();

// Per-ENTRY modification time from the LzSA container header (the honest
// "when was this entry written"). Returns false (out zeroed) when the
// container or the entry is absent/unparseable.
bool SidecarEntryModifiedTime(const char* name, FILETIME* out);
// ONE decision helper for "which copy of the profile is authoritative":
// true = the container's profile/tumatraPDF-data_1.json entry, false = the
// loose profile file. Uses the ENTRY mtime, NOT the container FILE mtime
// (any entry write bumps the file mtime, which made stale entries win).
// Container wins ties; absent entry => loose wins.
bool SidecarProfileEntryWins();

} // namespace sidecar

#endif
