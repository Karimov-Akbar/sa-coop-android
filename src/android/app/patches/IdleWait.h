#pragma once
// The game's Java loop idles without a pause when it draws no frame (the app in the background): see IdleWait.cpp.

namespace coop::patches {

void BindIdleWait();  // on the game's thread, inside a frame (the app's class loader): once

}  // namespace coop::patches
