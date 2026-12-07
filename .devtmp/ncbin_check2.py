import sys, urllib.request
sys.path.insert(0, r"web_tools/webmaster")
import ncbin
data = urllib.request.urlopen("http://127.0.0.1:8011/api/file?path=/cache/state.ncst", timeout=30).read()
body = data[26:]
recs, errs, pos = ncbin._parse_tlv(body, 11)
buf = bytearray()
for r in recs:
    buf.append(int(r["type"]))
    buf += ncbin._varint_bytes(int(r["key"], 16))
    buf += ncbin._varint_bytes(int(r["len"]))
    buf += ncbin._record_value_bytes(r) or b""
print("body", len(body), "rebuilt", len(buf), "same", bytes(buf) == body, "pos", pos, "errs", errs)
if bytes(buf) != body:
    for i in range(min(len(buf), len(body))):
        if buf[i] != body[i]:
            print("diff at", i, hex(buf[i]), hex(body[i])); break
print("crc body", hex(ncbin._crc32(body)))
print("header src", hex(0x2caa84b5))
