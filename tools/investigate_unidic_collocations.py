"""Count selected surface and lemma associations in the local corpus; read only."""
import json,struct,bz2,collections,fugashi,sys,pathlib,unicodedata
sys.path.insert(0,'tools')
from generate_unidic_dictionary import canonical_lemma
p=json.load(open('build/unidic-comparison/comparison.json',encoding='utf-8'));failed=[r for r in p['results'] if r['current_rank']!=1]
print('margin improve/same/worse',sum(x['original35']['margin']<x['compact35']['margin'] for x in failed),sum(x['original35']['margin']==x['compact35']['margin'] for x in failed),sum(x['original35']['margin']>x['compact35']['margin'] for x in failed))
print('whole',sum(x['target_whole_original'] for x in p['results']),sum(x['target_whole_compact'] for x in p['results']))
b=pathlib.Path('assets/commonime-language-model.bin').read_bytes();n=sum(struct.unpack_from('<III',b,12));lm={}
for i in range(n):
 off=struct.unpack_from('<I',b,28+4*i)[0];size,cost=struct.unpack_from('<Hh',b,off);lm[b[off+4:off+4+size].decode()]=cost
pairs=[('静止','画'),('青春','期'),('風物','詩'),('意思','表示'),('医師','表示'),('原因','究明'),('原因','救命'),('再発','防止'),('再発','帽子'),('学習','効果'),('学習','高価'),('変換','精度'),('精度','を','高める')]
tag=fugashi.Tagger(f'-r nul -d {(Path.home() / "Downloads" / "unidic-cwj-202512_full").as_posix()}')
lemma_targets={x:tuple(canonical_lemma(list(tag(t))[0].feature.lemma) if len(list(tag(t)))==1 else t for t in x) for x in pairs}
surface_counts=collections.Counter();lemma_counts=collections.Counter();wanted=set(pairs);wanted_lemma=set(lemma_targets.values())
for line in bz2.open('build/jpn_sentences_detailed.tsv.bz2','rt',encoding='utf-8'):
 f=line.split('\t')
 if len(f)<3:continue
 sentence=unicodedata.normalize('NFKC',f[2])
 if not sentence or len(sentence)>160:continue
 nodes=list(tag(sentence));s=[n.surface for n in nodes];l=[canonical_lemma(n.feature.lemma or n.surface) for n in nodes]
 for width in [2,3]:
  for i in range(len(s)-width+1):
   k=tuple(s[i:i+width]);v=tuple(l[i:i+width])
   if k in wanted:surface_counts[k]+=1
   if v in wanted_lemma:lemma_counts[v]+=1
out=[]
for pair in pairs:
 row=dict(tokens=pair,lemma_tokens=lemma_targets[pair],surface_occurrences=surface_counts[pair],lemma_occurrences=lemma_counts[lemma_targets[pair]],runtime_lm=lm.get('\x1f'.join(pair)))
 out.append(row);print(row)
pathlib.Path('build/unidic-comparison/collocations.json').write_text(json.dumps(out,ensure_ascii=False,indent=2),encoding='utf-8')
