"""Reproducible sentence split and paired runtime ranking evaluation."""

import argparse
import csv
import hashlib
import json
import subprocess
import unicodedata
from pathlib import Path
from train_reranker import sample_phrases,parse_candidates
from generate_language_model import open_text

def split(corpus,output):
    """Deduplicate normalized sentences before a stable 90/10 split."""
    output.mkdir(parents=True,exist_ok=True)
    counts=[0,0];seen=set()
    with open_text(corpus) as source,(output/'train.tsv').open('w',encoding='utf-8') as train,(output/'heldout.tsv').open('w',encoding='utf-8') as heldout:
        for line in source:
            fields=line.rstrip('\n').split('\t')
            if len(fields)<4 or fields[1]!='jpn':continue
            sentence=unicodedata.normalize('NFKC',fields[2])
            if not sentence or len(sentence)>160:continue
            digest=hashlib.sha256(('compound-evaluation-v1\0'+sentence).encode()).digest()
            if digest in seen:continue
            seen.add(digest)
            test=int.from_bytes(digest[:8],'big')%10==0
            (heldout if test else train).write(line);counts[test]+=1
    result={'salt':'compound-evaluation-v1','train_sentences':counts[0],'heldout_sentences':counts[1],
            'split':'sha256(salt+NUL+NFKC(text)), first 8 bytes big endian modulo 10 == 0 is heldout; normalized duplicates removed',
            'source_sha256':hashlib.sha256(corpus.read_bytes()).hexdigest()}
    (output/'split.json').write_text(json.dumps(result,indent=2)+'\n',encoding='utf-8')

def evaluate(args):
    if args.cases:
        with args.cases.open(encoding='utf-8') as source:
            samples = [(0, row['reading'], row['expected']) for row in csv.DictReader(source, delimiter='\t')]
    else:
        samples,_,_=sample_phrases(args.corpus,args.unidic,args.samples,'compound-heldout-evaluation-v1')
    servers=[];results=[]
    try:
        for lm in [args.before,args.after]:
            servers.append(subprocess.Popen([str(args.server.resolve()),str(args.dictionary.resolve()),str(lm.resolve()),
                str(args.linear.resolve()),str(args.neural.resolve()),'--reranker-server'],
                stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True,encoding='ascii'))
        for _,reading,expected in samples:
            choices=[]
            for server in servers:
                server.stdin.write(reading.encode().hex()+'\t\t24\n');server.stdin.flush()
                line=server.stdout.readline()
                if not line:raise RuntimeError('conversion server ended unexpectedly')
                candidates=parse_candidates(line)
                choices.append({'rank':next((i for i,c in enumerate(candidates,1) if c.surface==expected),None),
                                'top':candidates[0].surface if candidates else None})
            results.append({'reading':reading,'expected':expected,'before':choices[0],'after':choices[1]})
    finally:
        for server in servers:
            server.stdin.close()
            try:server.wait(timeout=10)
            except subprocess.TimeoutExpired:server.kill();server.wait()
    metrics={}
    for key in ['before','after']:
        ranks=[r[key]['rank'] for r in results]
        metrics[key]={'top1':sum(r==1 for r in ranks),'top3':sum(r is not None and r<=3 for r in ranks),'reached':sum(r is not None for r in ranks)}
    changes=[r for r in results if r['before']!=r['after']]
    output={'samples':len(results),'metrics':metrics,'changes':changes,
            'rank_improved':sum((r['after']['rank'] or 999)<(r['before']['rank'] or 999) for r in results),
            'rank_worsened':sum((r['after']['rank'] or 999)>(r['before']['rank'] or 999) for r in results),
            'sha256':{str(p):hashlib.sha256(p.read_bytes()).hexdigest() for p in [args.before,args.after,args.dictionary,args.linear,args.neural,args.cases or args.corpus]}}
    args.output.write_text(json.dumps(output,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print(json.dumps({k:v for k,v in output.items() if k not in ['changes','sha256']}))

def main():
    parser=argparse.ArgumentParser(description='Split sentences before LM training, then compare runtime rankings without user learning.')
    commands=parser.add_subparsers(dest='command',required=True)
    s=commands.add_parser('split');s.add_argument('corpus',type=Path);s.add_argument('output',type=Path)
    e=commands.add_parser('evaluate')
    for name in ['corpus','unidic','dictionary','linear','neural','server','before','after','output']:e.add_argument(name,type=Path)
    e.add_argument('--samples',type=int,default=2000)
    e.add_argument('--cases', type=Path, help='Optional UTF-8 TSV with reading and expected headers')
    args=parser.parse_args()
    if args.command=='split':split(args.corpus,args.output)
    else:evaluate(args)
if __name__=='__main__':main()
