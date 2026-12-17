// SPDX-License-Identifier: Apache-2.0
#pragma once
// Launch helpers shared by the one-shot mode (main.cpp) and the server mode.
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include "juggler.hpp"
#include "proc.hpp"

namespace foxlane {

inline std::string make_profile(const json& prefs, const std::string& fixed_dir) {
  std::string dir;
  if (!fixed_dir.empty()) {
    std::filesystem::create_directories(fixed_dir);
    dir = fixed_dir;
  } else {
    char tmpl[] = "/tmp/foxlane-profile-XXXXXX";
    if (!::mkdtemp(tmpl)) throw std::runtime_error(std::string("mkdtemp: ") + std::strerror(errno));
    dir = tmpl;
  }
  std::ofstream u(dir + "/user.js");
  for (auto& [k, v] : prefs.items()) u << "user_pref(" << json(k).dump() << ", " << v.dump() << ");\n";
  return dir;
}

inline LaunchSpec spec_from(const json& o, const std::string& exe_override, const std::string& fixed_profile, const std::string& display) {
  LaunchSpec s;
  s.exe = exe_override.empty() ? o.at("executable_path").get<std::string>() : exe_override;
  s.profile_dir = make_profile(o.value("firefox_user_prefs", json::object()), fixed_profile);
  s.keep_profile = !fixed_profile.empty();
  if (o.value("firefox_user_prefs", json::object()).value("toolkit.legacyUserProfileCustomizations.stylesheets", false)) {
    std::filesystem::create_directories(s.profile_dir + "/chrome");
    std::ofstream(s.profile_dir + "/chrome/userContent.css") << "*,*::before,*::after{animation:none!important;transition:none!important;scroll-behavior:auto!important}\n";
  }
  s.args = {"-no-remote", "-headless", "-juggler-pipe", "-silent", "-profile", s.profile_dir};
  s.log_path = s.profile_dir + "/browser.log";
  const json env = o.value("env", json::object());  // copy: items() on a temporary would dangle
  for (auto& [k, v] : env.items()) {
    // DISPLAY/XAUTHORITY/WAYLAND_DISPLAY exported by the launcher point to an X server that is gone:
    // the daemon picks the display (its own, alive) and never inherits the launcher's.
    if (k == "DISPLAY" || k == "XAUTHORITY" || k == "WAYLAND_DISPLAY") continue;
    s.env.push_back(k + "=" + (v.is_string() ? v.get<std::string>() : v.dump()));
  }
  if (!display.empty()) {
    s.env.push_back("DISPLAY=" + display);
    // The access cookie belongs to the daemon's display, not the launcher's.
    if (const char* xa = std::getenv("XAUTHORITY"); xa && *xa) s.env.push_back(std::string("XAUTHORITY=") + xa);
  }
  return s;
}

// Per-tier policy. protected: nothing is changed (captcha/anti-bot see the browser as it is).
// lean: no animations (user CSS), animated images and autoplay off, low frame rate,
// no prefetch. Only for pages without a challenge: a captcha in the lean tier must be reopened as protected.
inline json lean_prefs() {
  return {{"layout.frame_rate", 10}, {"image.animation_mode", "none"}, {"media.autoplay.default", 5},
          {"media.autoplay.blocking_policy", 2}, {"network.prefetch-next", false}, {"network.dns.disablePrefetch", true},
          {"network.http.speculative-parallel-limit", 0}, {"toolkit.legacyUserProfileCustomizations.stylesheets", true}};
}

inline std::string host_of(const std::string& url) {
  auto p = url.find("://");
  std::string h = p == std::string::npos ? url : url.substr(p + 3);
  h = h.substr(0, h.find_first_of("/:?#"));
  return h;
}

inline bool host_matches(const std::string& host, const std::string& list) {  // comma-separated list; suffix match
  size_t i = 0;
  while (i <= list.size()) {
    size_t j = list.find(',', i);
    if (j == std::string::npos) j = list.size();
    std::string d = list.substr(i, j - i);
    if (!d.empty() && (host == d || (host.size() > d.size() && host.compare(host.size() - d.size() - 1, std::string::npos, "." + d) == 0))) return true;
    i = j + 1;
  }
  return false;
}


}  // namespace foxlane
