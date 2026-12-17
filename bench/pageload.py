# SPDX-License-Identifier: Apache-2.0
"""Cost of loading one page, per browser build, with no automation attached.

Each run starts a fresh profile on its own Xvfb, inside its own cgroup, opens one URL from the command
line and watches it for WINDOW seconds. CPU is the cgroup's usage_usec (includes processes that exited),
memory is PSS summed over the cgroup at the end. Needs root and cgroup v2.

  python pageload.py OUT.jsonl REPS name=/path/to/binary [name=/path ...]
"""
import json, os, shutil, statistics, subprocess, sys, tempfile, time

WINDOW = 20
SITES = ["about:blank", "https://example.com/", "https://en.wikipedia.org/wiki/Gecko_(software)",
         "https://www.bbc.com/news", "https://news.ycombinator.com/",
         "https://developer.mozilla.org/en-US/docs/Web/API/MutationObserver",
         "https://docs.python.org/3/library/asyncio.html", "https://github.com/daijro/camoufox"]
# only silences first-run pages, updates and telemetry; identical for every browser
PREFS = {"browser.shell.checkDefaultBrowser": False, "browser.aboutwelcome.enabled": False,
         "browser.startup.homepage_override.mstone": "ignore", "trailhead.firstrun.didSeeAboutWelcome": True,
         "datareporting.policy.dataSubmissionEnabled": False, "toolkit.telemetry.reportingpolicy.firstRun": False,
         "app.update.disabledForTesting": True, "browser.startup.page": 0, "startup.homepage_welcome_url": "",
         "startup.homepage_welcome_url.additional": "", "termsofuse.bypassNotification": True}
CG = "/sys/fs/cgroup/pageload"


def pids():
    return [int(x) for x in open(CG + "/cgroup.procs").read().split()]


def cpu_s():
    return int(open(CG + "/cpu.stat").read().split()[1]) / 1e6


def pss_mb():
    total = 0
    for p in pids():
        try:
            for line in open(f"/proc/{p}/smaps_rollup"):
                if line.startswith("Pss:"):
                    total += int(line.split()[1])
        except OSError:
            pass
    return total / 1024


def browser_env(display, home):
    # Where a Wayland compositor is around (WSLg), Firefox prefers it to DISPLAY and can hang at startup.
    env = {k: v for k, v in os.environ.items() if k != "WAYLAND_DISPLAY"}
    return {**env, "DISPLAY": display, "HOME": home, "MOZ_ENABLE_WAYLAND": "0", "GDK_BACKEND": "x11", "MOZ_CRASHREPORTER_DISABLE": "1"}


def run(binary, url, display, extra_prefs):
    profile = tempfile.mkdtemp(prefix="pl-")
    if "chrom" in os.path.basename(binary):  # Chrome or Chromium; the sandbox is off because this runs as root
        args = ["--user-data-dir=" + profile, "--no-first-run", "--no-default-browser-check", "--no-sandbox",
                "--password-store=basic", "--ozone-platform=x11", url]
    else:
        args = ["--no-remote", "--profile", profile, url]
    with open(profile + "/user.js", "w") as f:
        for k, v in {**PREFS, **extra_prefs}.items():
            f.write(f"user_pref({json.dumps(k)}, {json.dumps(v)});\n")
    os.makedirs(CG, exist_ok=True)
    before = cpu_s()
    env = browser_env(display, profile)
    # Chrome asks systemd over D-Bus to move itself into its own cgroup, which would hide it from the measurement
    env["DBUS_SESSION_BUS_ADDRESS"] = "disabled:"
    p = subprocess.Popen(["sh", "-c", f'echo $$ > {CG}/cgroup.procs; exec "$0" "$@"', binary, *args],
                         env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.time()
    last, last_t, busy_until = before, t0, 0.0
    while time.time() - t0 < WINDOW:
        time.sleep(0.5)
        now, c = time.time(), cpu_s()
        if (c - last) / (now - last_t) > 0.25:  # more than a quarter of a core
            busy_until = now - t0
        last, last_t = c, now
    result = {"cpu_s": round(cpu_s() - before, 2), "pss_mb": round(pss_mb()), "busy_until_s": round(busy_until, 1),
              "procs": len(pids()), "alive": p.poll() is None}
    # A browser that never started its content processes must not be reported as a cheap one.
    result["valid"] = result["alive"] and (url == "about:blank" or (result["pss_mb"] > 80 and result["procs"] > 2))
    open(CG + "/cgroup.kill", "w").write("1")
    p.wait()
    time.sleep(1.5)
    shutil.rmtree(profile, ignore_errors=True)
    return result


def main():
    out, reps = sys.argv[1], int(sys.argv[2])
    browsers = dict(a.split("=", 1) for a in sys.argv[3:])
    prefs = json.load(open(os.environ["EXTRA_PREFS"])) if os.environ.get("EXTRA_PREFS") else {}
    display = ":95"
    x = subprocess.Popen(["Xvfb", display, "-screen", "0", "1920x1080x24", "-nolisten", "tcp"],
                         stderr=subprocess.DEVNULL)
    time.sleep(2)
    rows = []
    with open(out, "w") as f:
        for rep in range(reps):
            for site in SITES:
                for name, binary in browsers.items():  # interleaved, so drift hits every build alike
                    # a name ending in "+prefs" also gets the preferences in EXTRA_PREFS
                    row = {"browser": name, "site": site, "rep": rep,
                           **run(binary, site, display, prefs if name.endswith("+prefs") else {})}
                    rows.append(row)
                    f.write(json.dumps(row) + "\n")
                    f.flush()
            print("rep", rep + 1, "done", flush=True)
    x.kill()
    for site in SITES:
        print("\n" + site)
        for name in browsers:
            r = [w for w in rows if w["site"] == site and w["browser"] == name and w["valid"]]
            if not r:
                print(f"  {name:14} no live run")
                continue
            col = lambda k: statistics.median(w[k] for w in r)
            rng = lambda k: f"{min(w[k] for w in r)}-{max(w[k] for w in r)}"
            print(f"  {name:14} cpu {col('cpu_s'):6.2f}s ({rng('cpu_s')})  pss {col('pss_mb'):5.0f} MB ({rng('pss_mb')})"
                  f"  busy {col('busy_until_s'):4.1f}s  n={len(r)}")


if __name__ == "__main__":
    main()
