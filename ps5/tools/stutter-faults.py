import re,sys
rows=[]
for l in open(sys.argv[1],errors='replace'):
    if 'Nx2Stutter ' not in l: continue
    t=float(l[1:12])
    if not 120<t<226: continue
    ms=float(re.search(r' ms=([\d.]+)',l).group(1)); tex=float(re.search(r'texture=([\d.]+)',l).group(1))
    back=float(re.search(r'back:([\d.]+)',l).group(1)); m=re.search(r'faults=all:([\d.]+),back:([\d.]+)',l)
    rows.append((ms,tex,back,float(m.group(1)),float(m.group(2))))
print(sys.argv[1].split('/')[-1], '| over 60:',len(rows),'| over 100:',len([r for r in rows if r[0]>=100]),'| over 150:',len([r for r in rows if r[0]>=150]),'| worst %.0f ms'%max(r[0] for r in rows))
for lo,hi in [(100,150),(150,1e9)]:
    r=[x for x in rows if lo<=x[0]<hi]
    if not r: continue
    a=lambda i: sum(x[i] for x in r)/len(r)
    print(f'   {lo}+ ms: {len(r)} frames, avg {a(0):.0f} ms | texture {a(1):.0f} | faults: back thread {a(4):.0f} ms, all {a(3):.0f} ms')
