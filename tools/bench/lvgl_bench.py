import json, sys, time, struct
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from nc4_demux import open_serial, pack, Demux

PORT='/dev/cu.usbmodem1401'; CID=0x9830

def status_display(s, dm, timeout=3.0):
    s.write(pack(0x1101, struct.pack('<H', 7) + b'display', CID))
    end=time.time()+timeout
    while time.time()<end:
        d=s.read(4096)
        if not d: continue
        for k,v in dm.feed(d):
            if k=='frame' and v[0]==0x1102:
                n=struct.unpack_from('<H',v[1],0)[0]
                return json.loads(v[1][2:2+n].decode('utf-8','replace'))['display']
    return None

def enc(s, delta):
    lb=b'enc_delta'
    p=bytes([1,0])+struct.pack('<H',len(lb))+lb+struct.pack('<H',delta & 0xFFFF)
    s.write(pack(0x1401, p, CID))

def measure(dur=3.0):
    s=open_serial(PORT,115200); dm=Demux()
    time.sleep(0.3)
    d0=status_display(s,dm)
    if d0 is None:
        s.close(); return {'err':'no_status'}
    # idle 1s
    c0=d0['pipe']['cons']; t0=time.time(); time.sleep(1.0)
    d1=status_display(s,dm); idle_pages=(d1['pipe']['cons']-c0)/(time.time()-t0) if d1 else 0
    # scroll
    c0=d1['pipe']['cons']; t0=time.time(); lvmax=0; stmax=0
    end=time.time()+dur
    while time.time()<end:
        enc(s,2); time.sleep(0.03)
        if time.time()-t0 > 0.5:
            pass
    d2=None
    for _ in range(5):
        d2=status_display(s,dm)
        if d2: break
        time.sleep(0.3)
    dt=time.time()-t0
    # 抽幾個 last 值（scroll 完即讀幾次）
    lvs=[]; sts=[]
    for _ in range(6):
        x=status_display(s,dm)
        if x:
            lvs.append(x['ui']['lv_us']/1000); sts.append(x['pipe']['stage_us']/1000)
        time.sleep(0.05)
    s.close()
    if d2 is None: return {'err':'no_status2'}
    p=d2['pipe']; u=d2['ui']
    return {
        'idle_pages_s': round(idle_pages,2),
        'scroll_pages_s': round((p['cons']-c0)/dt,2),
        'lv_avg_ms': round(u['lv_avg_us']/1000,2),
        'lv_last_max_ms': round(max(lvs) if lvs else 0,1),
        'stage_ms': round(p['stage_us']/1000,2),
        'out_ms': round(p['out_us']/1000,2),
        'wait_ms': round(p['wait_us']/1000,2),
        'drops': p['drops'], 'fail': d2['fail'],
        'bytes': p['job']['bytes'] if p.get('job') else None,
    }

if __name__=='__main__':
    print(json.dumps(measure(float(sys.argv[1]) if len(sys.argv)>1 else 3.0)))
