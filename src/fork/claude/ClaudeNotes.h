#pragma once

#include <cstddef>
#include <string>
#include <vector>

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

namespace forkclaude {

struct NoteExchange {
  std::string question;
  std::string answer;
};

// /Claude Notes/<Title> - <Author>.md, with characters FAT cannot store replaced.
std::string notesPath(const std::string& title, const std::string& author);

// Appends one section in the spec AC-40 format. `passage` may be empty.
bool appendNotes(const std::string& path, const std::string& chapter, int percent, const std::string& passage,
                 const std::vector<NoteExchange>& exchanges);

// Reads the end of the notes file, at most `maxBytes`, starting on a line.
bool readNotesTail(const std::string& path, size_t maxBytes, std::string& out);

}  // namespace forkclaude

#endif
