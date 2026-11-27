#pragma once

#include <cstddef>
#include <cstring>

// Gets the Sticky past a Wi-Fi sign-in page (airports, hotels). The Sticky has
// no browser, so it shares its station link to a phone over a short-lived
// hotspot with NAT: the phone's browser shows the portal, and the portal sees
// the Sticky's MAC, so the Sticky is the device that gets signed in.
namespace captivesignin {

enum class Net { Online, Portal, Unknown };

// One probe's HTTP status line ("HTTP/1.1 204 No Content", without '\n'): Unknown when it is
// not HTTP, Online when the status code is `okStatus`, Portal for any other code.
inline Net classify(const char* line, const size_t n, const char* okStatus) {
  if (n < 12 || std::strncmp(line, "HTTP/", 5) != 0) return Net::Unknown;
  return std::strncmp(line + 9, okStatus, 3) == 0 ? Net::Online : Net::Portal;  // code starts at column 9
}

// Google's generate_204, then Apple's hotspot-detect when Google gives no HTTP reply.
// Unknown when neither answers (no internet, or DNS blocked before sign-in). Blocks, so
// UI code uses beginCheck() instead.
Net check();

// Runs check() in a background task: once, or every few seconds until Online. A new
// beginCheck() or stop() cancels the last one. False when the task could not start.
bool beginCheck(bool untilOnline);

// True once the current background check has a result, which it writes to `out`.
bool checkResult(Net& out);

// Starts the sharing hotspot next to the current station link. `ssid` and
// `password` stay valid until stop().
bool start(const char*& ssid, const char*& password);

// Cancels any background check, tears the hotspot down and leaves the station link up.
// Safe to call twice.
void stop();

}  // namespace captivesignin
