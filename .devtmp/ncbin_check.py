import sys, urllib.request, json
sys.path.insert(0, r"web_tools/webmaster")
url = "http://127.0.0.1:8011/api/file?path=/cache/state.ncst"
data = urllib.request.urlopen(url, timeout=30).read()
print("bytes", len(data), data[:8])
import ncbin
r = ncbin.parse(data, "/cache/state.ncst")
print("magic", r["magic"], "kind", r["kind"], "valid", r["valid"])
print("header", r["header"])
print("payload_crc_ok", r["payload_crc_ok"], "value_crc", r["value_crc"], "src_hash_ok", r["src_hash_ok"])
print("warnings", r["warnings"])
print("stats", r["stats"])
print("nrec", len(r["records"]))
print("r1", json.dumps(r["records"][0], ensure_ascii=False))
