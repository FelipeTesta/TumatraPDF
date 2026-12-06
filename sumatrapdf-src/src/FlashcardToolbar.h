#ifndef FLASHCARD_TOOLBAR_H
#define FLASHCARD_TOOLBAR_H

// Test surface for the flashcard Study Filter dialog (G6). Defined in FlashcardToolbar.cpp.
// Types (Vec, Str) are provided by the .cpp's PCH (base/Base.h) before this header is included.
void FlashcardFilterDialogGetState(Vec<Str>& out);
bool FlashcardFilterDialogToggleDoc(int idx);
bool FlashcardFilterDialogSetSessionStudy(bool on);

#endif
