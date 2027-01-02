#!/usr/bin/env python3
"""LVGL binfont v1 工具：parse／bit-exact re-encode／由系統字型補 glyph。

用途：`zh_hant_16.bin` 係子集字型（cmap 1213），遇到缺字（例如夜鶯模式名的
甦／覺／戰）要補 glyph，又唔想整個字型重新生成（會令其餘 1213 個字走樣）。

做法：
  1. 先用 `roundtrip` 證明 re-encode 保留全部 glyph（gid／metrics／bitmap 逐個相同）、
     原 loca 格式（head[34]）同 kern table；cmap 會重建成 SPARSE_FULL，所以成個檔
     唔一定 byte-identical（舊版寫 u32 loca 但 head 仍寫 0 → zh_hant_12 全部 glyph
     錯位；亦會丟 kern；2027-01-02 修）；
  2. 再用 `extend` 由 TTC／TTF（Pillow 讀）render 缺失字，append 新 glyph
     （gid 跟 codepoint 排序）＋重建 cmap（ASCII FORMAT0_TINY；其餘用一個
     SPARSE_FULL 表，glyph_id_ofs_list 明確指去 gid）。
     ⚠ 唔可以將新字另開一個 SPARSE_TINY 表放喺後面：舊大表的 range 已經覆蓋
     新字碼點，LVGL `get_glyph_dsc_id()` 喺第一個覆蓋到嘅表搵唔到就即刻 return 0，
     唔會再試下一個表 → 新字永遠係方格（甦／覺／戰 就係咁中招）。
  ⚠ LVGL binfont loader 用「table size 直接串住」搵下一個 table（冇 align4）；
    所以每個 table size 一定要 4-byte 對齊（包括 padding），否則真機 load 失敗
    → UI 會 fallback demo 測試頁。呢個 script 已經照呢個規矩寫。

用法：
  python3 tools/ui_font_extend.py roundtrip <base.bin> <out.bin>
  python3 tools/ui_font_extend.py extend <base.bin> <out.bin> <ttc_path> <ttc_index> <chars>

12px（zh_hant_12）注意：`advance_width_format=1` 係 FP12.4（raw = px × 16）——
新 glyph 要寫 raw=192 而唔係 12；另外新 glyph 垂直位置要跟 12px 現有
Pillow mask top（3→ofs_y 0、4→ofs_y 1），唔可以照 16px 用 ofs_y=2。

（需要 Pillow；host 用 bundled python 有。）
"""

import struct

TAG_HEAD=0x68656164; TAG_CMAP=0x636d6170; TAG_LOCA=0x6c6f6361; TAG_GLYF=0x676c7966
def align4(n): return (n+3)&~3

class BR:
    def __init__(self,d,bo): self.d=d; self.p=bo*8
    def bits(self,n):
        v=0
        for _ in range(n):
            i=self.p>>3; v=(v<<1)|((self.d[i]>>(7-(self.p&7)))&1); self.p+=1
        return v
    def sbits(self,n):
        v=self.bits(n); s=1<<(n-1)
        return v-(s<<1) if v&s else v

class BW:
    def __init__(self): self.b=[]
    def bits(self,v,n):
        for i in range(n-1,-1,-1): self.b.append((v>>i)&1)
    def sbits(self,v,n): self.bits(v & ((1<<n)-1), n)
    def bytes(self):
        out=bytearray(); acc=n=0
        for bit in self.b:
            acc=(acc<<1)|bit; n+=1
            if n==8: out.append(acc); acc=n=0
        if n: out.append(acc<<(8-n))
        return bytes(out)

class BinFont:
    def __init__(self,path):
        self.b=open(path,'rb').read(); b=self.b
        u16=lambda o:struct.unpack_from('<H',b,o)[0]
        i16=lambda o:struct.unpack_from('<h',b,o)[0]
        u32=lambda o:struct.unpack_from('<I',b,o)[0]
        self.u16,self.u32,self.i16=u16,u32,i16
        self.head_size=u32(0)
        self.version=u32(8); self.tables=u16(12); self.size=u16(14)
        self.ascent=u16(16); self.descent=i16(18)
        self.min_y=i16(26); self.max_y=i16(28); self.default_adv=u16(30)
        self.loc_fmt=b[34]; self.adv_fmt=b[36]; self.bpp=b[37]
        self.xy_bits=b[38]; self.wh_bits=b[39]; self.adv_bits=b[40]
        self.cmap_off=self._find(TAG_CMAP,48)
        self.loca_off=self._find(TAG_LOCA,self.cmap_off+align4(u32(self.cmap_off)))
        self.glyf_off=self._find(TAG_GLYF,self.loca_off+align4(u32(self.loca_off)))
        self.kern_table=None
        o=self.head_size
        while o+8<=len(self.b):
            size=self.u32(o); tag=self.b[o+4:o+8]
            if size==0: break
            if tag==b'kern':
                self.kern_table=bytes(self.b[o:o+align4(size)])
                break
            o+=align4(size)
        self._cmap(); self._glyf()
    def _find(self,tag,start):
        o=start
        while o<len(self.b)-8:
            size=self.u32(o); 
            if size==0: break
            t=(self.b[o+4]<<24)|(self.b[o+5]<<16)|(self.b[o+6]<<8)|self.b[o+7]
            if t==tag: return o
            o+=align4(size)
        raise ValueError('table not found')
    def _cmap(self):
        off=self.cmap_off; n=self.u32(off+8)
        self.cmap_count=n; self.cmap_headers=[]; self.code2gid={}
        for i in range(n):
            h=off+12+i*16
            doff=self.u32(h); start=self.u32(h+4); rlen=self.u16(h+8)
            gid0=self.u16(h+10); total=self.u16(h+12); fmt=self.b[h+14]
            self.cmap_headers.append((doff,start,rlen,gid0,total,fmt))
            d=off+doff
            if fmt==2:
                for k in range(rlen): self.code2gid[start+k]=gid0+k
            elif fmt==0:
                for k in range(rlen):
                    delta=self.b[d+k]
                    if delta: self.code2gid[start+k]=gid0+delta
            elif fmt==1:
                for k in range(total):
                    self.code2gid[start+self.u16(d+k*2)]=gid0+self.u16(d+total*2+k*2)
            elif fmt==3:
                for k in range(total):
                    self.code2gid[start+self.u16(d+k*2)]=gid0+k
            else: raise ValueError('fmt %d'%fmt)
    def _glyf(self):
        off=self.loca_off; b=self.b; count=self.u32(off+8); self.loca_count=count; self.glyph_count=count
        base=off+12
        self.offsets=[self.u16(base+i*2) if self.loc_fmt==0 else self.u32(base+i*4) for i in range(count)]
        glyf_end=self.u32(self.glyf_off)
        self.glyphs={}
        mono=self.default_adv>0
        for gid in range(1,count):
            at=self.glyf_off+self.offsets[gid]
            r=BR(b,at)
            adv=self.default_adv if mono else r.bits(self.adv_bits)
            x=r.sbits(self.xy_bits); y=r.sbits(self.xy_bits)
            w=r.bits(self.wh_bits); h=r.bits(self.wh_bits)
            n=w*h; maxv=(1<<self.bpp)-1; px=bytearray(n)
            for p in range(n):
                v=r.bits(self.bpp); px[p]=(v*255)//maxv
            self.glyphs[gid]={'adv':adv,'x':x,'y':y,'w':w,'h':h,'px':bytes(px)}
    def enc_glyph(self,g):
        mono=self.default_adv>0
        w=BW()
        if not mono: w.bits(g['adv'],self.adv_bits)
        w.sbits(g['x'],self.xy_bits); w.sbits(g['y'],self.xy_bits)
        w.bits(g['w'],self.wh_bits); w.bits(g['h'],self.wh_bits)
        maxv=(1<<self.bpp)-1
        for p in g['px']:
            w.bits((p*maxv+127)//255,self.bpp)
        return w.bytes()

def table(tag,payload):
    size=8+len(payload)
    pad=(-size)%4
    hdr=struct.pack('<I',size+pad)+struct.pack('>I',tag)
    return hdr+payload+b'\x00'*pad

def build(f, glyphs_new, codes_new, out):
    """glyphs_new: list of dicts (adv,x,y,w,h,px); codes_new: matching codepoints."""
    b=f.b
    # 1) glyf + loca
    # loca 的 offset 相對 glyf table 起點（含 8 B 的 size+tag）→ 第一個 glyph 由 8 開始。
    total_gids=f.glyph_count+len(glyphs_new)
    glyf=bytearray()
    starts=[8]
    cur=8
    for gid in range(1,f.glyph_count):
        starts.append(cur)
        if gid in f.glyphs:
            blob=f.enc_glyph(f.glyphs[gid]); glyf+=blob; cur+=len(blob)
    blobs=[]
    for gid in range(1,f.glyph_count):
        blobs.append(f.enc_glyph(f.glyphs[gid]) if gid in f.glyphs else b'')
    order=sorted(range(len(glyphs_new)), key=lambda i: codes_new[i])
    blobs += [f.enc_glyph(glyphs_new[i]) for i in order]
    starts=[8]
    cur=8
    for blob in blobs:
        starts.append(cur); cur+=len(blob)
    glyf=b''.join(blobs)
    while len(glyf)%4: glyf+=b'\x00'
    assert len(starts)==total_gids, (len(starts), total_gids)
    # loca 格式要跟 head[34]（index_to_loc_format）：zh_hant_12 原檔係 0（u16）；
    # 舊版工具永遠寫 u32 但冇改 head → LVGL 讀 u16 錯位，全部 glyph 向前移（實測
    # extend zh_hant_12 之後 gid1 變咗新字、所有中文字錯位）。offset 細過 64K 用
    # u16、否則寫 u32 並同步改 head[34]=1。
    head=bytearray(b[:f.head_size])
    if f.head_size <= 34:
        raise SystemExit('head 太短，改唔到 index_to_loc_format')
    if starts[-1] <= 0xFFFF:
        head[34]=0
        loca_payload=struct.pack('<I',total_gids)+b''.join(struct.pack('<H',o) for o in starts)
    else:
        head[34]=1
        loca_payload=struct.pack('<I',total_gids)+b''.join(struct.pack('<I',o) for o in starts)
    # 2) cmap：ASCII FORMAT0_TINY ＋ 其餘一個 SPARSE_FULL（明確 glyph_id_ofs）。
    # 唔可以將新字另開 sparse 表：舊大表 range 覆蓋到新碼點但 list 冇佢，
    # LVGL 喺第一張覆蓋到嘅表搵唔到就 return 0，唔會再試後面嘅表（方格根因）。
    code2gid=dict(f.code2gid)
    if glyphs_new:
        order=sorted(range(len(glyphs_new)), key=lambda i: codes_new[i])
        for rank,i in enumerate(order):
            code2gid[codes_new[i]]=f.glyph_count+rank
    ascii_codes=sorted(c for c in code2gid if 0x20<=c<=0x7E)
    if not (len(ascii_codes)==95 and all(code2gid[c]==1+i for i,c in enumerate(ascii_codes))):
        raise SystemExit('ASCII cmap 唔係 0x20..0x7E → gid 1..95；唔可以自動重建')
    rest=sorted(c for c in code2gid if c>0x7E)
    if not rest:
        raise SystemExit('冇非 ASCII 字，唔支援')
    rs=rest[0]; maxc=rest[-1]; rlen=maxc-rs+1
    if rlen>0xFFFF or max(code2gid[c] for c in rest)-min(code2gid[c] for c in rest)>0xFFFF:
        raise SystemExit('non-ASCII cmap span 超過 u16，要手動分表')
    gid0=min(code2gid[c] for c in rest)
    data=b''.join(struct.pack('<H',c-rs) for c in rest)
    data+=b''.join(struct.pack('<H',code2gid[c]-gid0) for c in rest)
    hdr0=struct.pack('<IIHHHBB',44,0x20,95,1,95,2,0)
    hdr1=struct.pack('<IIHHHBB',44,rs,rlen,gid0,len(rest),1,0)  # SPARSE_FULL
    payload=struct.pack('<I',2)+hdr0+hdr1+data
    size=8+len(payload); pad=(-size)%4
    cmap_tbl=struct.pack('<I',size+pad)+b'cmap'+payload+b'\x00'*pad
    # 3) assemble
    # kern table 要保留（zh_hant_12 有 2,704 B kern；舊版工具靜靜丟咗）。新 glyph
    # 只 append 喺尾，原有 glyph id 唔變，所以原 kern 的 pair id 仍然有效；
    # LVGL loader 要求 kern 緊接 glyf 之後（glyph_start＋glyph_length）。
    out_bytes=(bytes(head)+cmap_tbl+table(TAG_LOCA,loca_payload)+
               table(TAG_GLYF,bytes(glyf))+(f.kern_table or b''))
    open(out,'wb').write(out_bytes)
    return out_bytes

if __name__=='__main__':
    import sys
    from PIL import ImageFont
    if len(sys.argv)<3:
        print(__doc__); raise SystemExit(1)
    mode=sys.argv[1]
    base=BinFont(sys.argv[2]); out=sys.argv[3]
    if mode=='roundtrip':
        data=build(base,[],[],out)
        print('roundtrip identical:', data==base.b, 'size', len(data))
    elif mode=='extend':
        ttc, idx, chars = sys.argv[4], int(sys.argv[5]), sys.argv[6]
        font=ImageFont.truetype(ttc, base.size, index=idx)
        glyphs=[]; codes=[]
        for ch in chars:
            try: mask,off=font.getmask2(ch,mode='L')
            except Exception: mask=font.getmask(ch,mode='L'); off=(0,0)
            w,h=mask.size
            # ofs_y 對齊現有 CJK glyph（ascent - ofs_y - h = y）。
            # 16px：既有 CJK glyph 用 ofs_y=2；12px：Pillow mask top 3→ofs_y 0、
            # 4→ofs_y 1（對齊 zh_hant_12 現有 維／修／醒／甦／戰 等）。
            if base.size <= 12:
                target = max(0, min(1, off[1] - 3))
                y = base.ascent - target - h
            else:
                y = base.ascent - 2 - h
            # zh_hant_12 用 advance_width_format=1（FP12.4，raw=px×16）；16px 係直接 px。
            raw_adv = base.size * 16 if base.adv_fmt == 1 else base.size
            glyphs.append({'adv':raw_adv,'x':off[0],'y':y,'w':w,'h':h,'px':bytes(mask)})
            codes.append(ord(ch))
        data=build(base,glyphs,codes,out)
        print('extended', len(data),'B; cmap', len(base.code2gid)+len(codes))
    else:
        print(__doc__); raise SystemExit(1)
