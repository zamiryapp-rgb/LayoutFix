#include "../core.h"
#include <cstdio>
#include <fstream>
#include <iostream>
#include <map>
#include <codecvt>
#include <locale>
#include <algorithm>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ std::ifstream f("data/dict.bin",std::ios::binary); std::string d((std::istreambuf_iterator<char>(f)),{}); Engine e; e.dict.load((uint8_t*)d.data(),d.size());
 WStr en=u"`qwertyuiop[]asdfghjkl;'zxcvbnm,./~QWERTYUIOP{}ASDFGHJKL:\"ZXCVBNM<>?|\\", uk=u"'йцукенгшщзхїфівапролджєячсмитьбю.'ЙЦУКЕНГШЩЗХЇФІВАПРОЛДЖЄЯЧСМИТЬБЮ,ґґ";
 auto conv=[&](const WStr&s,const WStr&a,const WStr&b){WStr r;for(auto c:s){auto i=a.find(c);r+=i==WStr::npos?c:b[i];}return r;};
 auto load=[](const char*p){std::vector<std::pair<int,WStr>>v;std::ifstream f(p);std::string w;int z;while(f>>w>>z)v.push_back({-z,cv.from_bytes(w)});std::stable_sort(v.begin(),v.end(),[](auto&a,auto&b){return a.first<b.first;});return v;};
 auto U=load("data/uk.txt"),E_=load("data/en.txt");
 auto run=[&](const char*name,auto&v,int n,bool wrong,int lang){ const WStr&own=lang==L_UK?uk:en,&oth=lang==L_UK?en:uk; int o=lang==L_UK?L_EN:L_UK; int c=0,t=0;double wt=0,wc=0; std::string ex;int k=0;
  for(auto&p:v){ if(!Engine::wordOf(lang,p.second)||p.second.find(u'ґ')!=WStr::npos||(lang==L_UK&&p.second.find_first_of(u"ыэёъ")!=WStr::npos))continue; if(t>=n)break;t++; WStr x=conv(p.second,own,oth); bool r=wrong?e.shouldFix(x,p.second,o,lang):e.shouldFix(p.second,x,lang,o);
   double q=__builtin_pow(10,-p.first/10.);wt+=q; if(r){c++;wc+=q;} if(r!=wrong&&k++<35)ex+=cv.to_bytes(p.second)+"("+cv.to_bytes(x)+") ";}
  printf("%s top%d: fixed %.2f%%  weighted %.3f%%\n   %s\n",name,t,100.*c/t,100*wc/wt,ex.c_str()); };
 for(int n:{5000,50000}){ run("UK wrong (want 100)",U,n,true,L_UK); run("EN wrong (want 100)",E_,n,true,L_EN); run("UK ok (want 0)",U,n,false,L_UK); run("EN ok (want 0)",E_,n,false,L_EN);} }
