#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <string>

class Epub;

// What the reader's menu and selection hooks need to know about the open book.
namespace forkclaude {

// Called by the reader once its book has loaded.
void setReaderBook(const Epub& epub);
// Ask Claude is switched on and the book is not protected (spec AC-24).
bool readerAskAvailable();
// The open book has a Claude notes file (spec AC-41).
bool readerHasNotes();
const std::string& readerNotesPath();

}  // namespace forkclaude

#endif
