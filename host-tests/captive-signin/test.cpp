// captivesignin::classify: one probe's HTTP status line to Online, Portal, or Unknown.
#include <cassert>
#include <cstdio>
#include <cstring>

#include "../../src/network/CaptiveSignin.h"

using captivesignin::classify;
using captivesignin::Net;

static Net of(const char* line, const char* ok) { return classify(line, std::strlen(line), ok); }

int main() {
  assert(of("HTTP/1.1 204 No Content\r", "204") == Net::Online);
  assert(of("HTTP/1.0 200 OK\r", "200") == Net::Online);
  assert(of("HTTP/1.1 302 Found\r", "204") == Net::Portal);  // the usual portal redirect
  assert(of("HTTP/1.1 200 OK\r", "204") == Net::Portal);     // a portal page served in place
  assert(of("", "204") == Net::Unknown);                     // connection closed, no reply
  assert(of("HTTP/1.1 20", "204") == Net::Unknown);          // cut short
  assert(of("<html><head>portal", "204") == Net::Unknown);   // not HTTP at all
  std::puts("captive-signin: all checks passed");
}
