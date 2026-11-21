#!/usr/bin/env python3
# stutter-actors.py LOG [FROM TO] [MIN_MS]: every actor's part in the long frames of a stutter-traced run
# (EDEN_NX2_STUTTER_TRACE=1, EDEN_NX2_STUTTER_DETAIL_MS below MIN_MS), averaged over the frames of at least MIN_MS
# (default 100) between FROM and TO seconds (default 120-225): the GPU threads, every host thread's CPU time, the
# guest memory layer, the guest's threads and file reads, and the rare sites.
import re
import sys
from collections import defaultdict

path = sys.argv[1]
start, end = (float(sys.argv[2]), float(sys.argv[3])) if len(sys.argv) > 3 else (120.0, 225.0)
min_ms = float(sys.argv[4]) if len(sys.argv) > 4 else 100.0

frames = defaultdict(dict)  # frame -> tag -> text
for line in open(path, errors='replace'):
    m = re.search(r'^\[\s*([\d.]+)\].*?(Nx2Stutter\w*) frame=(\d+) ms=([\d.]+) (.*)$', line)
    if not m or not start <= float(m.group(1)) <= end:
        continue
    frame = frames[int(m.group(3))]
    frame['ms'] = float(m.group(4))
    frame[m.group(2)] = m.group(5)

long = [f for f in frames.values() if f.get('ms', 0) >= min_ms and 'Nx2StutterDetail' in f]
if not long:
    sys.exit(f'no frames of {min_ms:.0f} ms or more with detail lines between {start:.0f} and {end:.0f} s')
n = len(long)
sums = defaultdict(float)


def add(key, value):
    sums[key] += float(value)


for f in long:
    add('frame ms', f['ms'])
    main = f.get('Nx2Stutter', '')
    for key, value in re.findall(r' (\w+)=([\d.]+)', ' ' + main):
        if key in ('texture', 'buffer', 'query_fence', 'present', 'shader_capture', 'gfx_miss', 'compute_miss',
                   'pipeline_wait', 'other'):
            add(f'GPU threads: {key}', value)
    for thread, value in re.findall(r'(front|back|worker):([\d.]+)', main.split('busy=')[-1].split(' ')[0]):
        add(f'GPU threads: {thread} busy', value)
    host = f.get('Nx2StutterHost', '').replace('cpu=', '')
    for item in filter(None, host.split(',')):
        name, value = item.rsplit(':', 1)  # (thread names can hold a colon)
        add(f'host CPU: {name}', value)
    memory = f.get('Nx2StutterMemory', '')
    for kind, count, ms in re.findall(r'(unpack|swap_in|cold|new):(\d+)x([\d.]+)', memory):
        add(f'memory: {kind} faults', count)
        add(f'memory: {kind} fault ms', ms)
    for key in ('lock_wait', 'longest'):
        if m := re.search(rf'\b{key}=([\d.]+)', memory):
            add(f'memory: {key} ms', m.group(1))
    if m := re.search(r'back:(\d+)x([\d.]+)', memory):
        add('memory: back thread faults', m.group(1))
        add('memory: back thread fault ms', m.group(2))
    if m := re.search(r'pass=(\S+)', memory):
        for key, value in re.findall(r'(\w+):([\d.]+)', m.group(1)):
            add(f'memory: pass {key} ms', value)
    for key in ('packs', 'unpacks', 'warms', 'warmed'):
        if m := re.search(rf'\b{key}=(\d+)', memory):
            add(f'memory: {key}', m.group(1))
    if m := re.search(r'swap=out:(\d+),in:(\d+)', memory):
        add('memory: swapped out', m.group(1))
        add('memory: swapped in', m.group(2))
    for source, count, mib, ms in re.findall(r'(storage|file):(\d+)x([\d.]+)MiB in ([\d.]+)ms',
                                             f.get('Nx2StutterIo', '')):
        add(f'guest I/O: {source} reads', count)
        add(f'guest I/O: {source} MiB', mib)
        add(f'guest I/O: {source} ms', ms)
    guest = f.get('Nx2StutterGuest', '')
    for core, jit, compiled in re.findall(r'c(\d): jit ([\d.]+) .*?compiled (\d+)', guest.replace(' | ', '\n')):
        add(f'guest core {core}: JIT ms', jit)
        add(f'guest core {core}: blocks compiled', compiled)
    for ready in re.findall(r'ready ([\d.]+)', guest.split(' || ')[0]):
        add('guest threads: ready without a core ms (shown threads)', ready)
    for site, count, ms in re.findall(r'(\w+):(\d+)x([\d.]+)', f['Nx2StutterDetail'].split(' sites=')[-1].split(' long=')[0]):
        add(f'sites: {site} ms', ms)
        add(f'sites: {site} count', count)

print(f'{path.split("/")[-1]}: {n} frames of {min_ms:.0f} ms or more in {start:.0f}-{end:.0f} s; averages per frame')
groups = defaultdict(list)
for key, total in sums.items():
    groups[key.split(':')[0]].append((key, total / n))
for group in ('frame ms', 'GPU threads', 'host CPU', 'memory', 'guest I/O', 'guest threads', 'guest core 0',
              'guest core 1', 'guest core 2', 'guest core 3', 'guest core 4', 'guest core 5', 'sites'):
    rows = sorted(groups.get(group, []), key=lambda row: -row[1])
    if group == 'host CPU':
        rows = [row for row in rows if row[1] >= 1.0 or row[0].endswith('total')]
    for key, value in rows:
        if value:
            print(f'  {key:58} {value:9.1f}')
