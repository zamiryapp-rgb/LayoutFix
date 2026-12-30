// Лише для тестів у wine: три умовні розкладки, мова береться з властивості вікна.
static HKL current(const Target& t) { return (HKL)GetPropW(t.root, L"LFLANG"); }
static std::vector<HKL> layouts() { return {(HKL)0x04090409, (HKL)0x04220422, (HKL)0x04190419}; }
#include "tables.h"
static std::wstring render(const std::vector<Key>& k, HKL h) { std::wstring s; for (auto& x : k) if (wchar_t c = tabChar(x.scan, x.shift, prim(h) == L_UK ? 1 : prim(h) == L_RU ? 2 : 0)) s += c; return s; }
static bool ignoreInjected(DWORD) { return false; }
