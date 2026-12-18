#pragma once
// Why the game's last runs ended, as Android tells it (ActivityManager.getHistoricalProcessExitReasons, API 30): a crash,
// the system's low memory, the user's swipe, a freeze. 30.11.2026: a partner's game left the session again and again
// 10-25 s after each join, its log cut off in the middle of a line with no crash log, and "a reboot of the phone fixes
// it": the log could not tell a crash from a kill for memory. And the memory as it is (/proc/meminfo, /proc/self/status).
#include <string>

namespace coop::exits {

void LogLastExits();   // game thread (Java), once: the last three ends of this app's process
std::string Memory();  // "свободно 812 из 5524 МБ, игра 1430 МБ": any thread
// The app's last run was closed by the player (swiped away, its own quit), not by a crash or the system. False when
// Android does not tell (before 11, no context yet). The launcher ends the process a quit left alive (LauncherActivity):
// that is the player's too. Java: a thread the VM knows.
bool LastClosedByPlayer();
// SA:COOP's launcher (src/android-launcher) in the place of this game: its activity alone in the app's task, with this
// process's number, which it ends. False: this APK has none, nothing changed. Java: a thread the VM knows.
bool ToLauncher();

}  // namespace coop::exits
