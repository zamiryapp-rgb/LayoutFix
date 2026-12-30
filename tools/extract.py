import wordfreq, pymorphy3, pymorphy3_dicts_uk, re, time
for l in ('en','uk','ru'):
    d=wordfreq.get_frequency_dict(l,'large'); 
    rx=re.compile(r"[a-z]+(?:['-][a-z]+)*" if l=='en' else r"[а-яёіїєґ]+(?:['-][а-яёіїєґ]+)*")
    n=0
    with open(f'data/{l}.txt','w') as f:
        for w in d:
            w2=w.replace('’',"'")
            if rx.fullmatch(w2): f.write(f"{w2} {round(wordfreq.zipf_frequency(w,l)*10)}\n"); n+=1
    print(l,len(d),n)
m=pymorphy3.MorphAnalyzer(path=pymorphy3_dicts_uk.get_path(),lang='uk')
t=time.time(); last=None; n=0; rx=re.compile(r"[а-яіїєґ]+(?:['-][а-яіїєґ]+)*")
with open('data/ukforms.txt','w') as f:
    for k in m.dictionary.words.iterkeys(''):
        k=k.replace('’',"'").replace('ʼ',"'").lower()
        if k!=last and len(k)>=3 and rx.fullmatch(k): f.write(k+'\n'); n+=1
        last=k
print('forms',n,time.time()-t); print(m.dictionary.meta)
