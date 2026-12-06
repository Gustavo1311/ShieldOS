#!/usr/bin/env python3
"""Builds the national holidays of every country for the Calendar, from the public Nager.Date data.

Usage: python3 tools/gen_holidays.py [first_year] [last_year]
Writes packages/shield-calendar/root/usr/share/holidays/<CC>.tsv: "yyyy-mm-dd<TAB>local name<TAB>English name"
and index.tsv: "<CC><TAB>English name of the country". Only holidays of the whole country (no regional ones).
Run it again to extend the years; the files are kept in git so the phone never asks the internet.
"""
import json
import os
import sys
import time
import urllib.request

API = "https://date.nager.at/api/v3"
OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "packages", "shield-calendar", "root", "usr", "share", "holidays")


def get(path):
    for attempt in range(5):
        try:
            req = urllib.request.Request(API + path, headers={"User-Agent": "shield-os-holidays-generator"})
            with urllib.request.urlopen(req, timeout=30) as r:
                body = r.read()
                return json.loads(body) if body else []
        except Exception as e:  # noqa: BLE001 - retried, then reported
            if getattr(e, "code", 0) == 404:
                return []
            time.sleep(2 + attempt * 3)
    raise SystemExit("failed: " + path)


def clean(s):
    return " ".join((s or "").replace("\t", " ").split())


def main():
    first = int(sys.argv[1]) if len(sys.argv) > 1 else 2024
    last = int(sys.argv[2]) if len(sys.argv) > 2 else 2040
    os.makedirs(OUT, exist_ok=True)
    countries = sorted(get("/AvailableCountries"), key=lambda c: c["countryCode"])
    with open(os.path.join(OUT, "index.tsv"), "w", encoding="utf-8") as f:
        for c in countries:
            f.write(f"{c['countryCode']}\t{clean(c['name'])}\n")
    for c in countries:
        cc = c["countryCode"]
        lines = []
        for y in range(first, last + 1):
            for h in get(f"/PublicHolidays/{y}/{cc}"):
                if not h.get("global", True):
                    continue
                line = f"{h['date']}\t{clean(h.get('localName')) or clean(h.get('name'))}\t{clean(h.get('name'))}"
                if line not in lines:
                    lines.append(line)
            time.sleep(0.12)
        with open(os.path.join(OUT, cc + ".tsv"), "w", encoding="utf-8") as f:
            f.write("".join(l + "\n" for l in lines))
        print(cc, len(lines), flush=True)


if __name__ == "__main__":
    main()
