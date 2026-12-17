// SPDX-License-Identifier: Apache-2.0
#pragma once
// The media worker is a child process (media/worker.py) speaking one JSON line per request. It stays
// alive between requests so the speech model is loaded once. Used by ONE thread (PDEATHSIG).
#include <poll.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

namespace foxlane {

class MediaWorker {
 public:
  MediaWorker(std::string python, std::string script, int proxy_port)
      : python_(std::move(python)), script_(std::move(script)), proxy_port_(proxy_port) {}
  ~MediaWorker() { stop(); }

  // Starts the worker before the first request; with preload it loads the models right away.
  void warm_up(bool preload) {
    preload_ = preload;
    if (preload && pid_ <= 0) start();
  }

  // Never throws. Returns the worker's object, or {"ok":false,...} if it died or took too long.
  nlohmann::json request(const nlohmann::json& rq, int timeout_s) {
    if (pid_ <= 0 && !start()) return fail("worker_failed", "could not start the media worker");
    const std::string line = rq.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace) + "\n";
    for (size_t off = 0; off < line.size();) {
      const ssize_t n = ::write(in_, line.data() + off, line.size() - off);
      if (n <= 0) { stop(); return fail("worker_failed", "the media worker is gone"); }
      off += static_cast<size_t>(n);
    }
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(timeout_s);
    std::string buf;
    char chunk[65536];
    while (buf.find('\n') == std::string::npos) {
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
      pollfd p{out_, POLLIN, 0};
      if (left <= 0 || ::poll(&p, 1, static_cast<int>(left)) <= 0) { stop(); return fail("timeout", "media processing exceeded the time limit"); }
      const ssize_t n = ::read(out_, chunk, sizeof chunk);
      if (n <= 0) { stop(); return fail("worker_failed", "the media worker exited"); }
      buf.append(chunk, static_cast<size_t>(n));
    }
    auto r = nlohmann::json::parse(buf.substr(0, buf.find('\n')), nullptr, false);
    if (!r.is_object()) { stop(); return fail("worker_failed", "invalid reply from the media worker"); }
    return r;
  }

 private:
  static nlohmann::json fail(const char* code, const char* msg) { return {{"ok", false}, {"code", code}, {"message", msg}}; }

  bool start() {
    int to[2], from[2];
    if (::pipe2(to, O_CLOEXEC) != 0) return false;
    if (::pipe2(from, O_CLOEXEC) != 0) { ::close(to[0]); ::close(to[1]); return false; }
    const std::string proxy = proxy_port_ > 0 ? "http://127.0.0.1:" + std::to_string(proxy_port_) : "";
    // the environment is built before fork(): nothing may allocate in the child of a threaded process
    std::vector<std::string> env;
    for (char** e = environ; *e; ++e) env.emplace_back(*e);
    env.push_back(proxy.empty() ? std::string("MEDIA_NO_PROXY=1") : "MEDIA_PROXY=" + proxy);
    if (preload_) env.push_back("MEDIA_PRELOAD=1");
    std::vector<char*> envp;
    for (auto& e : env) envp.push_back(e.data());
    envp.push_back(nullptr);
    char* argv[] = {python_.data(), script_.data(), nullptr};
    pid_ = ::fork();
    if (pid_ == 0) {
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      ::dup2(to[0], 0);
      ::dup2(from[1], 1);
      ::syscall(SYS_close_range, 3u, ~0u, 0u);  // nothing of the daemon (browser pipes) leaks into the worker
      ::execve(argv[0], argv, envp.data());
      ::_exit(127);
    }
    ::close(to[0]);
    ::close(from[1]);
    if (pid_ < 0) { ::close(to[1]); ::close(from[0]); return false; }
    in_ = to[1];
    out_ = from[0];
    return true;
  }

  void stop() {
    if (pid_ <= 0) return;
    ::close(in_);
    ::close(out_);
    ::kill(pid_, SIGKILL);
    ::waitpid(pid_, nullptr, 0);
    pid_ = -1;
  }

  std::string python_, script_;
  bool preload_ = false;
  int proxy_port_, in_ = -1, out_ = -1;
  pid_t pid_ = -1;
};

}  // namespace foxlane
