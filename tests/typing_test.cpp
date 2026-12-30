#include <windows.h>
#include <cstdio>
#include <string>
#include <thread>
#include "../tables.h"
static std::wstring txt; static HWND W; static int mode; static bool win;
static void setl(int k){ static const UINT_PTR L[]={0x04090409,0x04220422,0x04190419}; SetPropW(W,L"LFLANG",(HANDLE)L[k]); }
static int idx(UINT_PTR h){ int p=h&0x3ff; return p==0x22?1:p==0x19?2:0; }
static int uk(){ return idx((UINT_PTR)GetPropW(W,L"LFLANG")); }
LRESULT CALLBACK P(HWND h,UINT m,WPARAM w,LPARAM l){
 if(m==WM_INPUTLANGCHANGEREQUEST){ if(mode==2)Sleep(60); if(mode!=1)setl(idx((UINT_PTR)l)); return 0;}
 if(m==WM_CHAR||m==WM_USER){ if(m==WM_CHAR&&w<32)return 0; txt+=(wchar_t)w; return 0;}
 if(m==WM_KEYUP&&(w==VK_LWIN))win=false;
 if(m==WM_KEYDOWN){ if(w==VK_LWIN){win=true;return 0;} if(w==VK_SPACE){ if(win)setl((uk()+1)%3); else txt+=L' '; return 0;}
  if(w==VK_BACK){ if(GetKeyState(VK_CONTROL)<0)txt.clear(); else if(!txt.empty())txt.pop_back(); return 0;} if(w==VK_RETURN){txt+=L'|';return 0;}
  if(w!=VK_PACKET&&GetKeyState(VK_CONTROL)>=0){ if(wchar_t c=tabChar((l>>16)&0xff,GetKeyState(VK_SHIFT)<0,uk()))txt+=c; } return 0;}
 return DefWindowProcW(h,m,w,l);}
static int gap; static bool ctrlUndo;
static void key(WORD vk,WORD sc,bool up){ INPUT i{};i.type=1;i.ki.wVk=vk;i.ki.wScan=sc;i.ki.dwFlags=up?2:0;SendInput(1,&i,sizeof i);}
static void tap(WORD vk,WORD sc){ key(vk,sc,0); if(gap)Sleep(gap/3); key(vk,sc,1); if(gap)Sleep(gap*2/3);}
static void type(const wchar_t*s){ for(;*s;s++){ if(*s==L' '){tap(VK_SPACE,57);continue;} if(*s==L'<'){tap(VK_BACK,14);continue;} if(*s==L'|'){tap(VK_RETURN,28);continue;} if(*s==L'1'){ if(ctrlUndo){key(VK_CONTROL,29,0);tap('Q',16);key(VK_CONTROL,29,1);} else tap(VK_F1,59);continue;} if(*s==L'2'){tap(VK_F2,60);continue;}
  for(int sh=0;sh<2;sh++)for(int k=0;k<52;k++)if(T_EN[sh][k]==*s){ WORD vk=MapVirtualKeyW(k+2,1); if(sh)key(VK_SHIFT,42,0); tap(vk,k+2); if(sh)key(VK_SHIFT,42,1);} } }
static int bad;
static void T(const char*name,int startuk,const wchar_t*in,const wchar_t*want){ for(int md=0;md<3;md++)for(int g:{0,45}){ mode=md;gap=g; SetForegroundWindow(W); Sleep(30); type(L"|"); Sleep(200); txt.clear(); setl(startuk); SetForegroundWindow(W); type(in); Sleep(900);
  bool ok=txt==want; if(!ok)bad++; char a[400]; WideCharToMultiByte(65001,0,txt.c_str(),-1,a,400,0,0); printf("%s mode%d gap%d %s -> %s\n",ok?"ok  ":"FAIL",md,g,name,a); fflush(stdout);} }
int main(int argc,char**){ ctrlUndo=argc>1; WNDCLASSW c{};c.lpfnWndProc=P;c.lpszClassName=L"T";c.hInstance=GetModuleHandleW(0);RegisterClassW(&c);
 W=CreateWindowW(L"T",L"t",WS_OVERLAPPEDWINDOW|WS_VISIBLE,50,50,300,200,0,0,0,0); setl(false); SetForegroundWindow(W);SetFocus(W);
 std::thread([]{ Sleep(1500);
  T("basic",false,L"ghbdsn ",L"привіт ");
  T("sentence, all keys after switch",false,L"ghbdsn zr cghfdb? lheu ",L"привіт як справи, друг ");
  T("to EN",true,L"hello world ",L"hello world ");
  T("caps+punct",false,L"Ghbdsn? ",L"Привіт, ");
  T("fine EN",false,L"window is open ",L"window is open ");
  T("enter",false,L"ghbdsn|",L"привіт|");
  T("mid-word",false,L"ghbdsn",L"привіт");
  T("mid-word EN",true,L"vention",L"vention");
  T("mid undo",false,L"ljgjvj1vjuf ghbdsn ",L"ljgjvjvjuf привіт ");
  T("undo",false,L"ghbdsn 1",L"ghbdsn ");
  SetPropW(W,L"LFPWD",(HANDLE)1); T("password",false,L"ljgjvjuf|cjywt",L"ljgjvjuf|cjywt"); RemovePropW(W,L"LFPWD");
  T("undo exception",false,L"ghbdsn ",L"ghbdsn ");
  T("backspace edit",false,L"cjywq <<t ",L"сонце ");
  T("backspace unknown",false,L"<<<ljgjvjuf ",L"допомога ");
  T("pause",false,L"2ljgjvjuf 2",L"ljgjvjuf ");
  T("vention",true,L"vention ",L"vention ");
  T("vnetion",true,L"vnetion vention ",L"vnetion vention ");
  T("fast long",false,L"rjy.ibyf cjywt ljgjvjuf lzre. dfv ",L"конюшина сонце допомога дякую вам ");
  T("RU from EN",0,L"ghbdtn rfr ltkf ",L"привет как дела ");
  T("RU keeps RU",2,L"ghbdtn 'nj ",L"привет это ");
  T("UK typed in RU",2,L"ghbdsn ",L"привіт ");
  T("EN from RU",2,L"hello world ",L"hello world ");
  T("UK after RU",0,L"cjywt cdsnbnm ",L"сонце світить ");
  printf("BAD=%d\n",bad); fflush(stdout); ExitProcess(0);}).detach();
 MSG m; while(GetMessageW(&m,0,0,0)>0){ if(m.message==WM_KEYDOWN&&m.wParam==VK_PACKET)TranslateMessage(&m); DispatchMessageW(&m);} }
