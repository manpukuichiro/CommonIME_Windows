"""Read-only, fixed-surface lexical/connection ablation; not a replacement IME."""
import csv, hashlib, json, mmap, struct, subprocess
from collections import defaultdict
from pathlib import Path
import generate_unidic_dictionary as g
from train_reranker import parse_candidates

ROOT=Path(__file__).resolve().parents[1]
SOURCE=Path.home() / "Downloads" / "unidic-cwj-202512_full"
OUT=ROOT/'build/unidic-comparison';OUT.mkdir(exist_ok=True)

def load_groups(wanted):
    data=(ROOT/'assets/commonime-unidic.bin').read_bytes()
    magic,version,count,offset,classes,bos,_=struct.unpack_from('<8sIIIHBB',data)
    assert magic==b'CIDIC001' and version==6
    groups={}
    for i in range(count):
        p=struct.unpack_from('<I',data,24+4*i)[0]
        length,n=struct.unpack_from('<HH',data,p);p+=4
        reading=data[p:p+length].decode();p+=length
        if reading not in wanted:continue
        entries=[]
        for _ in range(n):
            cost,size,flags,pos,morph,forms,left,right=struct.unpack_from('<iHBBBBBB',data,p);p+=12
            surface=data[p:p+size].decode();p+=size
            entries.append(dict(surface=surface,cost=cost,flags=flags,pos=pos,morph=morph,forms=forms,left=left,right=right))
        groups[reading]=entries
    return groups,lambda r,l:struct.unpack_from('<h',data,offset+2*(r*classes+l))[0],bos

def forced(reading,text,groups,connection,bos,scale,original=False,raw_words=False):
    # Exact dynamic programming over two fixed strings; no beam or candidate cap.
    states={(0,0):{bos:(0,0,0,[])}}
    for i in range(len(reading)):
        for j in range(len(text)):
            prev=states.get((i,j),{})
            if not prev:continue
            for end in range(i+1,min(len(reading),i+24)+1):
                for entry in groups.get(reading[i:end],[]):
                    word=entry['surface']
                    if not text.startswith(word,j):continue
                    if original and 'raw_left' not in entry:continue
                    left=entry['raw_left'] if original else entry['left']
                    right=entry['raw_right'] if original else entry['right']
                    wc=entry['raw_cost'] if raw_words else entry['cost']
                    target=states.setdefault((end,j+len(word)),{})
                    for r,(total,w,c,path) in list(prev.items()):
                        cc=int(connection(r,left)*scale/100)
                        value=(total+wc+cc,w+wc,c+cc,path+[(reading[i:end],word,left,right)])
                        if right not in target or value[0]<target[right][0]:target[right]=value
    final=[]
    for r,(total,w,c,path) in states.get((len(reading),len(text)),{}).items():
        cc=int(connection(r,bos)*scale/100);final.append((total+cc,w,c+cc,path))
    if not final:return None
    a=min(final,key=lambda x:x[0]);return dict(total=a[0],word=a[1],connection=a[2],tokens=a[3])

def main():
    cases=[]
    for filename in ['docs/initial-ranking-2026-09-30/cases.tsv','docs/compound-retention-2026-09-30/compound-cases.tsv',
                     'docs/unidic-comparison-2026-10-10/extra-cases.tsv']:
        for row in csv.reader((ROOT/filename).open(encoding='utf-8'),delimiter='\t'):
            if row[0]=='reading':continue
            cases.append(tuple(row[-2:]))
    cases=list(dict.fromkeys(cases))
    (OUT/'cases.json').write_text(json.dumps(cases,ensure_ascii=False,indent=2),encoding='utf-8')
    wanted={r[i:j] for r,_ in cases for i in range(len(r)) for j in range(i+1,min(len(r),i+24)+1)}
    groups,compact,bos=load_groups(wanted)
    keys={(r,e['surface'],e['pos'],e['morph']) for r,entries in groups.items() for e in entries}
    source={};full=defaultdict(list);rows=0
    with (SOURCE/'lex.csv').open(encoding='utf-8',newline='') as f:
        for row in csv.reader(f):
            rows+=1
            if len(row)<=24:continue
            r=g.katakana_to_hiragana(row[24])
            if r not in wanted or not g.is_supported_surface(row[0]):continue
            s=row[0];pos=g.pos_class(row,s,r);morph=g.detail_class(row,s,r)|(g.conjugation_class(row)<<5)
            cost=g.ranking_cost(row,s,int(row[3]));key=(r,s,pos,morph)
            e=dict(surface=s,cost=cost,raw_left=int(row[1]),raw_right=int(row[2]),raw_cost=int(row[3]),lemma=row[11])
            full[r].append(e)
            if key in keys and (key not in source or cost<source[key]['cost']):source[key]=e
    mapped=defaultdict(list);misses=0
    for r,entries in groups.items():
        for e in entries:
            src=source.get((r,e['surface'],e['pos'],e['morph']))
            if src and src['cost']==e['cost']:
                mapped[r].append({**e,**{k:v for k,v in src.items() if k.startswith('raw_') or k=='lemma'}})
            else:misses+=1
    proc=subprocess.Popen([str(ROOT/'artifacts/x64/Release/CoreTests.exe'),str(ROOT/'assets/commonime-unidic.bin'),str(ROOT/'assets/commonime-language-model.bin'),str(ROOT/'assets/commonime-reranker.bin'),str(ROOT/'assets/commonime-neural-reranker.bin'),'--reranker-server'],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True,encoding='ascii')
    result=[]
    with (SOURCE/'matrix.bin').open('rb') as f,mmap.mmap(f.fileno(),0,access=mmap.ACCESS_READ) as matrix:
        rs,ls=struct.unpack_from('<HH',matrix)
        raw=lambda r,l:struct.unpack_from('<h',matrix,4+2*(r*ls+l))[0]
        for reading,target in cases:
            proc.stdin.write(reading.encode().hex()+'\t\t24\n');proc.stdin.flush()
            candidates=parse_candidates(proc.stdout.readline())
            top=candidates[0].surface if candidates else ''
            rec=dict(reading=reading,target=target,current_top=top,current_rank=next((i for i,c in enumerate(candidates,1) if c.surface==target),None),target_whole_compact=any(e['surface']==target for e in groups.get(reading,[])),target_whole_original=any(e['surface']==target for e in full.get(reading,[])))
            for name,costs,b,scale,original,raw_words,entries in [
                ('compact35',compact,bos,35,False,False,mapped),
                ('original35',raw,0,35,True,False,mapped),
                ('original100',raw,0,100,True,False,mapped),
                ('full_original',raw,0,100,True,True,full)]:
                gold=forced(reading,target,entries,costs,b,scale,original,raw_words)
                wrong=forced(reading,top,entries,costs,b,scale,original,raw_words)
                rec[name]=dict(target=gold,top=wrong,margin=gold['total']-wrong['total'] if gold and wrong else None)
            result.append(rec)
    proc.stdin.close();proc.wait()
    report={'cases':len(cases),'source_rows':rows,'retained_entries_mapped':sum(map(len,mapped.values())),'retained_entries_unmapped':misses,'note':'Fixed-surface lexical+connection diagnostic only; grammar, LM, neural and candidate pruning excluded. Original35 versus compact35 share mapped entries and IME word costs. full_original also changes vocabulary and word costs. Negative margin favors target.','results':result,'sha256':{str(p.relative_to(ROOT)):hashlib.sha256(p.read_bytes()).hexdigest() for p in [ROOT/'assets/commonime-unidic.bin',ROOT/'assets/commonime-language-model.bin',ROOT/'assets/commonime-reranker.bin',ROOT/'assets/commonime-neural-reranker.bin']}}
    (OUT/'comparison.json').write_text(json.dumps(report,ensure_ascii=False,indent=2)+'\n',encoding='utf-8')
    print('cases',len(cases),'wrong',sum(r['current_top']!=r['target'] for r in result),'mapped',report['retained_entries_mapped'],'unmapped',misses)
if __name__=='__main__':main()
