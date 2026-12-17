#
# This file is part of nalloc project <https://github.com/romanpauk/nalloc>
#
# See LICENSE for license and copyright information
# SPDX-License-Identifier: MIT
#

"""The Python workload: dicts, lists, strings and tuples built, transformed and
dropped, a JSON round trip and sorting, the way a data-processing script does."""

import json
import random

rng = random.Random(1)
records = []
for i in range(300_000):
    records.append({"id": i, "name": f"item-{rng.randrange(50_000)}",
                    "tags": [f"t{rng.randrange(100)}" for _ in range(3)],
                    "score": rng.random()})
by_name = {}
for record in records:
    by_name.setdefault(record["name"], []).append(record)
text = json.dumps(records)
again = json.loads(text)
top = sorted(again, key=lambda r: (r["score"], r["id"]))[:1000]
counts = {}
for record in again:
    for tag in record["tags"]:
        counts[tag] = counts.get(tag, 0) + 1
pairs = sorted((v, k) for k, v in counts.items())
print(len(by_name), len(top), pairs[0][0] > 0)
