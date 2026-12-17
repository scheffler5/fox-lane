#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Generate the browser launch file (base.json) and N per-context identities (ctx/*.json)
for foxlane, using the same code path as Camoucat's AsyncNewContext.

usage: gen_context_ids.py OUT_DIR N /path/to/camoucat-bin   (needs an X display, e.g. xvfb-run)
"""
import asyncio, json, os, sys
from camoucat import AsyncCamoufox
from camoucore.camoucat.addons import DefaultAddons
from camoucore.camoucat.fingerprints import generate_context_fingerprint
from camoucore.camoucat.utils import context_identity, launch_options, new_context_options

# Native tracking protection replaces the bundled ad blocker; the rest trims in-memory caches.
PREFS = {
    "privacy.trackingprotection.enabled": True,
    "privacy.trackingprotection.socialtracking.enabled": True,
    "privacy.trackingprotection.fingerprinting.enabled": True,
    "privacy.trackingprotection.cryptomining.enabled": True,
    "browser.sessionhistory.max_total_viewers": 0,
    "browser.cache.memory.capacity": 16384,
    "image.mem.max_decoded_image_kb": 20480,
}


async def main(out: str, n: int, exe: str, locale: str = "en-US") -> None:
    kw = dict(headless=False, i_know_what_im_doing=True, executable_path=exe, locale=locale,
              firefox_user_prefs=PREFS, exclude_addons=[DefaultAddons.UBO])
    os.makedirs(f"{out}/ctx", exist_ok=True)
    with open(f"{out}/base.json", "w") as f:
        json.dump(launch_options(**kw), f, default=str)
    async with AsyncCamoufox(**kw) as browser:
        version = browser.version.split(".", 1)[0]
        for i in range(n):
            os_name, webgl = context_identity(browser, None, None)
            fp = generate_context_fingerprint(os=os_name, ff_version=version, webgl_config=webgl, locale=locale)
            with open(f"{out}/ctx/id_{i:02d}.json", "w") as f:
                json.dump({"init_script": fp["init_script"],
                           "context_options": new_context_options(fp, {}, None, None)}, f)


if __name__ == "__main__":
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    asyncio.run(main(sys.argv[1], int(sys.argv[2]), sys.argv[3], *sys.argv[4:5]))
