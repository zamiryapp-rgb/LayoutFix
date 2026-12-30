// Одруківки: скільки штучних помилок виправлено правильно і скільки справжніх рідкісних слів зіпсовано.
#include "../core.h"
#include <cstdio>
#include <fstream>
#include <random>
#include <chrono>
#include <codecvt>
#include <locale>
static std::wstring_convert<std::codecvt_utf8_utf16<char16_t>,char16_t> cv;
int main(){ std::ifstream f("data/dict.bin",std::ios::binary); std::string d((std::istreambuf_iterator<char>(f)),{}); Engine e; if(!e.dict.load((uint8_t*)d.data(),d.size()))return 1; std::mt19937 R(1);
 for(int lang:{L_UK,L_EN,L_RU}){ const char*p=lang==L_UK?"data/uk.txt":lang==L_EN?"data/en.txt":"data/ru.txt"; const WStr abc=lang==L_EN?u"abcdefghijklmnopqrstuvwxyz":lang==L_RU?u"абвгдежзийклмнопрстуфхцчшщыьэюя":u"абвгдеєжзиіїйклмнопрстуфхцчшщьюя";
  const char*kn[]={"перестановка","пропуск","зайва","сусідня"}; int n[4]={},ok[4]={},bad[4]={},rn=0,rb=0; std::string ex,exr; std::ifstream g(p);std::string w;int z; double us=0;int calls=0;
  while(g>>w>>z){ WStr x=cv.from_bytes(w),o; if(x.size()<5||x.find_first_of(u"-'")!=WStr::npos)continue;
   if(z<=14&&z>=10){ rn++; if(e.fixTypo(x,lang,o)){rb++; if(exr.size()<400&&R()%20==0)exr+=w+">"+cv.to_bytes(o)+" ";} }
   if(z<33||!e.solid(lang,x))continue;
   for(int k=0;k<4;k++){ WStr t=x; size_t i=1+R()%(x.size()-2); if(k==0){if(t[i]==t[i+1])continue;std::swap(t[i],t[i+1]);} if(k==1)t.erase(i,1); if(k==2)t.insert(i,1,t[i]); if(k==3){std::vector<char16_t>c;for(auto y:abc)if(y!=t[i]&&Engine::adjacent(lang,t[i],y))c.push_back(y);if(c.empty())continue;t[i]=c[R()%c.size()];}
    if(t.size()<5)continue; n[k]++; auto a=std::chrono::steady_clock::now(); bool r=e.fixTypo(t,lang,o); us+=std::chrono::duration<double,std::micro>(std::chrono::steady_clock::now()-a).count();calls++; if(r){ if(o==x)ok[k]++; else {bad[k]++; if(ex.size()<300&&R()%5==0)ex+=cv.to_bytes(x)+":"+cv.to_bytes(t)+">"+cv.to_bytes(o)+" ";} } } }
  printf("%s:",p); for(int k=0;k<4;k++)printf(" %s %.1f%%/%.2f%%",kn[k],100.*ok[k]/n[k],100.*bad[k]/n[k]); printf("  рідкісні слова змінено %.2f%% з %d, %.0f мкс\n  не те: %s\n  рідкісні: %s\n",100.*rb/rn,rn,us/calls,ex.c_str(),exr.c_str()); }
 for(auto w:{"Првиіт,","допомгоа","дякюу","замірник","штапик","Алютех","Коваленко","профіль","склопакет","звтра","recieve","teh","becuase","Vention","github","дверний","фурнітура","ламінація","підвіконння"}){WStr o;bool r=false;WStr x=cv.from_bytes(w);r=e.fixTypo(x,latin(low(x[0]))?L_EN:L_UK,o);printf("%s->%s ",w,r?cv.to_bytes(o).c_str():"=");} puts("");
 for(auto w:{"пРИВІТ","ПРИВІТ","привіт","Привіт","пРИВІТ, ЯК СПРАВИ?","I","Привіт, як справи"})printf("%s->%s ",w,cv.to_bytes(Engine::nextCase(cv.from_bytes(w))).c_str()); puts(""); }
