# Distribution

Status: **nothing has been released yet.** This is the plan.

## What lives where

| Artifact | Where | License |
|---|---|---|
| Daemon source, tools, docs | git repository | Apache-2.0 |
| Browser patches | git repository, `patches/` | MPL-2.0 |
| Rebuilt browser binary | GitHub Releases, not git | MPL-2.0 (Firefox/Camoufox) and third-party licenses |

## Publishing a browser build

The binary is Firefox plus Camoufox plus our patches. To redistribute it:

1. State the exact source: upstream Camoufox commit `18b9d65` (Firefox 159.0 beta.35), the patches
   in `patches/`, and the build configuration. MPL-2.0 requires that recipients can get the source.
2. Ship a Linux x86_64 archive with a SHA-256 checksum and the upstream license files.
3. Do not use Mozilla names or logos as branding for the build.
4. **Do not bundle the fonts or add-ons** found in the upstream release bundle. The font set includes
   Windows and macOS fonts that we have no right to redistribute. Users should fetch those from the
   upstream project and place them next to the build.
5. Release only a build that has passed the memory, startup and Turnstile comparisons against the
   current one. The LTO + PGO build has been measured for page load, not yet for memory under the daemon or Turnstile.

## Still missing

- A `scripts/build.sh` that reproduces the build from a clean checkout.
- A packaging script that produces the archive without the excluded assets, tested on a clean machine.
