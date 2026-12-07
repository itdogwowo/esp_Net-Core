import io
p = r"firmware/main/nc_wifi.c"
lines = open(p, encoding="utf-8").read().split("\n")
# 找起點：憑證區塊註解；終點：連線／掃描區塊註解
i0 = next(i for i,l in enumerate(lines) if l.startswith("// ── NVS 憑證"))
i1 = next(i for i,l in enumerate(lines) if l.startswith("// ── 連線 / 掃描"))
print("cut", i0+1, "..", i1, "->", repr(lines[i0]), repr(lines[i1-1]))
del lines[i0:i1]
open(p, "w", encoding="utf-8", newline="\n").write("\n".join(lines))
print("new lines", len(lines))
for i in range(i0-3, i0+6):
    print(i+1, lines[i])
