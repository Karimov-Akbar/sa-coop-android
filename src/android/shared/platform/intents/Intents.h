#pragma once
// What the mod asks of Android, by intents mostly (JNI through AML).
#include <string>

namespace coop::intents {

// The launcher's NetService (src/android-launcher) while the session is online: Android keeps the game's process going
// out of sight (the user's choice of 14.12, «Держать связь»: a game put in the background was frozen and its session
// timed out). Started as the session goes online, with the game on the screen (a service of that kind cannot start
// from the background), stopped as it goes offline. Game thread, once a frame.
void KeepOnline(bool online);

// The system's «Share» with that text (ACTION_SEND, text/plain): the host's invite link to a messenger. Any thread.
void Share(const std::string& text, const std::string& title);

// The phone's language as Java names it ("ru", "en"), empty when it is not known. Any thread of Java's.
std::string PhoneLanguage();

}  // namespace coop::intents
