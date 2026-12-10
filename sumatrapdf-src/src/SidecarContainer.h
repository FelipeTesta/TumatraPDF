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
bool SidecarWrite(const char* name, const u8* data, size_t len);
bool SidecarExists(const char* name);
int SidecarMigrateLegacy();

} // namespace sidecar

#endif
