#include "ClaudeReaderHooks.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <Epub.h>
#include <HalStorage.h>

#include "ClaudeNotes.h"
#include "ClaudeSettings.h"

namespace forkclaude {

namespace {
bool askAvailable = false;
std::string notesFile;
}  // namespace

void setReaderBook(const Epub& epub) {
  askAvailable = !epub.isProtected() && loadSettings().enabled;
  notesFile = notesPath(epub.getTitle(), epub.getAuthor());
}

bool readerAskAvailable() { return askAvailable; }

bool readerHasNotes() { return !notesFile.empty() && Storage.exists(notesFile.c_str()); }

const std::string& readerNotesPath() { return notesFile; }

}  // namespace forkclaude

#endif
