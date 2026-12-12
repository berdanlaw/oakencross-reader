#include "FinishedStore.h"

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <HalStorage.h>
#include <KOReaderDocumentId.h>
#include <Logging.h>

#include <mutex>
#include <string_view>

#include "ReadingLock.h"

namespace forkfinish {

namespace {

// One line per book: "<document ID>\t<file name>\n". The file name only
// serves the library marker; the document ID is the identity.
constexpr char STORE_PATH[] = "/.crosspoint/finished.txt";
constexpr char TEMP_PATH[] = "/.crosspoint/finished.tmp";
constexpr size_t STORE_CAP = 256 * 1024;  // about 3,000 books

// Library rows are built on the render task; marks change on the main task.
std::mutex storeMutex;
std::string text;  // the whole file; reaches PSRAM once it passes 4 KB
bool loaded = false;

std::string readerPath;
std::string readerDocId;  // of readerPath, computed on first use

std::string_view fileName(const std::string& pathOrName) {
  const std::string_view view(pathOrName);
  const size_t slash = view.rfind('/');
  return slash == std::string_view::npos ? view : view.substr(slash + 1);
}

// A file that exists but cannot be read leaves the store unloaded, so a
// later write cannot replace it with a partial list.
bool ensureLoaded() {
  if (loaded) return true;
  if (!Storage.exists(STORE_PATH)) {
    text.clear();
    loaded = true;
    return true;
  }
  size_t size = 0;
  {
    HalFile file;
    if (!Storage.openFileForRead("FINISH", STORE_PATH, file)) {
      LOG_ERR("FINISH", "cannot open %s", STORE_PATH);
      return false;
    }
    size = file.fileSize();
  }
  std::string content;
  if (size == 0) {
    loaded = true;  // an empty file is an empty list
  } else if (size <= STORE_CAP && Storage.readFileToString("FINISH", STORE_PATH, STORE_CAP, content)) {
    loaded = true;
  } else {
    LOG_ERR("FINISH", "cannot read %s (%u bytes)", STORE_PATH, static_cast<unsigned>(size));
    return false;
  }
  text = std::move(content);
  return true;
}

size_t findLine(const std::string& docId) {
  const std::string needle = docId + "\t";
  for (size_t pos = text.find(needle); pos != std::string::npos; pos = text.find(needle, pos + 1)) {
    if (pos == 0 || text[pos - 1] == '\n') return pos;
  }
  return std::string::npos;
}

bool save() {
  Storage.ensureDirectoryExists("/.crosspoint");
  if (text.empty()) return !Storage.exists(STORE_PATH) || Storage.remove(STORE_PATH);
  {
    HalFile file;
    if (!Storage.openFileForWrite("FINISH", TEMP_PATH, file)) return false;
    if (file.write(text.data(), text.size()) != text.size()) {
      file.close();
      Storage.remove(TEMP_PATH);
      return false;
    }
    file.close();
  }
  return Storage.replaceFile(TEMP_PATH, STORE_PATH);
}

bool unreadAllowedFor(const std::string& docId) {
  if (!forklock::hidesOtherBooks()) return true;
  return !forklock::isDamaged() && !forklock::isSlotBook(docId);
}

}  // namespace

std::string documentId(const std::string& path) { return KOReaderDocumentId::calculate(path); }

bool isFinished(const std::string& docId) {
  if (docId.empty()) return false;
  std::lock_guard<std::mutex> guard(storeMutex);
  return ensureLoaded() && findLine(docId) != std::string::npos;
}

bool markFinished(const std::string& path) {
  const std::string docId = documentId(path);
  if (docId.empty()) return false;
  // The lock first: its flag lives in NVS and must not depend on the card
  // (spec RL-40, RL-42).
  forklock::noteFinished(docId);
  std::lock_guard<std::mutex> guard(storeMutex);
  if (!ensureLoaded()) return false;
  const std::string line = docId + "\t" + std::string(fileName(path)) + "\n";
  const size_t pos = findLine(docId);
  // Already listed: only a renamed file needs its name updated (spec MF-4).
  size_t oldLength = 0;
  if (pos != std::string::npos) {
    const size_t end = text.find('\n', pos);  // a hand-edited last line may lack one
    oldLength = (end == std::string::npos ? text.size() : end + 1) - pos;
  }
  if (pos != std::string::npos && text.compare(pos, oldLength, line) == 0) return true;
  if (text.size() - oldLength + line.size() > STORE_CAP) {
    LOG_ERR("FINISH", "%s is full", STORE_PATH);
    return false;
  }
  if (pos == std::string::npos) {
    text += line;
  } else {
    text.replace(pos, oldLength, line);
  }
  if (!save()) {
    LOG_ERR("FINISH", "cannot save %s", STORE_PATH);
    loaded = false;  // reread the file next time
    return false;
  }
  return true;
}

bool unreadAllowed(const std::string& path) { return unreadAllowedFor(documentId(path)); }

bool markUnread(const std::string& path) {
  const std::string docId = documentId(path);
  if (docId.empty() || !unreadAllowedFor(docId)) return false;
  std::lock_guard<std::mutex> guard(storeMutex);
  if (!ensureLoaded()) return false;
  bool removed = false;
  for (size_t pos = findLine(docId); pos != std::string::npos; pos = findLine(docId)) {
    const size_t end = text.find('\n', pos);
    text.erase(pos, end == std::string::npos ? std::string::npos : end - pos + 1);
    removed = true;
  }
  if (removed && !save()) {
    LOG_ERR("FINISH", "cannot save %s", STORE_PATH);
    loaded = false;
    return false;
  }
  return true;
}

bool applyMark(const std::string& path, const bool finished) {
  const bool ok = finished ? markFinished(path) : markUnread(path);
  if (!ok) LOG_ERR("FINISH", "cannot mark %s %s", path.c_str(), finished ? "finished" : "unread");
  return ok;
}

void preload() {
  std::lock_guard<std::mutex> guard(storeMutex);
  ensureLoaded();
}

bool looksFinished(const std::string& pathOrName) {
  const std::string_view name = fileName(pathOrName);
  if (name.empty()) return false;
  std::lock_guard<std::mutex> guard(storeMutex);
  if (!loaded) return false;  // no card access here: callers may run on the render task
  const std::string_view all(text);
  for (size_t pos = all.find(name); pos != std::string_view::npos; pos = all.find(name, pos + 1)) {
    const size_t end = pos + name.size();
    if (pos > 0 && all[pos - 1] == '\t' && end < all.size() && all[end] == '\n') return true;
  }
  return false;
}

void onEndOfBook(const std::string& path) { applyMark(path, true); }

void setReaderBook(const std::string& path) {
  readerPath = path;
  readerDocId.clear();
}

ReaderEntry readerEntry() {
  if (readerPath.empty()) return ReaderEntry::None;
  if (readerDocId.empty()) readerDocId = documentId(readerPath);
  // A locked book follows its slot's flag: it may have been finished before
  // the lock, and while locked it cannot be marked unread (spec MF-1).
  bool slotDone = false;
  if (forklock::slotFinished(readerDocId, slotDone)) {
    return slotDone ? ReaderEntry::None : ReaderEntry::MarkFinished;
  }
  if (!isFinished(readerDocId)) return ReaderEntry::MarkFinished;
  return unreadAllowedFor(readerDocId) ? ReaderEntry::MarkUnread : ReaderEntry::None;
}

}  // namespace forkfinish

#endif
