// SPDX-License-Identifier: Apache-2.0
// Juggler protocol client over pipes (browser fd 3/4). NUL-terminated JSON messages.
// Synchronous and bounded: every wait has a timeout, nothing blocks forever.
// Events that arrive while waiting for a reply are queued.
#pragma once

#include <poll.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cerrno>
#include <condition_variable>
#include <map>
#include <mutex>
#include <cstring>
#include <deque>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace foxlane {

using json = nlohmann::json;
using Clock = std::chrono::steady_clock;

struct JugglerError : std::runtime_error {
  using std::runtime_error::runtime_error;
};
struct JugglerTimeout : JugglerError {
  using JugglerError::JugglerError;
};

class Juggler;

// Router for a shared browser: one thread reads the pipe and delivers each reply (by id) and event
// (by session/context) to the owning channel's mailbox. Each channel is still used by a single thread.
struct Mailbox {
  std::deque<json> in;
  std::condition_variable cv;
};

class Hub {
 public:
  Hub(int read_fd, int write_fd) : rfd_(read_fd), wfd_(write_fd) {}
  bool dead() const { return dead_; }
  int next_id() { return next_id_++; }
  void send(const json& msg, Mailbox* reply_to) {
    if (reply_to) { std::lock_guard<std::mutex> lk(mu_); ids_[msg["id"].get<int>()] = reply_to; }
    std::lock_guard<std::mutex> lk(wmu_);
    write_all(wfd_, msg);
  }
  void own_context(const std::string& ctx, Mailbox* m) { std::lock_guard<std::mutex> lk(mu_); ctxs_[ctx] = m; }
  void forget(Mailbox* m) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto it = ids_.begin(); it != ids_.end();) it = it->second == m ? ids_.erase(it) : std::next(it);
    for (auto it = ctxs_.begin(); it != ctxs_.end();) it = it->second == m ? ctxs_.erase(it) : std::next(it);
    for (auto it = sess_.begin(); it != sess_.end();) it = it->second == m ? sess_.erase(it) : std::next(it);
  }
  json receive(Mailbox& m, Clock::time_point deadline, const std::string& what) {
    std::unique_lock<std::mutex> lk(mu_);
    if (!m.cv.wait_until(lk, deadline, [&] { return !m.in.empty() || dead_; })) throw JugglerTimeout("timeout waiting for " + what);
    if (m.in.empty()) throw JugglerError("browser closed the pipe (" + what + ")");
    json r = std::move(m.in.front());
    m.in.pop_front();
    return r;
  }
  // Reader thread loop: runs until `stop` or until the browser closes the pipe.
  void run(const std::atomic<bool>& stop) {
    std::string buf;
    char chunk[65536];
    while (!stop) {
      pollfd p{rfd_, POLLIN, 0};
      const int r = ::poll(&p, 1, 200);
      if (r < 0 && errno != EINTR) break;
      if (r <= 0) continue;
      const ssize_t n = ::read(rfd_, chunk, sizeof chunk);
      if (n == 0) break;
      if (n < 0) { if (errno == EINTR) continue; break; }
      buf.append(chunk, static_cast<size_t>(n));
      size_t pos;
      while ((pos = buf.find('\0')) != std::string::npos) {
        const std::string line = buf.substr(0, pos);
        buf.erase(0, pos + 1);
        if (line.empty()) continue;
        json m = json::parse(line, nullptr, false);
        if (!m.is_discarded()) route(std::move(m));
      }
    }
    std::lock_guard<std::mutex> lk(mu_);
    dead_ = true;
    for (auto* table : {&ctxs_, &sess_}) for (auto& [k, b] : *table) b->cv.notify_all();
    for (auto& [k, b] : ids_) b->cv.notify_all();
  }

  static void write_all(int fd, const json& msg) {
    std::string s = msg.dump();
    s.push_back('\0');
    size_t off = 0;
    while (off < s.size()) {
      ssize_t n = ::write(fd, s.data() + off, s.size() - off);
      if (n < 0) {
        if (errno == EINTR) continue;
        throw JugglerError(std::string("write: ") + std::strerror(errno));
      }
      off += static_cast<size_t>(n);
    }
  }

 private:
  void route(json m) {
    std::lock_guard<std::mutex> lk(mu_);
    Mailbox* to = nullptr;
    if (m.contains("id")) {
      if (auto it = ids_.find(m["id"].get<int>()); it != ids_.end()) { to = it->second; ids_.erase(it); }
    } else if (m.contains("sessionId")) {
      if (auto it = sess_.find(m["sessionId"].get<std::string>()); it != sess_.end()) to = it->second;
    } else if (m.value("method", "") == "Browser.attachedToTarget") {
      const json& p = m["params"];
      if (auto it = ctxs_.find(p["targetInfo"].value("browserContextId", "")); it != ctxs_.end()) { to = it->second; sess_[p.value("sessionId", "")] = to; }
    } else if (m.value("method", "") == "Browser.detachedFromTarget") {
      if (auto it = sess_.find(m["params"].value("sessionId", "")); it != sess_.end()) { to = it->second; sess_.erase(it); }
    }
    if (!to) return;
    to->in.push_back(std::move(m));
    to->cv.notify_all();
  }

  int rfd_, wfd_;
  std::atomic<int> next_id_{1};
  std::atomic<bool> dead_{false};
  std::mutex mu_, wmu_;
  std::map<int, Mailbox*> ids_;
  std::map<std::string, Mailbox*> ctxs_, sess_;
};

class Juggler {
 public:
  Juggler(int read_fd, int write_fd) : rfd_(read_fd), wfd_(write_fd) {}
  explicit Juggler(Hub& hub) : rfd_(-1), wfd_(-1), hub_(&hub) {}
  ~Juggler() { if (hub_) hub_->forget(&box_); }
  Juggler(const Juggler&) = delete;
  Juggler& operator=(const Juggler&) = delete;

  // Declares that this context's events belong to this channel (no effect in direct mode).
  void own_context(const std::string& ctx) { if (hub_) hub_->own_context(ctx, &box_); }

  // Hook called for EVERY event as soon as it is read (in any wait). It may only send with fire().
  std::function<void(const json&)> on_event;
  void fire(const std::string& method, json params, const std::string& session = "") {
    json msg = {{"id", new_id()}, {"method", method}, {"params", std::move(params)}};
    if (!session.empty()) msg["sessionId"] = session;
    write_msg(msg, false);
  }

  // Sends a command and waits for the reply with the same id. Empty `session` = browser level.
  json call(const std::string& method, json params = json::object(), const std::string& session = "",
            int timeout_ms = 30000) {
    const int id = new_id();
    json msg = {{"id", id}, {"method", method}, {"params", std::move(params)}};
    if (!session.empty()) msg["sessionId"] = session;
    write_msg(msg, true);
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      json m = read_msg(deadline, "reply to " + method);
      if (m.contains("id") && m["id"].get<int>() == id) {
        if (m.contains("error")) throw JugglerError(method + ": " + m["error"].dump());
        return m.value("result", json::object());
      }
      if (m.contains("method")) events_.push_back(std::move(m));
    }
  }

  // Waits for an event matching `pred` (checks the queue first).
  json wait_event(const std::function<bool(const json&)>& pred, int timeout_ms, const std::string& what) {
    for (auto it = events_.begin(); it != events_.end(); ++it) {
      if (pred(*it)) { json e = std::move(*it); events_.erase(it); return e; }
    }
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      json m = read_msg(deadline, "event " + what);
      if (!m.contains("method")) continue;
      if (pred(m)) return m;
      events_.push_back(std::move(m));
    }
  }

  // Reads whatever arrives during `ms` and queues the events (ownerless replies are dropped).
  void pump(int ms) {
    const auto deadline = Clock::now() + std::chrono::milliseconds(ms);
    try {
      for (;;) {
        json m = read_msg(deadline, "pump");
        if (m.contains("method")) events_.push_back(std::move(m));
      }
    } catch (const JugglerTimeout&) {
    }
  }

  void clear_events() { events_.clear(); }

  // Removes and returns, in arrival order, every queued event matching `pred`.
  std::vector<json> take_all(const std::function<bool(const json&)>& pred) {
    std::vector<json> out;
    for (auto it = events_.begin(); it != events_.end();) {
      if (pred(*it)) { out.push_back(std::move(*it)); it = events_.erase(it); }
      else ++it;
    }
    return out;
  }

 private:
  int new_id() { return hub_ ? hub_->next_id() : next_id_++; }
  void write_msg(const json& msg, bool wants_reply) {
    if (hub_) hub_->send(msg, wants_reply ? &box_ : nullptr);
    else Hub::write_all(wfd_, msg);
  }

  json read_msg(Clock::time_point deadline, const std::string& what) {
    if (hub_) {
      json m = hub_->receive(box_, deadline, what);
      if (on_event && m.contains("method")) on_event(m);
      return m;
    }
    for (;;) {
      if (auto pos = buf_.find('\0'); pos != std::string::npos) {
        std::string line = buf_.substr(0, pos);
        buf_.erase(0, pos + 1);
        if (line.empty()) continue;
        json m = json::parse(line);
        if (on_event && m.contains("method")) on_event(m);
        return m;
      }
      auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
      if (left <= 0) throw JugglerTimeout("timeout waiting for " + what);
      pollfd p{rfd_, POLLIN, 0};
      int r = ::poll(&p, 1, static_cast<int>(left));
      if (r < 0) {
        if (errno == EINTR) continue;
        throw JugglerError(std::string("poll: ") + std::strerror(errno));
      }
      if (r == 0) continue;
      char chunk[65536];
      ssize_t n = ::read(rfd_, chunk, sizeof chunk);
      if (n == 0) throw JugglerError("browser closed the pipe (" + what + ")");
      if (n < 0) {
        if (errno == EINTR) continue;
        throw JugglerError(std::string("read: ") + std::strerror(errno));
      }
      buf_.append(chunk, static_cast<size_t>(n));
    }
  }

  int rfd_, wfd_;
  Hub* hub_ = nullptr;
  Mailbox box_;
  int next_id_ = 1;
  std::string buf_;
  std::deque<json> events_;
};

}  // namespace foxlane
