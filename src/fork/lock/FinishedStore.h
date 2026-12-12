#pragma once

#include <cstdint>
#include <string>

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

// Mark as Finished (docs/fork/, spec section 5). Finished books are listed in
// /.crosspoint/finished.txt, keyed by document ID, outside the book caches so
// clearing them keeps the marks (spec MF-3). The Reading Lock keeps its own
// copy of the flag for slot books in NVS.
namespace forkfinish {

// KOReader partial-MD5 document ID; empty when the file cannot be read.
std::string documentId(const std::string& path);

bool isFinished(const std::string& docId);
// Records the book and tells the Reading Lock (spec MF-1, MF-2).
bool markFinished(const std::string& path);
// Refused for a slot book while a lock is active (spec MF-1).
bool unreadAllowed(const std::string& path);
bool markUnread(const std::string& path);
// Either of the above, logging a failure.
bool applyMark(const std::string& path, bool finished);

// Library marker (spec MF-4): matches the file name, so rows need no hashing;
// a renamed file loses its marker, and files sharing a name share it.
// Lookups use memory only; call preload() before the library opens its index.
void preload();
bool looksFinished(const std::string& pathOrName);

// End of book reached (spec MF-2). Main task.
void onEndOfBook(const std::string& path);

// Reader menu entry for the open book (spec MF-1).
enum class ReaderEntry : uint8_t { None, MarkFinished, MarkUnread };
void setReaderBook(const std::string& path);
ReaderEntry readerEntry();

}  // namespace forkfinish

#endif
