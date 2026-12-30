// Три мови разом: яку розкладку вибирає програма для слова, набраного не там.
#include "../core.h"
#include <cstdio>
#include <fstream>
#include <map>
#include <codecvt>
#include <locale>
#include <algorithm>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ std::ifstream f("data/dict.bin",std::ios::binary); std::string d((std::istreambuf_iterator<char>(f)),{}); Engine e; if(!e.dict.load((uint8_t*)d.data(),d.size()))return 1;
 std::map<int,WStr> K={{L_EN,u"`qwertyuiop[]asdfghjkl;'zxcvbnm,."},{L_UK,u"'йцукенгшщзхїфівапролджєячсмитьбю"},{L_RU,u"ёйцукенгшщзхъфывапролджэячсмитьбю"}}; std::map<int,const char*> N={{L_EN,"en"},{L_UK,"uk"},{L_RU,"ru"}};
 auto conv=[&](const WStr&s,int a,int b){WStr r;for(auto c:s){auto i=K[a].find(c);if(i==WStr::npos)return WStr();r+=K[b][i];}return r;};
 for(int three=0;three<2;three++) for(int want:{L_EN,L_UK,L_RU}){ if(!three&&want==L_RU)continue; std::vector<std::pair<int,WStr>>v;{std::ifstream g(std::string("data/")+N[want]+".txt");std::string w;int z;while(g>>w>>z)v.push_back({-z,cv.from_bytes(w)});} std::stable_sort(v.begin(),v.end(),[](auto&a,auto&b){return a.first<b.first;});
  for(int typed:{L_EN,L_UK,L_RU}){ if(!three&&typed==L_RU)continue; int n=0,ok=0,bad=0,mid=0,midbad=0; std::string ex; for(auto&p:v){ if(n>=30000)break; if(want==L_UK&&(p.second.size()<3||!e.dict.form(p.second)))continue; WStr o=conv(p.second,want,typed); if(o.empty())continue; n++;
    auto cand=[&](size_t k){std::vector<Engine::Cand>c;for(int l:{L_UK,L_RU,L_EN})if(l!=typed&&(three||l!=L_RU))c.push_back({l,conv(p.second.substr(0,k),want,l)});return c;};
    auto c=cand(99); int i=e.choose(o,c,typed,want==L_RU?L_RU:L_UK,false); WStr res=i<0?o:c[i].text; bool good=res==p.second; ok+=good; if(!good&&i>=0)bad++; if(!good&&ex.size()<170)ex+=cv.to_bytes(p.second)+">"+cv.to_bytes(res)+" ";
    for(size_t k=4;k<=p.second.size();k++){auto c=cand(k);int i=e.choose(o.substr(0,k),c,typed,want==L_RU?L_RU:L_UK,true);if(i>=0){mid++;if(typed==want)midbad++;break;}} }
   printf("%d мови: слово %s, розкладка %s: n=%d правильно %.2f%% зіпсовано %.2f%% посередині %.2f%%  [%s]\n",2+three,N[want],N[typed],n,100.*ok/n,100.*bad/n,100.*mid/n,ex.c_str()); } } }
