#pragma once
// JPatch for an APK that has none: the launcher's update changes libcoop.so alone, so it carries the file (tools/build.py
// --jpatch) and puts it into AML's mods as the loader of a newer APK does. docs/ARCHITECTURE.md, "JPatch в APK".
namespace coop::amlcompat {

// After guard::Tell (a fall in JPatch turns its switch off there): in mods/ from the next start, or out of it
void PlaceOwnJPatch();

}  // namespace coop::amlcompat
