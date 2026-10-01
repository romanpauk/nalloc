import json

records = [{"id": i, "name": "user%d" % i,
            "tags": ["a%d" % (i % 17), "b%d" % (i % 31)],
            "nested": {"x": i, "y": str(i * 3)}} for i in range(300000)]
text = json.dumps(records)
parsed = json.loads(text)
by_name = {record["name"]: record for record in parsed}
print(len(by_name), len(text))
