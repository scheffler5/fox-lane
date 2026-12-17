# SPDX-License-Identifier: Apache-2.0
"""Summarise pageload.py rows. python analyze.py ROWS.jsonl [dropped row numbers, 0-based, ...]

Rows in flight while the harness was paused are passed as arguments and left out."""
import json
import statistics
import sys

rows = [json.loads(line) for i, line in enumerate(open(sys.argv[1])) if str(i) not in sys.argv[2:]]
browsers = list(dict.fromkeys(r["browser"] for r in rows))
sites = list(dict.fromkeys(r["site"] for r in rows))


def med(site, browser, key):
    values = [r[key] for r in rows if r["site"] == site and r["browser"] == browser and r.get("valid", r["alive"])]
    return statistics.median(values) if values else float("nan")


for key, label in (("cpu_s", "CPU seconds in the 20 s window"), ("pss_mb", "PSS MB at the end")):
    print(f"\n{label} (median)\n" + f"{'site':34}" + "".join(f"{b:>12}" for b in browsers))
    for site in sites:
        print(f"{site[8:42] or site:34}" + "".join(f"{med(site, b, key):12.1f}" for b in browsers))
    print(f"{'sum over sites':34}" + "".join(f"{sum(med(s, b, key) for s in sites):12.1f}" for b in browsers))
print(f"\n{len(rows)} rows used; rows left out as invalid: {sum(not r.get('valid', r['alive']) for r in rows)}")
