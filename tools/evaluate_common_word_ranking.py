"""Compare saved builds on fixed regressions and common-word probes (no user learning)."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import time

parser = argparse.ArgumentParser()
parser.add_argument('server', type=Path)
parser.add_argument('output', type=Path)
parser.add_argument('--examples', type=Path, help='Audit test-split examples instead of the fixed probes')
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
cases = [dict(c, group='existing') for c in json.loads((root / 'tools/neural_reranker_regressions.json').read_text(encoding='utf-8'))]
for reading, expected in [
    ('かんじ', '漢字'), ('ていじゅんい', '低順位'),
    ('かんじなど', '漢字など'), ('じゅんい', '順位'),
    ('こうじゅんい', '高順位'), ('ていおん', '低温'), ('こうおん', '高温'),
    ('ていかかく', '低価格'), ('こうかかく', '高価格'), ('みかくにん', '未確認'),
    ('みかんせい', '未完成'), ('ひこうかい', '非公開'), ('ふかのう', '不可能'),
    ('かのうせい', '可能性'), ('じゅうようせい', '重要性'),
    ('せんせい', '先生'), ('きいろい', '黄色い'), ('かわいい', '可愛い'),
    ('うつくしい', '美しい'), ('さむい', '寒い'), ('あつい', '暑い'),
    ('いくかい', '行くかい'), ('そうかい', 'そうかい'),
    ('じょうほう', '情報'), ('せってい', '設定'), ('かくにん', '確認'),
    ('けんさく', '検索'), ('へんかん', '変換'), ('かいぎ', '会議'),
    ('こうせい', '構成'), ('かんきょう', '環境'), ('しょうさい', '詳細'),
]:
    cases.append(dict(reading=reading, expected=expected, group='reported' if reading in ('かんじ','ていじゅんい') else 'probe'))
if args.examples:
    cases = [dict(reading=e['reading'], expected=e['expected'], context=e.get('context', ''), group='audit')
             for line in args.examples.read_text(encoding='utf-8').splitlines()
             if (e := json.loads(line)).get('split') == 'test']
results = {}
for mode in ('linear', 'neural'):
    assets = ['commonime-unidic.bin', 'commonime-language-model.bin', 'commonime-reranker.bin']
    if mode == 'neural': assets.append('commonime-neural-reranker.bin')
    command = [str(args.server.resolve()), *[str(root / 'assets' / x) for x in assets], '--reranker-server']
    requests = [c['reading'].encode().hex() + '\t' + c.get('context', '').encode().hex() for c in cases]
    start = time.perf_counter()
    run = subprocess.run(command, input='\n'.join(requests)+'\n', capture_output=True, text=True, encoding='ascii', check=True)
    lines = run.stdout.splitlines()
    if len(lines) != len(cases): raise RuntimeError(run.stdout + run.stderr)
    rows = []
    for case, line in zip(cases, lines):
        candidates = [bytes.fromhex(part.split(':')[0]).decode() for part in line.split('\t') if part]
        rank = candidates.index(case['expected'])+1 if case['expected'] in candidates else 0
        rows.append(dict(case, rank=rank, top=candidates[:10]))
    results[mode] = dict(rows=rows, elapsed_seconds=time.perf_counter()-start)
results['server_sha256'] = hashlib.sha256(args.server.read_bytes()).hexdigest()
results['asset_sha256'] = {p.name: hashlib.sha256(p.read_bytes()).hexdigest() for p in [root/'assets'/x for x in assets]}
args.output.write_text(json.dumps(results, ensure_ascii=False, indent=2), encoding='utf-8')
for mode in ('linear','neural'):
    for group in sorted({c['group'] for c in cases}):
        rows = [r for r in results[mode]['rows'] if r['group']==group]
        print(mode, group, 'top1', sum(r['rank']==1 for r in rows), '/', len(rows), 'reachable', sum(r['rank']>0 for r in rows))
