// Виправлення посеред слова: як рано спрацьовує і як часто помилково.
#include "../core.h"
#include <cstdio>
#include <fstream>
#include <codecvt>
#include <locale>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ std::ifstream f("data/dict.bin",std::ios::binary); std::string d((std::istreambuf_iterator<char>(f)),{}); Engine e; e.dict.load((uint8_t*)d.data(),d.size());
 WStr en=u"`qwertyuiop[]asdfghjkl;'zxcvbnm,.",uk=u"'йцукенгшщзхїфівапролджєячсмитьбю"; auto conv=[&](const WStr&s,const WStr&a,const WStr&b){WStr r;for(auto c:s){auto i=a.find(c);r+=i==WStr::npos?c:b[i];}return r;};
 for(double K:{1.,1.5,2.5})for(double Q:{3.,4.}){ e.P_KNOWN=K;e.P_NEW=Q; printf("K%.1f Q%.1f\n",K,Q);
 for(int lang:{L_EN,L_UK})for(int rare=0;rare<2;rare++){ std::ifstream g(lang==L_EN?"data/en.txt":"data/uk.txt"); std::string w;int z,n=0,hit=0,fp=0,at=0; std::string ex; const WStr&o=lang==L_EN?en:uk,&p=lang==L_EN?uk:en; int ot=lang==L_EN?L_UK:L_EN;
  while(g>>w>>z){ WStr x=cv.from_bytes(w); if((z<15)!=rare||x.size()<5||x.find_first_of(u"ыэёъґ-")!=WStr::npos)continue; n++; WStr y=conv(x,o,p); bool H=0,F=0;
   for(size_t k=4;k<=x.size();k++){ if(!H&&e.shouldFixPrefix(y.substr(0,k),x.substr(0,k),ot,lang)){H=1;hit++;at+=k;} if(!F&&e.shouldFixPrefix(x.substr(0,k),y.substr(0,k),lang,ot)){F=1;fp++;if(ex.size()<160)ex+=w+" ";} } }
  printf(" %s %s n=%d fixed-early %.1f%% avg at letter %.1f false %.3f%% [%s]\n",lang==L_EN?"EN":"UK",rare?"rare ":"known",n,100.*hit/n,1.*at/hit,100.*fp/n,ex.c_str()); } }
 for(auto w:{"мутешщт","мтуешщт"}){WStr a=cv.from_bytes(w),b=conv(a,uk,en);for(size_t k=4;k<=a.size();k++)printf("%s:%d ",cv.to_bytes(a.substr(0,k)).c_str(),e.shouldFixPrefix(a.substr(0,k),b.substr(0,k),L_UK,L_EN));puts("");} }
