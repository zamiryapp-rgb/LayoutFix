#include "../core.h"
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <map>
#include <codecvt>
#include <locale>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ FILE*o=fopen("data/dict.bin","wb"); fwrite("LFD2",1,4,o);
 for(std::string l:{"en","uk","ru"}){ std::map<uint32_t,uint8_t> m; std::ifstream f("data/"+l+".txt"); std::string w;int z;
  while(f>>w>>z){ if(l=="ru"&&z<15)continue; auto&x=m[(uint32_t)hash64(cv.from_bytes(w))]; x=std::max<int>(x,z);}
  uint32_t n=m.size(); fwrite(&n,4,1,o); for(auto&p:m)fwrite(&p.first,4,1,o); for(auto&p:m)fwrite(&p.second,1,1,o); while(n&3){fputc(0,o);n++;} }
 std::ifstream f("data/ukforms.txt"); std::string w; uint32_t bits=3659739u*14; bits=(bits+31)&~31u; std::vector<uint8_t> b(bits/8);
 while(f>>w){ uint64_t h=hash64(cv.from_bytes(w)); uint32_t x=h,y=(uint32_t)(h>>32)|1; for(int i=0;i<9;i++){uint32_t k=((uint64_t)(uint32_t)(x+i*y)*bits)>>32; b[k>>3]|=1<<(k&7);} }
 fwrite(&bits,4,1,o); fwrite(b.data(),1,b.size(),o); const char*ho=getenv("HOLD");
 for(int lang:{L_EN,L_UK,L_RU}){ const int N=Tri::N; std::vector<double> c3(N*N*N),c2(N*N),c1(N); double tot=0; std::ifstream f(lang==L_EN?"data/en.txt":lang==L_RU?"data/ru.txt":"data/uk.txt"); int z;
  while(f>>w>>z){ WStr x=cv.from_bytes(w); if(z<(lang==L_EN?20:15)||x.size()<3||(ho&&(hash64(x)>>40&3)==0))continue; bool ok=true; for(auto c:x)ok&=Tri::idx(lang,c)>0; if(!ok)continue;
   int a=0,b=0; for(size_t i=0;i<=x.size();i++){int c=i<x.size()?Tri::idx(lang,x[i]):0; c3[(a*N+b)*N+c]++;c2[b*N+c]++;c1[c]++;tot++;a=b;b=c;} }
  std::vector<double> s2(N),s3(N*N); for(int i=0;i<N*N;i++)s2[i/N]+=c2[i]; for(int i=0;i<N*N*N;i++)s3[i/N]+=c3[i]; Tri t;
  for(int i=0;i<N*N*N;i++){ int c=i%N,b=i/N%N; double p1=(c1[c]+.5)/(tot+N*.5),p2=(c2[b*N+c]+5*p1)/(s2[b]+5),p3=(c3[i]+5*p2)/(s3[i/N]+5); t.t[i]=(int16_t)std::max(-1500.,100*log(p3)); }
  fwrite(t.t.data(),2,t.t.size(),o); }
 int z; for(int g=0;g<2;g++){ std::unordered_set<WStr> P; auto add=[&](const WStr&x){for(size_t n=4;n<=8&&n<=x.size();n++)P.insert(x.substr(0,n));};
  auto fr=[&](const char*p){std::ifstream f(p);while(f>>w>>z)if(z>=15)add(cv.from_bytes(w));};
  if(g)fr("data/ru.txt"); else { std::ifstream f("data/ukforms.txt");while(f>>w)add(cv.from_bytes(w)); fr("data/uk.txt"); fr("data/en.txt"); }
  uint32_t pb=((uint32_t)P.size()*20+31)&~31u; std::vector<uint8_t> B(pb/8); for(auto&x:P){uint64_t h=hash64(x);uint32_t a=h,y=(uint32_t)(h>>32)|1;for(int i=0;i<9;i++){uint32_t k=((uint64_t)(uint32_t)(a+i*y)*pb)>>32;B[k>>3]|=1<<(k&7);}}
  fwrite(&pb,4,1,o);fwrite(B.data(),1,B.size(),o); printf("prefixes %zu\n",P.size()); }
 fclose(o); }
