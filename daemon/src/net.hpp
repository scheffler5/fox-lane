// SPDX-License-Identifier: Apache-2.0
#pragma once
// Network policy (anti-SSRF) for an agent that opens arbitrary URLs. Every request of the context
// goes through here (Juggler interception) and is aborted if it targets something not allowed:
// local schemes (file:, chrome:, resource:, ...), localhost, private/loopback/link-local/cloud
// metadata networks and multicast. The host is RESOLVED here (including forms such as 2130706433,
// 0x7f.1, [::ffff:127.0.0.1]); a single forbidden address is enough to block. Redirects create a
// new request and go through the same filter.
// Known limit: the browser resolves DNS again (rebinding with TTL 0). Closing that for good needs
// an egress firewall per cgroup/uid (nftables); this layer does not replace it.
#include <arpa/inet.h>
#include <netdb.h>
#include <sys/socket.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <vector>
#include <string>

namespace net {

inline bool v4_blocked(uint32_t a) {  // a in host byte order
  auto in = [&](uint32_t net, int bits) { return (a >> (32 - bits)) == (net >> (32 - bits)); };
  return in(0x00000000, 8) || in(0x0A000000, 8) || in(0x64400000, 10) || in(0x7F000000, 8) || in(0xA9FE0000, 16) ||
         in(0xAC100000, 12) || in(0xC0000000, 24) || in(0xC0A80000, 16) || in(0xC6120000, 15) || a >= 0xE0000000u;
}

inline bool addr_blocked(const sockaddr* sa) {
  if (sa->sa_family == AF_INET) return v4_blocked(ntohl(reinterpret_cast<const sockaddr_in*>(sa)->sin_addr.s_addr));
  if (sa->sa_family == AF_INET6) {
    const auto* b = reinterpret_cast<const sockaddr_in6*>(sa)->sin6_addr.s6_addr;
    static const unsigned char z[10] = {0};
    if (std::memcmp(b, z, 10) == 0 && b[10] == 0xff && b[11] == 0xff)  // ::ffff:a.b.c.d
      return v4_blocked((uint32_t(b[12]) << 24) | (uint32_t(b[13]) << 16) | (uint32_t(b[14]) << 8) | b[15]);
    bool all0 = true;
    for (int i = 0; i < 15; ++i) all0 = all0 && b[i] == 0;
    if (all0 && (b[15] == 0 || b[15] == 1)) return true;  // :: and ::1
    if ((b[0] & 0xFE) == 0xFC) return true;               // fc00::/7
    if (b[0] == 0xFE && (b[1] & 0xC0) == 0x80) return true;  // fe80::/10
    if (b[0] == 0xFF) return true;                        // multicast
    return false;
  }
  return true;  // unknown family: block
}

struct Verdict {
  bool allow;
  std::string reason;
};

class Policy {
 public:
  bool allow_private = false;
  std::vector<std::string> allow_hosts;  // explicit operator exceptions (exact host)

  Verdict check(const std::string& url) {
    const auto sep = url.find(':');
    if (sep == std::string::npos) return {false, "url has no scheme"};
    std::string scheme = url.substr(0, sep);
    std::transform(scheme.begin(), scheme.end(), scheme.begin(), ::tolower);
    if (scheme == "about" || scheme == "data" || scheme == "blob") return {true, ""};
    if (scheme != "http" && scheme != "https" && scheme != "ws" && scheme != "wss")
      return {false, "blocked scheme: " + scheme};
    if (allow_private) return {true, ""};
    std::string rest = url.substr(sep + 1);
    if (rest.rfind("//", 0) != 0) return {false, "malformed url"};
    rest = rest.substr(2);
    rest = rest.substr(0, rest.find_first_of("/?#"));
    if (auto at = rest.rfind('@'); at != std::string::npos) rest = rest.substr(at + 1);  // userinfo
    std::string host;
    if (!rest.empty() && rest[0] == '[') host = rest.substr(1, rest.find(']') - 1);
    else host = rest.substr(0, rest.find(':'));
    std::transform(host.begin(), host.end(), host.begin(), ::tolower);
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (host.empty()) return {false, "empty host"};
    if (std::find(allow_hosts.begin(), allow_hosts.end(), host) != allow_hosts.end()) return {true, ""};
    auto ends = [&](const char* s) { std::string t = s; return host.size() >= t.size() && host.compare(host.size() - t.size(), t.size(), t) == 0; };
    if (host == "localhost" || ends(".localhost") || ends(".local") || ends(".internal") || ends(".localdomain"))
      return {false, "local host: " + host};
    if (auto it = cache_.find(host); it != cache_.end()) return it->second;
    Verdict v = resolve(host);
    if (cache_.size() > 4096) cache_.clear();
    cache_[host] = v;
    return v;
  }

 private:
  static Verdict resolve(const std::string& host) {
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    int rc = ::getaddrinfo(host.c_str(), nullptr, &hints, &res);
    if (rc != 0 || !res) return {false, "does not resolve: " + host};
    Verdict v{true, ""};
    for (addrinfo* p = res; p; p = p->ai_next) {
      if (addr_blocked(p->ai_addr)) {
        char buf[INET6_ADDRSTRLEN] = "?";
        if (p->ai_family == AF_INET) inet_ntop(AF_INET, &reinterpret_cast<sockaddr_in*>(p->ai_addr)->sin_addr, buf, sizeof buf);
        else inet_ntop(AF_INET6, &reinterpret_cast<sockaddr_in6*>(p->ai_addr)->sin6_addr, buf, sizeof buf);
        v = {false, host + " -> " + buf + " (internal network)"};
        break;
      }
    }
    ::freeaddrinfo(res);
    return v;
  }
  std::map<std::string, Verdict> cache_;
};

}  // namespace net
