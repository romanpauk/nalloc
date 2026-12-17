#
# This file is part of nalloc project <https://github.com/romanpauk/nalloc>
#
# See LICENSE for license and copyright information
# SPDX-License-Identifier: MIT
#

import json

records = [{"id": i, "name": "user%d" % i,
            "tags": ["a%d" % (i % 17), "b%d" % (i % 31)],
            "nested": {"x": i, "y": str(i * 3)}} for i in range(300000)]
text = json.dumps(records)
parsed = json.loads(text)
by_name = {record["name"]: record for record in parsed}
print(len(by_name), len(text))
