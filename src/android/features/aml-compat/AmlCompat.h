#pragma once
// AML mods made for GTA:SA 2.10 (libGTASA.so, arm64) in this game, 2.11.311 (libGame.so): their numbered places of
// 2.10 carried over by a name where a name carries them (Map210.h), the rest left out and said in the log.
// docs/ARCHITECTURE.md, "Моды AML для 2.10".

namespace coop::amlcompat {

// After every mod's OnModLoad: what each mod made for 2.10 got here, into the log, and a toast when some of it was left out
void Report();

// Each frame: a feature of a mod whose last changes came after Report goes in whole or not at all too
void Update();

}  // namespace coop::amlcompat
