// SPDX-License-Identifier: Apache-2.0
#pragma once
// Egress proxy of the daemon: the browser reaches the network only through it (proxy prefs). This is
// the layer that actually enforces the anti-SSRF policy, because it catches what Juggler interception
// does not: redirects (Juggler does not intercept them), WebSocket, worker fetches, and DNS
// rebinding (the proxy resolves ONCE, validates the addresses and connects to the validated IP).
// Supports CONNECT (HTTPS, opaque tunnel: the browser's TLS stays intact) and plain HTTP.
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

#include "net.hpp"

namespace net {

class EgressProxy {
 public:
  explicit EgressProxy(bool allow_private, std::vector<std::string> allow_hosts) : allow_private_(allow_private), allow_hosts_(std::move(allow_hosts)) {
    lfd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    ::setsockopt(lfd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (::bind(lfd_, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0 || ::listen(lfd_, 64) != 0) throw std::runtime_error("proxy: bind/listen");
    socklen_t l = sizeof a;
    ::getsockname(lfd_, reinterpret_cast<sockaddr*>(&a), &l);
    port_ = ntohs(a.sin_port);
    acceptor_ = std::thread([this] {
      while (!stop_) {
        pollfd p{lfd_, POLLIN, 0};
        if (::poll(&p, 1, 200) <= 0) continue;
        int c = ::accept(lfd_, nullptr, nullptr);
        if (c >= 0) std::thread([this, c] { serve(c); }).detach();
      }
    });
  }
  ~EgressProxy() { stop_ = true; if (acceptor_.joinable()) acceptor_.join(); ::close(lfd_); }
  int port() const { return port_; }
  int blocked() const { return blocked_; }

 private:
  static bool send_all(int fd, const std::string& s) {
    size_t off = 0;
    while (off < s.size()) { ssize_t n = ::send(fd, s.data() + off, s.size() - off, MSG_NOSIGNAL); if (n <= 0) return false; off += (size_t)n; }
    return true;
  }
  static void relay(int a, int b) {
    char buf[65536];
    pollfd p[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
    for (;;) {
      if (::poll(p, 2, 120000) <= 0) return;
      for (int i = 0; i < 2; ++i) {
        if (p[i].revents & (POLLIN | POLLHUP | POLLERR)) {
          ssize_t n = ::recv(p[i].fd, buf, sizeof buf, 0);
          if (n <= 0) return;
          if (!send_all(p[1 - i].fd, std::string(buf, (size_t)n))) return;
        }
      }
    }
  }
  // Resolve, validate ALL addresses and connect to the first valid one. -1 = forbidden/failed.
  int dial(const std::string& host, int port, std::string& why) {
    if (std::find(allow_hosts_.begin(), allow_hosts_.end(), host) == allow_hosts_.end() && !allow_private_) {
      std::string h = host;
      std::transform(h.begin(), h.end(), h.begin(), ::tolower);
      auto ends = [&](const char* s) { std::string t = s; return h.size() >= t.size() && h.compare(h.size() - t.size(), t.size(), t) == 0; };
      if (h == "localhost" || ends(".localhost") || ends(".local") || ends(".internal") || ends(".localdomain")) { why = "local host " + h; return -1; }
    }
    addrinfo hints{};
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res = nullptr;
    if (::getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &res) != 0 || !res) { why = "does not resolve"; return -2; }
    bool exempt = allow_private_ || std::find(allow_hosts_.begin(), allow_hosts_.end(), host) != allow_hosts_.end();
    if (!exempt)
      for (addrinfo* p = res; p; p = p->ai_next)
        if (addr_blocked(p->ai_addr)) { why = host + " resolves to an internal network"; ::freeaddrinfo(res); return -1; }
    int fd = -1;
    for (addrinfo* p = res; p && fd < 0; p = p->ai_next) {
      int s = ::socket(p->ai_family, p->ai_socktype, 0);
      if (s < 0) continue;
      timeval tv{15, 0};
      ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
      if (::connect(s, p->ai_addr, p->ai_addrlen) == 0) fd = s; else ::close(s);
    }
    ::freeaddrinfo(res);
    if (fd < 0) why = "connection failed";
    return fd;
  }
  void deny(int c, const std::string& what, const std::string& why) {
    ++blocked_;
    std::fprintf(stderr, "[proxy] BLOCKED %s (%s)\n", what.c_str(), why.c_str());
    send_all(c, "HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  }
  void serve(int c) {
    std::string head;
    char b[4096];
    while (head.find("\r\n\r\n") == std::string::npos && head.size() < 65536) {
      pollfd p{c, POLLIN, 0};
      if (::poll(&p, 1, 15000) <= 0) { ::close(c); return; }
      ssize_t n = ::recv(c, b, sizeof b, 0);
      if (n <= 0) { ::close(c); return; }
      head.append(b, (size_t)n);
    }
    const auto eol = head.find("\r\n");
    const std::string line = head.substr(0, eol);
    const auto s1 = line.find(' '), s2 = line.find(' ', s1 + 1);
    if (s1 == std::string::npos || s2 == std::string::npos) { ::close(c); return; }
    const std::string method = line.substr(0, s1), target = line.substr(s1 + 1, s2 - s1 - 1);
    std::string host; int port = 80, up = -1, rc = 0; std::string why;
    if (method == "CONNECT") {
      auto col = target.rfind(':');
      host = target.substr(0, col); port = col == std::string::npos ? 443 : std::atoi(target.c_str() + col + 1);
      if (!host.empty() && host[0] == '[') host = host.substr(1, host.size() - 2);
      up = dial(host, port, why);
      if (up < 0) { deny(c, target, why); ::close(c); return; }
      send_all(c, "HTTP/1.1 200 Connection Established\r\n\r\n");
      // bytes the client already sent after the header (rare) are forwarded to the target
      const auto hend = head.find("\r\n\r\n") + 4;
      if (hend < head.size()) send_all(up, head.substr(hend));
    } else {
      auto sch = target.find("://");
      if (sch == std::string::npos) { deny(c, target, "request without an absolute URL"); ::close(c); return; }
      if (target.compare(0, sch, "http") != 0) { deny(c, target, "unsupported scheme"); ::close(c); return; }
      std::string rest = target.substr(sch + 3);
      auto sl = rest.find('/');
      std::string hp = rest.substr(0, sl), path = sl == std::string::npos ? "/" : rest.substr(sl);
      if (auto at = hp.rfind('@'); at != std::string::npos) hp = hp.substr(at + 1);
      auto col = hp.rfind(':');
      if (!hp.empty() && hp[0] == '[') { host = hp.substr(1, hp.find(']') - 1); auto c2 = hp.find("]:"); if (c2 != std::string::npos) port = std::atoi(hp.c_str() + c2 + 2); }
      else { host = hp.substr(0, col); if (col != std::string::npos) port = std::atoi(hp.c_str() + col + 1); }
      up = dial(host, port, why);
      if (up < 0) { deny(c, target, why); ::close(c); return; }
      std::string out = method + " " + path + head.substr(s2, std::string::npos);
      // Proxy-Connection and Connection: kept simple, one request per connection
      send_all(up, out);
    }
    (void)rc;
    relay(c, up);
    ::close(up);
    ::close(c);
  }

  bool allow_private_;
  std::vector<std::string> allow_hosts_;
  int lfd_ = -1, port_ = 0;
  std::atomic<bool> stop_{false};
  std::atomic<int> blocked_{0};
  std::thread acceptor_;
};

}  // namespace net
