// SPDX-License-Identifier: Apache-2.0
// Browser launch and memory reading through /proc. Linux only.
#pragma once

#include <dirent.h>
#include <poll.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace foxlane {

// Owning descriptor: closes in the destructor, never leaks.
class Fd {
 public:
  Fd() = default;
  explicit Fd(int fd) : fd_(fd) {}
  Fd(const Fd&) = delete;
  Fd& operator=(const Fd&) = delete;
  Fd(Fd&& o) noexcept : fd_(o.release()) {}
  Fd& operator=(Fd&& o) noexcept {
    if (this != &o) reset(o.release());
    return *this;
  }
  ~Fd() { reset(); }
  int get() const { return fd_; }
  int release() { int f = fd_; fd_ = -1; return f; }
  void reset(int fd = -1) {
    if (fd_ >= 0) ::close(fd_);
    fd_ = fd;
  }
  explicit operator bool() const { return fd_ >= 0; }

 private:
  int fd_ = -1;
};

struct LaunchSpec {
  std::string exe;
  std::vector<std::string> args;
  std::vector<std::string> env;  // "K=V"
  std::string profile_dir;
  std::string log_path = "/dev/null";
  bool keep_profile = false;  // profile reused across runs: do not delete on close
};

// Browser process. Its own process group allows killing the whole tree with a single
// kill(-pgid); PDEATHSIG kills the browser if the daemon dies.
class Browser {
 public:
  Browser(const Browser&) = delete;
  Browser& operator=(const Browser&) = delete;
  ~Browser() { kill_tree(); }

  static Browser launch(const LaunchSpec& spec) {
    int to_child[2], from_child[2];
    if (::pipe2(to_child, O_CLOEXEC) != 0 || ::pipe2(from_child, O_CLOEXEC) != 0)
      throw std::runtime_error(std::string("pipe2: ") + std::strerror(errno));
    // The ends the child will receive as fd 3 and 4 must not already be 3 or 4.
    Fd child_read(::fcntl(to_child[0], F_DUPFD_CLOEXEC, 10));
    Fd child_write(::fcntl(from_child[1], F_DUPFD_CLOEXEC, 10));
    ::close(to_child[0]);
    ::close(from_child[1]);
    Fd parent_write(to_child[1]);
    Fd parent_read(from_child[0]);

    std::vector<std::string> argv_s{spec.exe};
    argv_s.insert(argv_s.end(), spec.args.begin(), spec.args.end());
    std::vector<char*> argv;
    for (auto& s : argv_s) argv.push_back(s.data());
    argv.push_back(nullptr);
    std::vector<std::string> env_s = spec.env;
    std::vector<char*> envp;
    for (auto& s : env_s) envp.push_back(s.data());
    envp.push_back(nullptr);

    pid_t pid = ::fork();
    if (pid < 0) throw std::runtime_error(std::string("fork: ") + std::strerror(errno));
    if (pid == 0) {
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      ::setpgid(0, 0);
      int log = ::open(spec.log_path.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
      if (log >= 0) {
        ::dup2(log, 1);
        ::dup2(log, 2);
      }
      int devnull = ::open("/dev/null", O_RDONLY);
      if (devnull >= 0) ::dup2(devnull, 0);
      if (::dup2(child_read.get(), 3) < 0 || ::dup2(child_write.get(), 4) < 0) ::_exit(126);
      ::execve(spec.exe.c_str(), argv.data(), envp.data());
      ::_exit(127);
    }
    ::setpgid(pid, pid);  // benign race with the child's setpgid
    Browser b;
    b.pid_ = pid;
    b.write_ = std::move(parent_write);
    b.read_ = std::move(parent_read);
    if (!spec.keep_profile) b.profile_dir_ = spec.profile_dir;
    return b;
  }

  pid_t pid() const { return pid_; }
  int read_fd() const { return read_.get(); }
  int write_fd() const { return write_.get(); }

  bool alive() {
    if (pid_ <= 0) return false;
    int st;
    pid_t r = ::waitpid(pid_, &st, WNOHANG);
    if (r == pid_) { pid_ = -1; return false; }
    return true;
  }

  // SIGKILL the whole group and reap the zombie. Idempotent.
  void kill_tree() {
    if (pid_ > 0) {
      ::kill(-pid_, SIGKILL);
      ::kill(pid_, SIGKILL);
      int st;
      ::waitpid(pid_, &st, 0);
      pid_ = -1;
    }
    write_.reset();
    read_.reset();
    if (!profile_dir_.empty()) {
      std::error_code ec;
      std::filesystem::remove_all(profile_dir_, ec);
      profile_dir_.clear();
    }
  }

  Browser(Browser&& o) noexcept
      : pid_(o.pid_), write_(std::move(o.write_)), read_(std::move(o.read_)),
        profile_dir_(std::move(o.profile_dir_)) {
    o.pid_ = -1;
    o.profile_dir_.clear();
  }

 private:
  Browser() = default;
  pid_t pid_ = -1;
  Fd write_, read_;
  std::string profile_dir_;
};


// Virtual X server shared by the lanes. WebGL with a spoofed identity needs a LIVE display:
// without it the browser has no WebGL (a bot signal), and with a dead display glxtest waits for a
// ~4 s timeout on every startup. `-displayfd` picks a free number and reports when the server is
// ready, with no race between daemons.
class Xvfb {
 public:
  Xvfb(const Xvfb&) = delete;
  Xvfb& operator=(const Xvfb&) = delete;
  Xvfb(Xvfb&& o) noexcept : pid_(o.pid_), display_(std::move(o.display_)) { o.pid_ = -1; }
  ~Xvfb() { stop(); }

  // Normal case (Linux server): `-displayfd` picks a free number. If Xvfb dies without a word
  // (e.g. read-only /tmp/.X11-unix, as in WSLg), try explicit numbers: `-displayfd` also reports
  // when the requested display is ready.
  static Xvfb start(const std::string& screen = "1280x1024x24", int timeout_ms = 10000) {
    if (auto x = spawn("", screen, timeout_ms)) return std::move(*x);
    const int base = 100 + static_cast<int>(::getpid() % 40);
    for (int i = 0; i < 20; ++i) {
      if (auto x = spawn(":" + std::to_string(base + i), screen, timeout_ms)) return std::move(*x);
    }
    throw std::runtime_error("Xvfb did not start (is it installed? apt install xvfb)");
  }

 private:
  static std::optional<Xvfb> spawn(const std::string& display_arg, const std::string& screen, int timeout_ms) {
    int p[2];
    if (::pipe2(p, O_CLOEXEC) != 0) throw std::runtime_error(std::string("pipe2: ") + std::strerror(errno));
    Fd rd(p[0]);
    Fd wr(::fcntl(p[1], F_DUPFD_CLOEXEC, 10));
    ::close(p[1]);
    pid_t pid = ::fork();
    if (pid < 0) throw std::runtime_error(std::string("fork: ") + std::strerror(errno));
    if (pid == 0) {
      ::prctl(PR_SET_PDEATHSIG, SIGKILL);
      ::setpgid(0, 0);
      int dn = ::open("/dev/null", O_RDWR);
      if (dn >= 0) { ::dup2(dn, 0); ::dup2(dn, 1); ::dup2(dn, 2); }
      if (::dup2(wr.get(), 5) < 0) ::_exit(126);
      std::vector<const char*> argv{"Xvfb"};
      if (!display_arg.empty()) argv.push_back(display_arg.c_str());
      for (const char* a : {"-displayfd", "5", "-screen", "0"}) argv.push_back(a);
      argv.push_back(screen.c_str());
      for (const char* a : {"-nolisten", "tcp", "-noreset", "-ac"}) argv.push_back(a);
      argv.push_back(nullptr);
      ::execvp("Xvfb", const_cast<char* const*>(argv.data()));
      ::_exit(127);
    }
    wr.reset();
    Xvfb x;
    x.pid_ = pid;
    std::string num;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    while (num.find('\n') == std::string::npos) {
      auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now()).count();
      if (left <= 0) return std::nullopt;
      pollfd pf{rd.get(), POLLIN, 0};
      int r = ::poll(&pf, 1, static_cast<int>(left));
      if (r < 0 && errno == EINTR) continue;
      if (r <= 0) continue;
      char b[32];
      ssize_t n = ::read(rd.get(), b, sizeof b);
      if (n <= 0) return std::nullopt;  // died before reporting; the destructor of `x` reaps the process
      num.append(b, static_cast<size_t>(n));
    }
    x.display_ = ":" + num.substr(0, num.find('\n'));
    return x;
  }

 public:
  const std::string& display() const { return display_; }

  void stop() {
    if (pid_ > 0) {
      ::kill(-pid_, SIGKILL);
      ::kill(pid_, SIGKILL);
      int st;
      ::waitpid(pid_, &st, 0);
      pid_ = -1;
    }
  }
  pid_t pid() const { return pid_; }

 private:
  Xvfb() = default;
  pid_t pid_ = -1;
  std::string display_;
};

// ---- memory through /proc ---------------------------------------------------

inline std::vector<pid_t> descendants(pid_t root) {
  std::vector<pid_t> out{root}, todo{root};
  while (!todo.empty()) {
    pid_t p = todo.back();
    todo.pop_back();
    std::error_code ec;
    for (auto& t : std::filesystem::directory_iterator("/proc/" + std::to_string(p) + "/task", ec)) {
      std::ifstream f(t.path() / "children");
      pid_t c;
      while (f >> c) { out.push_back(c); todo.push_back(c); }
    }
  }
  return out;
}

struct Mem { double pss_mb = 0, anon_mb = 0; };

// Accumulated CPU (utime+stime) of a process, in seconds.
inline double cpu_seconds(pid_t pid) {
  std::ifstream f("/proc/" + std::to_string(pid) + "/stat");
  std::string line;
  std::getline(f, line);
  auto rp = line.rfind(')');
  if (rp == std::string::npos) return 0;
  unsigned long ut = 0, st = 0;
  // apos ")": state ppid pgrp session tty tpgid flags minflt cminflt majflt cmajflt utime stime
  if (std::sscanf(line.c_str() + rp + 2, "%*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %lu %lu", &ut, &st) != 2) return 0;
  return static_cast<double>(ut + st) / static_cast<double>(::sysconf(_SC_CLK_TCK));
}

inline double tree_cpu_seconds(pid_t root) {
  double t = 0;
  for (pid_t p : descendants(root)) t += cpu_seconds(p);
  return t;
}

inline Mem smaps_rollup(pid_t pid) {
  Mem m;
  std::ifstream f("/proc/" + std::to_string(pid) + "/smaps_rollup");
  std::string line;
  while (std::getline(f, line)) {
    double kb;
    if (line.rfind("Pss:", 0) == 0 && std::sscanf(line.c_str(), "Pss: %lf", &kb) == 1) m.pss_mb = kb / 1024;
    else if (line.rfind("Pss_Anon:", 0) == 0 && std::sscanf(line.c_str(), "Pss_Anon: %lf", &kb) == 1) m.anon_mb = kb / 1024;
  }
  return m;
}

inline std::string proc_role(pid_t pid) {
  std::ifstream f("/proc/" + std::to_string(pid) + "/cmdline");
  std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
  std::vector<std::string> parts;
  size_t i = 0;
  while (i < all.size()) {
    size_t j = all.find('\0', i);
    if (j == std::string::npos) j = all.size();
    parts.push_back(all.substr(i, j - i));
    i = j + 1;
  }
  if (parts.empty()) return "?";
  for (auto& p : parts) if (p == "-contentproc") return "child:" + parts.back();
  if (parts.size() == 1 && parts[0].find(' ') != std::string::npos) {  // argv rewritten into a single string
    if (parts[0].find("-contentproc") != std::string::npos) return "child:" + parts[0].substr(parts[0].rfind(' ') + 1);
  }
  return "main";
}

}  // namespace foxlane
