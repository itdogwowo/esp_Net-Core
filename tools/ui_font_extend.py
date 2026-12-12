#!/usr/bin/env python3
"""LVGL binfont v1 工具：parse／bit-exact re-encode／由系統字型補 glyph。

用途：`zh_hant_16.bin` 係子集字型（cmap 1213），遇到缺字（例如夜鶯模式名的
甦／覺／戰）要補 glyph，又唔想整個字型重新生成（會令其餘 1213 個字走樣）。

做法：
  1. 先用 `roundtrip` 證明 re-encode 係 bit-exact（1213 glyph 全部 byte-identical）；
  2. 再用 `extend` 由 TTC／TTF（Pillow 讀）render 缺失字，append 新 glyph
     （gid 跟 codepoint 排序）＋新增 cmap subtable（SPARSE_TINY）。
  ⚠ LVGL binfont loader 用「table size 直接串住」搵下一個 table（冇 align4）；
    所以每個 table size 一定要 4-byte 對齊（包括 padding），否則真機 load 失敗
    → UI 會 fallback demo 測試頁。呢個 script 已經照呢個規矩寫。

用法：
  python3 tools/ui_font_extend.py roundtrip <base.bin> <out.bin>
  python3 tools/ui_font_extend.py extend <base.bin> <out.bin> <ttc_path> <ttc_index> <chars>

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
    loca_payload=struct.pack('<I',total_gids)+b''.join(struct.pack('<I',o) for o in starts)
    # 2) cmap: copy原表 payload, header data_off +16, append new subtable
    cmap_off=f.cmap_off; cmap_size=f.u32(cmap_off)
    n=f.cmap_count
    if not glyphs_new:
        cmap_payload=bytes(b[cmap_off+8:cmap_off+cmap_size])
        head=bytes(b[:f.head_size])
        out_bytes=head+table(TAG_CMAP,cmap_payload)+table(TAG_LOCA,loca_payload)+table(TAG_GLYF,bytes(glyf))
        open(out,'wb').write(out_bytes)
        return out_bytes
    data_region=cmap_off+12+n*16
    orig_data_len=cmap_size-8-4-n*16
    hdrs=[]
    for (doff,start,rlen,gid0,total,fmt) in f.cmap_headers:
        hdrs.append(struct.pack('<IIHHHBB',doff+16,start,rlen,gid0,total,fmt,0))
    codes=sorted(codes_new)
    rs=min(codes)
    new_data=b''.join(struct.pack('<H',c-rs) for c in codes)
    new_doff=12+16*n+16+orig_data_len
    # sparse cmap 的 range_length 一定要係 span（LVGL 用 rcp<range_length 先入 lookup）
    span=codes[-1]-rs+1
    hdrs.append(struct.pack('<IIHHHBB',new_doff,rs,span,f.glyph_count,len(codes),3,0))
    cmap_payload=struct.pack('<I',n+1)+b''.join(hdrs)+bytes(b[data_region:data_region+orig_data_len])+new_data
    # 3) assemble
    head=bytes(b[:f.head_size])
    out_bytes=head+table(TAG_CMAP,cmap_payload)+table(TAG_LOCA,loca_payload)+table(TAG_GLYF,bytes(glyf))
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
            # ofs_y 對齊現有 CJK glyph（ascent - ofs_y - h = y；ofs_y=2）
            glyphs.append({'adv':base.size,'x':off[0],'y':base.ascent-2-h,'w':w,'h':h,'px':bytes(mask)})
            codes.append(ord(ch))
        data=build(base,glyphs,codes,out)
        print('extended', len(data),'B; cmap', len(base.code2gid)+len(codes))
    else:
        print(__doc__); raise SystemExit(1)
