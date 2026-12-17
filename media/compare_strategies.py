# SPDX-License-Identifier: Apache-2.0
"""Full download then transcribe, against transcribe-while-downloading, on the same URLs, alternating.

  python compare_strategies.py URL [URL ...]     (run next to worker.py; MEDIA_NO_PROXY=1 or MEDIA_PROXY)
"""
import os
import shutil
import statistics
import sys
import tempfile
import time

import worker

VARIANTS = [(s, int(b)) for s, b in (v.split(":") for v in os.environ.get("VARIANTS", "full:120 stream:60 stream:120 stream:300").split())]
REPS = 3


def main():
    worker.pipeline()  # model load is not part of the comparison
    for url in sys.argv[1:]:
        results = {v: [] for v in VARIANTS}
        for rep in range(REPS):
            for strategy, block in VARIANTS:
                worker.CACHE = tempfile.mkdtemp()  # no cache between runs
                t = time.time()
                try:
                    data = worker.acquire(url, "", strategy, False, block)
                    total = time.time() - t
                    words = sum(len(s[1].split()) for s in data["segments"])
                    results[strategy, block].append((total, data["timings"], words))
                    print(f"{strategy:6} {block:3}s rep{rep} {total:6.1f}s words={words} {data['timings']}", flush=True)
                except Exception as e:
                    print(f"{strategy} {block} failed: {e}", flush=True)
                shutil.rmtree(worker.CACHE, ignore_errors=True)
        print(f"== {url}")
        for (strategy, block), rows in results.items():
            if not rows:
                continue
            first = [r[1].get("first_text_s") for r in rows if r[1].get("first_text_s")]
            first_s = f"  first text {statistics.median(first):.1f}s (+find {statistics.median(r[1]['find_s'] for r in rows):.1f}s)" if first else ""
            print(f"   {strategy:6} {block:3}s  total median {statistics.median(r[0] for r in rows):5.1f}s{first_s}  words {rows[0][2]}")


if __name__ == "__main__":
    main()
