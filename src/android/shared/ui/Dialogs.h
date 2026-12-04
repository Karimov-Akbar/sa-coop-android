#pragma once
// The phone's dialogs, as the mobile SA-MP clients have them: drawn in the game, which goes on under them.
//  * a question (AskYesNo: another player's call, a challenge, an invitation): a box under the top buttons with its
//    "yes" and "no"; the rest of the screen stays the game's; one at a time, the next after it; gone in 20 s as a "no";
//  * a list (AskChoice) and a number (AskText with digits: a keypad of its own, no Android keyboard) over the screen,
//    the windows under them taking no touch.
// Text (AskText without digits: a nickname, an address) is Android's dialog of AML 1.5.0 (aml->ShowInputDialog): AML
// calls back on Java's UI thread, the answers wait in a queue and run on the game's thread (RunAnswers, once a frame).
// An older AML (1.4.0) has no such dialog: then only coop.ini sets the address and the nickname.
#include <functional>
#include <string>
#include <vector>

namespace coop::ui {

bool DialogsAvailable();
void InstallPauseGuard();  // our dialog on top does not pause the game into its menu (Dialogs.cpp)
// done(text) with what was typed, done(nullptr) when the dialog was cancelled
void AskText(const std::string& title, const std::string& text, const std::string& hint, bool digits,
             std::function<void(const std::string*)> done);
// done(index), -1 when cancelled
void AskChoice(const std::string& title, const std::vector<std::string>& items, std::function<void(int)> done);
// done(true) for yes; a cancelled dialog is a no. `still`, asked while it waits and shows: false drops it with no answer
// (what it asked is over)
void AskYesNo(const std::string& title, const std::string& message, const std::string& yes, const std::string& no,
              std::function<void(bool)> done, std::function<bool()> still = nullptr);
void Toast(const std::string& text);
void DrawDialogs();                                // the game's thread, last over the HUD (and over the game's menu)
bool DialogTouch(int type, int id, int x, int y);  // Android's UI thread, before anything else: true when it is the dialog's
bool AnswerShown(bool yes);  // the question shown answered as its button would (the test build's /answer); false: none
bool CopyText(const std::string& text);  // to Android's clipboard; false without AML 1.5.0
void RunAnswers();

}  // namespace coop::ui
