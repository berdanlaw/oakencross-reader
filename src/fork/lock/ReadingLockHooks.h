#pragma once

#if defined(FORK_READING_LOCK) && FORK_READING_LOCK

#include <memory>
#include <string>
#include <vector>

class Activity;
class GfxRenderer;
class MappedInputManager;
struct RecentBook;

// Entry points for the FORK hooks in upstream files (docs/fork/, spec
// Appendix A). Screens are returned for the caller to replace or push.
namespace forklock {

// Reading Lock status and actions (spec RL-11). Replaces the file browser,
// library, OPDS and plugin screens while a lock hides other books.
std::unique_ptr<Activity> lockScreen(GfxRenderer& renderer, MappedInputManager& mappedInput);
// The lock screen with the Replace picker open for the finished book at path
// (spec RL-31); nullptr when no lock is active.
std::unique_ptr<Activity> replaceScreen(GfxRenderer& renderer, MappedInputManager& mappedInput,
                                        const std::string& path);
// "Locked: only your locked books can be opened." (spec RL-10); OK goes Home.
std::unique_ptr<Activity> refusalScreen(GfxRenderer& renderer, MappedInputManager& mappedInput);
// Runs the release checks, then the one-time "Reading lock ended" message
// (spec RL-28); nullptr when there is nothing to report.
std::unique_ptr<Activity> noticeScreen(GfxRenderer& renderer, MappedInputManager& mappedInput);
// Boot, including the restart after USB drive mode: the emergency unlock
// screen when /UNLOCK.TXT was found (spec RL-25); nullptr otherwise.
std::unique_ptr<Activity> bootScreen(GfxRenderer& renderer, MappedInputManager& mappedInput);

// Finds locked books that moved (spec RL-12). May rebuild the library index,
// behind a "Looking for your books" popup; see forklock::needsDeepSearch().
void searchMissingBooks(GfxRenderer& renderer);
// Home's books while locked (spec RL-11, RL-12), after searchMissingBooks().
void loadHomeBooks(GfxRenderer& renderer, std::vector<RecentBook>& out, int maxBooks);

// Library Recent shelf long-press entries (spec RL-1, MF-1).
constexpr int MAX_RECENT_EXTRAS = 2;
// Copies `base` into `out` and appends the entries for the book; returns the
// new count. `out` must hold baseCount + MAX_RECENT_EXTRAS entries.
int withRecentExtras(const char* const* base, int baseCount, const char** out, const std::string& path);
// Runs the entry at `index` past the base options: replaces the library with
// that flow. Lock to this book ends Home; a mark returns to the library.
void runRecentExtra(int index, const std::string& path, const std::string& title, GfxRenderer& renderer,
                    MappedInputManager& mappedInput);

// Reader menu: the 2-second hold that marks the open book (spec MF-1).
std::unique_ptr<Activity> markScreen(GfxRenderer& renderer, MappedInputManager& mappedInput, const std::string& title,
                                     bool finished);

}  // namespace forklock

#endif
