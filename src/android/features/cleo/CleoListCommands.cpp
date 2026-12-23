// The lists of CLEO+: numbers or texts a script gathers while it runs, by the number of the list.
#include <algorithm>
#include <map>

#include "features/cleo/CleoThread.h"

namespace coop::cleo {

namespace {

struct Entry {
    int32_t number = 0;  // a float by its bits
    std::string text;
    bool operator==(const Entry&) const = default;
};
using List = std::vector<Entry>;
std::map<int32_t, List> g_lists;
int32_t g_last = 0;
constexpr size_t kMaxLists = 1000, kMaxItems = 100000;

List* InList(Thread& t) {
    auto it = g_lists.find(In(t));
    return it == g_lists.end() ? nullptr : &it->second;
}

Entry InItem(Thread& t, bool text) { return text ? Entry{0, InText(t)} : Entry{In(t), {}}; }

bool Has(const List* l, int32_t index) { return l && index >= 0 && (size_t)index < l->size(); }

}  // namespace

void ForgetLists() {
    g_lists.clear();
    g_last = 0;
}

void AddLists() {
    Add(0x0E72, [](Thread& t, uint16_t) {
        In(t);  // whole numbers, floats or texts: an item here is either
        bool room = g_lists.size() < kMaxLists;
        if (room) g_lists[++g_last];
        Out(t, room ? g_last : 0);
    });
    Add(0x0E73, [](Thread& t, uint16_t) { g_lists.erase(In(t)); });
    auto add = [](Thread& t, uint16_t op) {
        List* l = InList(t);
        Entry item = InItem(t, op == 0x0E7B);
        if (l && !t.ended && l->size() < kMaxItems) l->push_back(std::move(item));
    };
    Add(0x0E74, add);
    Add(0x0E7B, add);
    auto removeValue = [](Thread& t, uint16_t op) {
        List* l = InList(t);
        Entry item = InItem(t, op == 0x0E7C);
        if (l) std::erase(*l, item);
    };
    Add(0x0E75, removeValue);
    Add(0x0E7C, removeValue);
    Add(0x0E76, [](Thread& t, uint16_t) {
        List* l = InList(t);
        int32_t at = In(t);
        if (Has(l, at)) l->erase(l->begin() + at);
    });
    Add(0x0E7D, [](Thread& t, uint16_t) {
        List* l = InList(t);
        int32_t from = std::max(In(t), 0), to = In(t);
        if (l) to = std::min(to, (int32_t)l->size());
        if (l && from < to) l->erase(l->begin() + from, l->begin() + to);
    });
    Add(0x0E77, [](Thread& t, uint16_t) {
        List* l = InList(t);
        Out(t, l ? (int32_t)l->size() : 0);
    });
    Add(0x0E78, [](Thread& t, uint16_t) {
        List* l = InList(t);
        int32_t at = In(t);
        Out(t, Has(l, at) ? (*l)[(size_t)at].number : 0);
    });
    Add(0x0E7A, [](Thread& t, uint16_t) {
        List* l = InList(t);
        int32_t at = In(t);
        OutText(t, Has(l, at) ? (*l)[(size_t)at].text : "");
    });
    Add(0x0E79, [](Thread& t, uint16_t) {
        if (List* l = InList(t)) l->clear();
    });
    Add(0x0E7E, [](Thread& t, uint16_t) {
        if (List* l = InList(t)) std::reverse(l->begin(), l->end());
    });
    auto replace = [](Thread& t, uint16_t op) {
        List* l = InList(t);
        int32_t at = In(t);
        Entry item = InItem(t, op == 0x0F07);
        if (Has(l, at)) (*l)[(size_t)at] = std::move(item);
    };
    Add(0x0F06, replace);
    Add(0x0F07, replace);
    auto insert = [](Thread& t, uint16_t op) {
        List* l = InList(t);
        int32_t at = In(t);
        Entry item = InItem(t, op == 0x0F09);
        if (Has(l, at) && l->size() < kMaxItems) l->insert(l->begin() + at, std::move(item));
    };
    Add(0x0F08, insert);
    Add(0x0F09, insert);
}

}  // namespace coop::cleo
