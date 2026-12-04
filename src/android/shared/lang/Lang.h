#pragma once
// The interface's language, as TR(...) of the PC (src/client/shared/config/Config.h): Russian unless the player chose
// English in coop.ini.

namespace coop {

bool English();
void SetEnglish(bool english);

}  // namespace coop

#define TR(ru, en) (::coop::English() ? (en) : (ru))
