import sys,re
t=[0]*11
for l in open(sys.argv[1],errors='replace'):
    if 'PS5 guest memory faults' not in l: continue
    if not 115<float(l[1:12])<226: continue
    m=re.search(r'line: (\d+) in (\d+) ms \((\d+) ms.*?: (\d+) unpacked in (\d+) ms, (\d+) read back in (\d+) ms, (\d+) warmed in (\d+) ms, (\d+) new in (\d+) ms',l)
    for i,v in enumerate(m.groups()): t[i]+=int(v)
f,ms,w,u,ums,r,rms,wa,wms,n,nms=t
print(f'  faults 110 s: {f}, {ms} ms in all, {w} ms lock wait | unpack {u} ({ums} ms) | read back {r} ({rms} ms) | warm {wa} ({wms} ms) | new {n} ({nms} ms)')
