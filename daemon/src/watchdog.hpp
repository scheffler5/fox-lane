// SPDX-License-Identifier: Apache-2.0
#pragma once
// Watchdog: runs in its own thread and only uses /proc and kill() (never touches Juggler).
//  deadline_s  : time limit for the task; exceeded -> kill the whole tree, exit 124
//  mem_limit_mb: PSS limit for the tree; exceeded -> kill only the heaviest content (tab) process
//                (the page "crashes", browser and session carry on); if it persists, kill all, exit 125
#include <sys/types.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <thread>

#include "proc.hpp"

namespace foxlane {

class Watchdog {
 public:
  Watchdog(pid_t root, int deadline_s, int mem_limit_mb, bool exit_process = true) : root_(root), exit_process_(exit_process) {
    if (deadline_s <= 0 && mem_limit_mb <= 0) return;
    th_ = std::thread([=, this] {
      const auto t0 = std::chrono::steady_clock::now();
      int strikes = 0;
      while (!stop_) {
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (stop_) break;
        if (deadline_s > 0 && std::chrono::steady_clock::now() - t0 > std::chrono::seconds(deadline_s)) {
          std::fprintf(stderr, "[watchdog] deadline of %d s exceeded: killing the process tree\n", deadline_s);
          die(124);
        }
        if (mem_limit_mb > 0) {
          double total = 0, worst = 0; pid_t worst_pid = 0;
          for (pid_t p : descendants(root_)) {
            double pss = smaps_rollup(p).pss_mb;
            total += pss;
            if (proc_role(p) == "child:tab" && pss > worst) { worst = pss; worst_pid = p; }
          }
          if (total > mem_limit_mb) {
            ++strikes;
            if (worst_pid && strikes <= 2) {
              std::fprintf(stderr, "[watchdog] %0.f MB > limit %d MB: killing only content process %d (%0.f MB)\n",
                           total, mem_limit_mb, (int)worst_pid, worst);
              ::kill(worst_pid, SIGKILL);
              killed_content_++;
            } else {
              std::fprintf(stderr, "[watchdog] memory limit still exceeded (%0.f MB): killing the process tree\n", total);
              die(125);
            }
          } else {
            strikes = 0;
          }
        }
      }
    });
  }
  ~Watchdog() { stop_ = true; if (th_.joinable()) th_.join(); }
  int killed_content() const { return killed_content_; }

 private:
  void die(int code) {
    ::kill(-root_, SIGKILL);
    ::kill(root_, SIGKILL);
    if (exit_process_) std::_Exit(code);
    stop_ = true;  // server mode: only the lane dies, the daemon carries on
  }
  pid_t root_;
  bool exit_process_;
  std::atomic<bool> stop_{false};
  std::atomic<int> killed_content_{0};
  std::thread th_;
};

}  // namespace foxlane
