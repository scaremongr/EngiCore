"""Run AiDwgCore over a private DWG/DXF corpus. Usage:
  python3 -I run_corpus.py <AiDwgCore> <corpus_src_dir> <out_dir> [jobs] [timeout_s] [id-filter]
Every operation is a separate process, so a crash or hang is attributed to one file."""
import sys, os, json, subprocess, time, resource, concurrent.futures as cf, glob
exe, src, out = sys.argv[1:4]
jobs = int(sys.argv[4]) if len(sys.argv) > 4 else 6
tmo = int(sys.argv[5]) if len(sys.argv) > 5 else 60
flt = sys.argv[6] if len(sys.argv) > 6 else ''
files = sorted(f for f in glob.glob(src + '/**/*', recursive=True)
               if f.lower().endswith(('.dwg', '.dxf')) and flt in f)

def one(a):
    f, op = a
    cid = os.path.splitext(os.path.basename(f))[0] + '_' + f[-3:].lower()
    d = os.path.join(out, cid); os.makedirs(d, exist_ok=True)
    req = {'op': op, 'file_path': f}
    if op == 'render': req.update(output_dir=d, max_px=2400, max_layouts=8)
    if op == 'export_vector': req.update(format='pdf', output_path=d + '/actual.pdf')
    rq, rs, tm = (d + '/' + op + e for e in ('.req.json', '.res.json', '.time'))
    json.dump(req, open(rq, 'w'))
    if os.path.exists(rs): os.remove(rs)
    t = time.time(); r = {'id': cid, 'file': f, 'op': op}
    # child wrapper reports the peak RSS of the engine process only
    w = ("import resource,subprocess,sys;p=subprocess.run(sys.argv[2:],stdout=subprocess.PIPE,stderr=subprocess.PIPE,timeout=%d);"
         "open(sys.argv[1],'w').write(str(resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss));"
         "sys.stderr.buffer.write(p.stderr[-3000:]);sys.exit(p.returncode if p.returncode>=0 else 128-p.returncode)" % tmo)
    p = subprocess.run([sys.executable, '-I', '-c', w, tm, exe, '--req', rq, '--res', rs], capture_output=True, text=True)
    r['sec'] = round(time.time() - t, 1); r['exit'] = p.returncode
    if 'TimeoutExpired' in p.stderr: r['status'] = 'HANG'; return r
    r['rss_mb'] = int(open(tm).read()) // 1024 if os.path.exists(tm) else None
    if not os.path.exists(rs): r['status'] = 'CRASH'; r['error'] = p.stderr[-1500:]; return r
    j = json.load(open(rs, encoding='utf-8-sig'))
    r['status'] = 'ok' if j.get('ok') else 'ERROR'; r['error'] = j.get('error', '')
    return r

if __name__ == '__main__':
    work = [(f, op) for f in files for op in ('inspect', 'render', 'export_vector')]
    with cf.ThreadPoolExecutor(jobs) as ex: res = list(ex.map(one, work))
    json.dump(res, open(os.path.join(out, 'run.json'), 'w'), indent=1, ensure_ascii=False)
    for r in res: print(r['id'], r['op'], r['status'], r['sec'], 's', r.get('rss_mb'), 'MB', r.get('error', '')[:300])
