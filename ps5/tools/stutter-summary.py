import sys,re
rows=[]
for l in open(sys.argv[1],errors='replace'):
    if 'Nx2Stutter ' not in l: continue
    t=float(l[1:12])
    if t<120 or t>225: continue
    ms=float(re.search(r' ms=([\d.]+)',l).group(1)); tex=float(re.search(r'texture=([\d.]+)',l).group(1))
    back=float(re.search(r'back:([\d.]+)',l).group(1))
    rows.append((ms,tex,back))
n=lambda lo,hi:[r for r in rows if lo<=r[0]<hi]
print(sys.argv[1].split('/')[-1], '120-225 s: over 60 ms', len(rows), '| over 100', len(n(100,1e9)), '| over 150', len(n(150,1e9)),
      '| worst %.0f ms' % max(r[0] for r in rows), '| texture ms in frames over 100: %.0f avg' % (sum(r[1] for r in n(100,1e9))/max(1,len(n(100,1e9)))))
