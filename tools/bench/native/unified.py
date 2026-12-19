"""Paired 2 MS/s evaluation. Print only aggregate values, never aircraft data."""
import argparse
from collections import Counter, defaultdict
import hashlib
import json
from pathlib import Path
import re
import tempfile

from stream_compare import ROOT, compile_one, replay, parity

RATE = 2_000_000
LABELS = ('dump1090', 'adafruit', 'readsb')


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def digest(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').hexdigest()


def private(path):
    p = Path(path).resolve(strict=True)
    require(ROOT not in p.parents and p.is_file(), 'keep input files outside checkout')
    return p


def sources(manifest):
    files = []
    for item in json.loads(private(manifest).read_text(encoding='utf-8-sig')):
        path, expected = item
        p = private(path)
        require(p.stat().st_size == 480000000 and digest(p) == expected.lower(),
                'input size or checksum mismatch')
        files.append((p, expected.lower()))
    require(len(files) == len(set(h for _, h in files)) == 4, 'expected four distinct captures')
    return files


def references(sidecars, hashes):
    jobs = {}
    for file in sidecars:
        m = json.loads(private(file).read_text(encoding='utf-8-sig'))
        key = m['iq_sha256'].lower(), m['decoder']
        require(key[0] in hashes and key[1] in LABELS and key not in jobs, 'invalid reference key')
        require(m['rate'] == RATE and m['format'] == 'cu8' and m['converted'] is False,
                'incompatible IQ format or rate')
        require(m['origin'] in ('pair', 'none') and m['validated_only'] is True,
                'unsupported output convention')
        require(re.fullmatch('[0-9a-fA-F]{40}', m['revision']) and
                all(isinstance(m[k], str) and m[k].strip() for k in ('license','build','options')),
                'missing provenance')
        for field in ('binary','events'):
            require(digest(private(m[field])) == m[field+'_sha256'].lower(), 'reference checksum mismatch')
        jobs[key] = m
    return jobs


def imported(m):
    events = []
    corrected = 0
    with private(m['events']).open(encoding='utf-8-sig') as f:
        for line in f:
            row = json.loads(line)
            word = bytes.fromhex(row['hex'])
            require(len(word) in (7,14) and len(word) == (14 if word[0]&128 else 7),
                    'invalid frame length')
            s = row.get('sample')
            if m['origin'] == 'pair':
                require(type(s) is int and 0 <= s < 240000000, 'invalid sample')
            else:
                require(s is None, 'inconsistent origin')
            flag = row.get('corrected')
            if flag is None:
                corrected = None
            else:
                require(type(flag) is bool, 'invalid correction flag')
                if corrected is not None:
                    corrected += flag
            events.append((s, word))
    return events, corrected


def summarize(events, base, timed=True):
    words = Counter(w for _,w in events)
    ref = Counter(w for _,w in base)
    exact = Counter(events)
    original = Counter(base)
    coords = defaultdict(set)
    for s,w in base:
        coords[s].add(w)
    addresses = {w[1:4] for _,w in events if w[0]>>3 in (11,17)
                 and w[1:4] not in (bytes(3), b'\xff'*3)}
    last = {}
    duplicates = 0
    if timed:
        for s,w in sorted(events):
            duplicates += s-last.get(w,-1000) < 16+16*len(w)
            last[w] = s
    # Pair residual equal words one-to-one only within a one-sample window.
    near = 0
    if timed:
        left = original-exact
        for s,w in sorted((exact-original).elements()):
            for delta in (-1,1):
                if left[s+delta,w]:
                    near += 1
                    left[s+delta,w] -= 1
                    break
    return addresses, dict(accepted=len(events), df17=sum(w[0]>>3==17 for _,w in events),
        df18=sum(w[0]>>3==18 for _,w in events), unique=len(addresses),
        es_parity_fail=sum(parity(w)!=0 for _,w in events if w[0]>>3 in (17,18)),
        payload_matches=sum((words & ref).values()), duplicates=duplicates if timed else None,
        matches=sum((exact & original).values()) if timed else None,
        extra=sum((exact-original).values()) if timed else None,
        missed=sum((original-exact).values()) if timed else None,
        conflict=sum(s in coords and w not in coords[s] for s,w in events) if timed else None,
        near=near if timed else None)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--manifest', required=True)
    parser.add_argument('--reference',action='append',default=[])
    args = parser.parse_args()
    files = sources(args.manifest)
    refs = references(args.reference, {h for _,h in files})
    seen = defaultdict(set)
    counts = Counter()
    with tempfile.TemporaryDirectory() as tmp:
        builds = {n:compile_one(Path(tmp),n) for n in ('B0','control')}
        for index,(path,sha) in enumerate(files,1):
            external = {n:m for (h,n),m in refs.items() if h==sha}
            for name in [*builds,*external]:
                if name in builds:
                    raw, stats = replay(builds[name],path)
                    events = [(s,v[0]) for s,v in raw.items()]
                    corrected = sum(bool(v[1]) for v in raw.values())
                    timed = True
                    if name=='B0':
                        base = events
                        original = list(raw.items())
                    else:
                        require(list(raw.items())==original, 'ordered control mismatch')
                else:
                    stats = external[name]
                    events, corrected = imported(stats)
                    timed = stats['origin']=='pair'
                addresses, row = summarize(events,base,timed)
                seen[name].update(addresses)
                counts[name]+=1
                perf = {k:stats.get(k) for k in ('cpu_s','wall_s','peak_bytes')}
                require(all(v is None or (type(v) in (float,int) and 0<=v<1e15)
                            for v in perf.values()),'invalid resource measurement')
                print(json.dumps(dict(run=index,name=name,corrected=corrected,**row,**perf)),flush=True)
    for name,addresses in seen.items():
        print(json.dumps(dict(name=name,files=counts[name],distinct=len(addresses))))


if __name__=='__main__':
    try:
        main()
    except (ValueError, OSError, KeyError, TypeError) as exc:
        raise SystemExit('Check local inputs and provenance ('+type(exc).__name__+')') from None
