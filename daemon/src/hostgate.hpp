// SPDX-License-Identifier: Apache-2.0
#pragma once
// Manners toward sites: a page-load rate limit per host, and a memory of hosts that refused the browser so
// they are not requested again. Nothing here tries to get past a refusal.
#include <algorithm>
#include <cctype>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace foxlane {

class HostGate {
  using clock = std::chrono::steady_clock;

 public:
  static std::string host_of(const std::string& url) {
    const size_t a = url.find("://");
    if (a == std::string::npos) return "";
    std::string h = url.substr(a + 3, url.find_first_of("/?#", a + 3) - a - 3);
    if (const size_t at = h.rfind('@'); at != std::string::npos) h = h.substr(at + 1);
    if (const size_t c = h.rfind(':'); c != std::string::npos && h.find(']', c) == std::string::npos) h = h.substr(0, c);
    std::transform(h.begin(), h.end(), h.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return h;
  }

  // Why the host must not be requested now; empty when it may.
  std::string refused(const std::string& host) {
    std::lock_guard<std::mutex> lk(mu_);
    const auto it = hosts_.find(host);
    if (it == hosts_.end() || clock::now() >= it->second.until) return "";
    return "this site refused the browser " + it->second.why + " a moment ago; not requesting it again for now. Do not retry.";
  }

  // Waits until one more load of this host stays within `per_minute`.
  void pace(const std::string& host, int per_minute) {
    if (per_minute <= 0 || host.empty() || host == "localhost" || host.rfind("127.", 0) == 0 || host == "[::1]") return;
    for (;;) {
      clock::duration wait{};
      {
        std::lock_guard<std::mutex> lk(mu_);
        auto& q = hosts_[host].loads;
        const auto now = clock::now();
        while (!q.empty() && now - q.front() >= std::chrono::minutes(1)) q.pop_front();
        if (static_cast<int>(q.size()) < per_minute) { q.push_back(now); return; }
        wait = q.front() + std::chrono::minutes(1) - now;
      }
      std::this_thread::sleep_for(std::min<clock::duration>(wait, std::chrono::seconds(1)));
    }
  }

  // A clear refusal closes the host at once; a bare 403 only the second time (it may be one private page).
  void refusal(const std::string& host, const std::string& why, bool clear) {
    if (host.empty()) return;
    std::lock_guard<std::mutex> lk(mu_);
    Host& h = hosts_[host];
    const auto now = clock::now();
    if (now - h.last_refusal > std::chrono::minutes(10)) h.refusals = 0;
    h.last_refusal = now;
    if (++h.refusals >= 2 || clear) { h.until = now + std::chrono::minutes(10); h.why = why; }
  }

 private:
  struct Host { std::deque<clock::time_point> loads; clock::time_point until{}, last_refusal{}; int refusals = 0; std::string why; };
  std::mutex mu_;
  std::map<std::string, Host> hosts_;
};

}  // namespace foxlane
