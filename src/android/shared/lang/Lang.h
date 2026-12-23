#pragma once
// A text of the interface where it is used, in Russian and in English: TR("Подключиться", "Connect"). The other languages are
// tables by the English text: the phone's own in shared/lang/texts, else the PC's (common/lib/i18n), whose texts the phone
// shares word for word where it can. The language: i18n::Current, [player] language of coop.ini. tools/i18n_check.py finds
// a text left without a translation. The launcher's texts are in the same tables (tools/build_launcher.py takes them out).
#include "common/lib/i18n/I18n.h"

namespace coop {

const char* Tr(const char* ru, const char* en) __attribute__((format_arg(1), format_arg(2)));

}  // namespace coop

#define TR(ru, en) (::coop::Tr(ru, en))
