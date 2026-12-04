#pragma once

namespace coop::http {

// HTTP(S) of the invite code's channel (ntfy) through Java's HttpURLConnection: the NDK has no TLS of its own. Gives
// the NAT code (common/api/nat-traversal) its requests; called once at the mod's start, on the thread that loads it.
bool Install();

}  // namespace coop::http
