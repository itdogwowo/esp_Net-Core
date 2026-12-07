import urllib.request, json, time
p = r"artifacts/ESP32-S3-Control-Panel-F.bin"
data = open(p, "rb").read()
print("bin", len(data))
url = "http://127.0.0.1:8011/api/firmware?apply=1&expect_chip=esp32s3"
req = urllib.request.Request(url, data=data, method="POST",
                             headers={"Content-Type": "application/octet-stream"})
t0 = time.time()
try:
    with urllib.request.urlopen(req, timeout=300) as r:
        print("status", r.status, "elapsed %.1fs" % (time.time()-t0))
        print(r.read().decode()[:600])
except Exception as e:
    print("ERR", e, "elapsed %.1fs" % (time.time()-t0))
    try:
        print(e.read().decode()[:600])
    except Exception:
        pass
