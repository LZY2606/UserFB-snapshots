#!/usr/bin/env python3
"""Generate a large inventory-sync response similar to what the edge
gateway receives from the catalog service.

usage: gen_inventory.py ITEMS [SEED [FORECAST_POINTS]] > out.json
"""
import json
import random
import sys


def main():
    items = int(sys.argv[1]) if len(sys.argv) > 1 else 3000
    rng = random.Random(int(sys.argv[2]) if len(sys.argv) > 2 else 1)
    points = int(sys.argv[3]) if len(sys.argv) > 3 else items * 4
    out = []
    for i in range(items):
        out.append({
            "sku": "SKU-%06d" % rng.randrange(10**6),
            "qty": rng.randrange(0, 100000),
            "price": round(rng.uniform(0.5, 9999.0), 2),
            "active": rng.random() < 0.8,
            "bins": [rng.randrange(1, 4096) for _ in range(rng.randrange(0, 4))],
            "note": None if rng.random() < 0.7 else "restock \"%d\"" % rng.randrange(100),
        })
    forecast = [round(rng.gauss(120.0, 35.0), 3) for _ in range(points)]
    doc = {"version": 3, "generated": 1733700000, "items": out,
           "forecast": forecast, "next": None}
    sys.stdout.write(json.dumps(doc, separators=(", ", ": ")))
    sys.stdout.write("\n")


if __name__ == "__main__":
    main()
