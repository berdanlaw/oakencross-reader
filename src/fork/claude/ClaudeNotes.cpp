#include "ClaudeNotes.h"

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <HalStorage.h>
#include <Logging.h>
#include <TrustedTime.h>

#include <cstring>
#include <ctime>

namespace forkclaude {

namespace {

constexpr char NOTES_DIR[] = "/Claude Notes";
constexpr size_t NAME_CAP = 120;

void appendSafe(std::string& out, const std::string& text) {
  for (const char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    out.push_back(u < 0x20 || strchr("\\/:*?\"<>|", c) ? '_' : c);
  }
}

// Every line of `text`, each starting with `prefix`.
void appendQuoted(std::string& out, const std::string& text, const char* prefix) {
  size_t start = 0;
  while (start <= text.size()) {
    const size_t end = text.find('\n', start);
    out += prefix;
    out.append(text, start, (end == std::string::npos ? text.size() : end) - start);
    out += '\n';
    if (end == std::string::npos) break;
    start = end + 1;
  }
}

}  // namespace

std::string notesPath(const std::string& title, const std::string& author) {
  std::string name;
  appendSafe(name, title.empty() ? std::string("Untitled") : title);
  if (!author.empty()) {
    name += " - ";
    appendSafe(name, author);
  }
  if (name.size() > NAME_CAP) {
    size_t cut = NAME_CAP;
    while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) cut--;
    name.resize(cut);
  }
  while (!name.empty() && (name.back() == ' ' || name.back() == '.')) name.pop_back();
  return std::string(NOTES_DIR) + "/" + name + ".md";
}

bool appendNotes(const std::string& path, const std::string& chapter, const int percent, const std::string& passage,
                 const std::vector<NoteExchange>& exchanges) {
  if (exchanges.empty()) return true;
  char stamp[32] = "Undated";
  const int64_t now = trustedtime::trustedNow();
  if (now > 0) {
    const time_t t = static_cast<time_t>(now);
    struct tm local;
    localtime_r(&t, &local);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H:%M", &local);
  }

  std::string text = "## ";
  text += stamp;
  text += " | " + (chapter.empty() ? std::string("No chapter") : chapter) + " | " + std::to_string(percent) + "%\n\n";
  if (!passage.empty()) {
    appendQuoted(text, passage, "> ");
    text += '\n';
  }
  for (const auto& exchange : exchanges) {
    text += "**Q:** " + exchange.question + "\n\n**A:** " + exchange.answer + "\n\n";
  }

  if (!Storage.ensureDirectoryExists(NOTES_DIR)) {
    LOG_ERR("CLAUDE", "Could not create %s", NOTES_DIR);
    return false;
  }
  HalFile file = Storage.open(path.c_str(), O_RDWR | O_CREAT | O_AT_END);
  if (!file) {
    LOG_ERR("CLAUDE", "Could not open %s", path.c_str());
    return false;
  }
  const bool ok = file.write(text.data(), text.size()) == text.size();
  file.close();
  if (!ok) LOG_ERR("CLAUDE", "Writing %s failed", path.c_str());
  return ok;
}

bool readNotesTail(const std::string& path, const size_t maxBytes, std::string& out) {
  out.clear();
  HalFile file = Storage.open(path.c_str(), O_RDONLY);
  if (!file) return false;
  const size_t size = file.size();
  size_t start = 0;
  if (size > maxBytes) {
    // Begin after the first line break in the kept part.
    start = size - maxBytes;
    file.seek(start);
    char c = 0;
    while (start < size && file.read(&c, 1) == 1) {
      start++;
      if (c == '\n') break;
    }
  }
  out.resize(size - start);
  file.seek(start);
  const int n = out.empty() ? 0 : file.read(&out[0], out.size());
  file.close();
  if (n < 0) {
    out.clear();
    return false;
  }
  out.resize(static_cast<size_t>(n));
  return true;
}

}  // namespace forkclaude

#endif
