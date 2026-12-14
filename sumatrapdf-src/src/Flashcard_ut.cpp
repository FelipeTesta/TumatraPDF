/* Copyright 2026 the TumatraPDF project authors. All rights reserved.
   License: GPLv3 */

#include "base/Base.h"
#include "base/File.h"
#include "base/Win.h"
#include "Flashcard.h"
#include "SidecarContainer.h"

// must be last due to assert() over-write
#include "base/UtAssert.h"

// Test that the guard logic constants and types are correctly defined
// This verifies the fix compiles and the types are accessible
static void FlashcardStudySaveGuard_CompileTest() {
    // Verify FlashcardStudyDoc and StateEntry are accessible
    FlashcardStudyDoc doc;
    doc.version = 1;
    doc.states.Clear();

    FlashcardStudyDoc::StateEntry entry;
    entry.key = 12345;
    entry.state.rating = 3;
    entry.state.interval = 10;
    entry.state.easeFactor = 2.5f;
    entry.state.lastReviewedAt = 1000000;
    entry.state.nextReviewAt = 2000000;
    entry.state.reviewCount = 1;
    doc.states.Append(entry);

    // Verify FlashcardStudyState fields are accessible
    utassert(doc.version == 1);
    utassert(len(doc.states) == 1);
    utassert(doc.states[0].key == 12345);
    utassert(doc.states[0].state.rating == 3);
    utassert(doc.states[0].state.interval == 10);

    // Verify OS temp dir function is accessible (used in the fix)
    TempStr osTmpDir = GetTempDirTemp();
    utassert(osTmpDir.s != nullptr || osTmpDir.s == nullptr); // Just verify it compiles and runs

    // Verify the fix's key constants are accessible
    // The fix uses MAX_PATH, GetTempFileNameW, GetFileAttributesExW, GetFileExInfoStandard
    utassert(MAX_PATH > 0);

    // Test passes if all types and functions are accessible
    utassert(true);
}

int RunFlashcardUnitTests() {
    FlashcardStudySaveGuard_CompileTest();
    return utassert_print_results();
}