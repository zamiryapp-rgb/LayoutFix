// Незнайомі слова: беремо слова, яких модель не бачила, і вдаємо, що словника немає.
#include "../core.h"
#include <cstdio>
#include <fstream>
#include <codecvt>
#include <locale>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ std::ifstream f("data/dict.bin",std::ios::binary); std::string d((std::istreambuf_iterator<char>(f)),{}); Engine e; e.dict.load((uint8_t*)d.data(),d.size());
 WStr en=u"`qwertyuiop[]asdfghjkl;'zxcvbnm,.",uk=u"'йцукенгшщзхїфівапролджєячсмитьбю"; auto conv=[&](const WStr&s,const WStr&a,const WStr&b){WStr r;for(auto c:s){auto i=a.find(c);r+=i==WStr::npos?c:b[i];}return r;};
 for(double T:{1.5,2.,2.5,3.})for(double M:{-3.3,-2.9,-2.6}){ e.T_DIFF=T;e.T_MIN=M; printf("diff %.1f min %.1f:",T,M);
  for(int lang:{L_EN,L_UK}){ std::ifstream g(lang==L_EN?"data/en.txt":"data/uk.txt"); std::string w;int z,n=0,hit=0,fp=0; std::string ex; const WStr&o=lang==L_EN?en:uk,&p=lang==L_EN?uk:en; int ot=lang==L_EN?L_UK:L_EN;
   while(g>>w>>z){ WStr x=cv.from_bytes(w); if((hash64(x)>>40&3)||x.size()<5||x.find_first_of(u"ыэёъґ")!=WStr::npos||z>25)continue; n++; WStr y=conv(x,o,p);
    hit+=e.looksLike(y,Engine::core(y),x,ot,lang); if(e.looksLike(x,x,Engine::core(y),lang,ot)){fp++; if(ex.size()<130)ex+=w+" ";} }
   printf("  %s n=%d fix %.1f%% false %.3f%%",lang==L_EN?"EN":"UK",n,100.*hit/n,100.*fp/n); if(T==2&&M<-3)printf(" [%s]",ex.c_str()); } puts(""); }
 for(auto w:{"мутешщт","мтуешщт","пщщпдуььь","фдгеур","куфднш"}){WStr a=cv.from_bytes(w),b=conv(a,uk,en);printf("%s %s uk%.2f en%.2f\n",w,cv.to_bytes(b).c_str(),e.dict.triUk.score(L_UK,a),e.dict.triEn.score(L_EN,b));} }
