#pragma once

#if defined(FORK_ASK_CLAUDE) && FORK_ASK_CLAUDE

#include <I18n.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "ClaudeBookText.h"
#include "ClaudeClient.h"
#include "ClaudeNotes.h"
#include "ClaudeRequest.h"
#include "ClaudeSettings.h"
#include "ClaudeStream.h"
#include "ClaudeTextPager.h"
#include "activities/Activity.h"
#include "components/OptionPopup.h"
#include "components/UITheme.h"

// Ask Claude about the book so far (spec section 3). Replaces the reader,
// which has saved its position and released the book; closing returns to it.
class AskClaudeActivity final : public Activity {
 public:
  AskClaudeActivity(GfxRenderer& renderer, MappedInputManager& mappedInput, forkclaude::AskStart start,
                    std::string selection, std::string title, std::string author);

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;
  bool skipLoopDelay() override { return state == State::Working; }
  bool preventAutoSleep() override { return state == State::Working; }

 private:
  enum class State : uint8_t { Choosing, Waiting, Working, Answer, Error };
  enum class Stage : uint8_t { Connecting, Preparing, Sending, Thinking, Answering };
  enum class Action : uint8_t { FollowUp, Save, Close, Retry, OpenWifi, Back, None };

  // Choosing
  void showPageChoice();
  void showChoices();
  void onChoice(int index);
  void askOwnQuestion();

  // Request
  void startRequest(std::string label, std::string prompt);
  void connectWifi(bool autoConnect);
  void runRequest();
  bool buildFirstMessage();
  void finishRequest(const forkclaude::SendResult& result);
  void showError(StrId message, const std::string& detail = std::string(), Action action = Action::Retry);
  void setStage(Stage next, bool paint);
  static bool cancelRequested(void* context);
  static void onWaiting(void* context);
  static void onText(void* context, const char* text, size_t length);
  static bool onPrepareProgress(void* context, int done, int total);

  // Answer screen
  void rebuildTranscript();
  void runAction(Action action);
  void saveNotes();
  void showToast(StrId message);
  void closeToReader();
  void turnWifiOffWhenIdle();
  int actionCount() const;
  Action actionAt(int index) const;
  StrId actionLabel(Action action) const;
  Rect actionRowRect() const;
  Rect bodyRect() const;
  void drawActionRow() const;
  void drawFooter(const Rect& body) const;

  forkclaude::ReadingPosition position;
  forkclaude::ReadingPosition shownPage;
  bool askWhichPage = false;
  bool selectionOnPage = true;  // false: the text ends before the page the selection is on
  std::string selection;
  std::string title;
  std::string author;
  forkclaude::ClaudeSettings settings;
  std::string modelId;

  State state = State::Choosing;
  Stage stage = Stage::Connecting;
  OptionPopup popup;
  bool actionsPopupOpen = false;

  // Request body in PSRAM: the first user message, then the conversation.
  forkclaude::TextBuffer body;
  forkclaude::RequestWriter writer{body};
  bool bodyReady = false;
  size_t turnMark = 0;
  bool usedChapterStart = false;
  bool leftOutEarlyChapters = false;
  std::unique_ptr<forkclaude::StreamParser> parser;
  forkclaude::ClaudeClient client;

  // Question being asked: the label shown and the prompt sent.
  std::string pendingLabel;
  std::string pendingPrompt;
  std::string streaming;
  std::vector<forkclaude::NoteExchange> exchanges;
  size_t savedExchanges = 0;
  uint64_t costNanos = 0;
  bool costKnown = true;
  std::string servedModel;

  StrId errorMessage = StrId::STR_NONE_OPT;
  std::string errorDetail;
  Action errorAction = Action::Retry;

  // Display, rebuilt under the render lock.
  std::string transcript;
  forkclaude::TextPager pager;
  int page = 0;
  uint32_t lastPaintMs = 0;
  bool cleanRefresh = false;
  StrId toast = StrId::STR_NONE_OPT;
  uint32_t toastUntilMs = 0;
  char stageDetail[48] = {};

  bool cancelled = false;
  bool ignoreBackRelease = false;
  bool returnToBook = false;
  bool wifiUsed = false;
  bool wifiOn = false;
  uint32_t lastInputMs = 0;
  uint32_t lastPrepareCheckMs = 0;
};

#endif
