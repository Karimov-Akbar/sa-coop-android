#include "shared/lang/Lang.h"

#include <iterator>
#include <string_view>
#include <unordered_map>

namespace coop {

namespace {

struct Text {
    const char *en, *own;
};
constexpr Text kPt[] = {
#include "shared/lang/texts/pt.inc"
};
constexpr Text kEs[] = {
#include "shared/lang/texts/es.inc"
};
constexpr Text kZh[] = {
#include "shared/lang/texts/zh.inc"
};
constexpr Text kId[] = {
#include "shared/lang/texts/id.inc"
};
constexpr Text kPl[] = {
#include "shared/lang/texts/pl.inc"
};
constexpr Text kDe[] = {
#include "shared/lang/texts/de.inc"
};
constexpr Text kUk[] = {
#include "shared/lang/texts/uk.inc"
};
constexpr Text kTr[] = {
#include "shared/lang/texts/tr.inc"
};
constexpr Text kFr[] = {
#include "shared/lang/texts/fr.inc"
};

using Table = std::unordered_map<std::string_view, const char*>;
template <size_t N>
Table Of(const Text (&texts)[N]) {
    Table t;
    t.reserve(N);
    for (const Text& x : texts) t.emplace(x.en, x.own);
    return t;
}

const char* Own(const char* en) {
    using i18n::Lang;
    static const std::unordered_map<int, Table> tables = {
        {(int)Lang::Pt, Of(kPt)},
        {(int)Lang::Es, Of(kEs)},
        {(int)Lang::Zh, Of(kZh)},
        {(int)Lang::Id, Of(kId)},
        {(int)Lang::Pl, Of(kPl)},
        {(int)Lang::De, Of(kDe)},
        {(int)Lang::Uk, Of(kUk)},
        {(int)Lang::Tr, Of(kTr)},
        {(int)Lang::Fr, Of(kFr)},
    };
    auto table = tables.find((int)i18n::Current());
    if (table == tables.end()) return nullptr;  // Russian, English
    auto it = table->second.find(en);
    return it == table->second.end() ? nullptr : it->second;
}

}  // namespace

const char* Tr(const char* ru, const char* en) {
    const char* own = Own(en);
    return own ? own : i18n::Tr(ru, en);
}

}  // namespace coop
