// Словники та рішення "чи це слово набране не в тій розкладці".
// Не залежить від Windows, тому перевіряється окремо.
#pragma once
#include <cstdint>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using WStr = std::u16string;
enum Lang { L_NONE = 0, L_EN = 0x09, L_RU = 0x19, L_UK = 0x22 };

inline uint64_t hash64(const WStr& s) {
    uint64_t h = 1469598103934665603ull;
    for (char16_t c : s) { h ^= c; h *= 1099511628211ull; }
    h ^= h >> 32; h *= 0x9E3779B97F4A7C15ull; h ^= h >> 29;
    return h;
}

inline char16_t low(char16_t c) {
    if (c >= u'A' && c <= u'Z') return c + 32;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (c == 0x490) return 0x491;
    if (c == 0x2019 || c == 0x2BC) return u'\'';
    return c;
}
inline char16_t upc(char16_t c) {
    if ((c >= u'a' && c <= u'z') || (c >= 0x430 && c <= 0x44F)) return c - 32;
    if (c >= 0x450 && c <= 0x45F) return c - 80;
    return c == 0x491 ? 0x490 : c;
}
inline bool isUp(char16_t c) { return low(c) != c && c != 0x2019 && c != 0x2BC; }
inline bool latin(char16_t c) { return c >= u'a' && c <= u'z'; }
inline bool cyr(char16_t c) { return (c >= 0x430 && c <= 0x45F) || c == 0x491; }

// Файл: "LFD2", далі для EN, UK, RU: n, n*u32 (відсортовані геші), n*u8 (частота*10),
// далі m (кількість біт), m/8 байтів фільтра Блума з усіма формами українських слів,
// три моделі сполучень літер (EN, UK, RU) і два фільтри початків слів (EN+UK, RU).
// Модель сполучень літер: наскільки незнайоме слово схоже на слово цієї мови.
struct Tri {
    static const int N = 36;  // 0 = межа слова
    std::vector<int16_t> t = std::vector<int16_t>(N * N * N);  // 100*ln(p)
    static int idx(int lang, char16_t c) {
        if (lang == L_EN) return latin(c) ? c - u'a' + 1 : -1;
        static const WStr uk = u"абвгґдеєжзиіїйклмнопрстуфхцчшщьюя'", ru = u"абвгдеёжзийклмнопрстуфхцчшщъыьэюя";
        const WStr& abc = lang == L_RU ? ru : uk;
        size_t i = abc.find(c); return i == WStr::npos ? -1 : (int)i + 1;
    }
    double prefixScore(int lang, const WStr& w) const { return score(lang, w, false); }
    double score(int lang, const WStr& w, bool end = true) const {  // середнє на літеру
        int a = 0, b = 0; double s = 0;
        for (size_t i = 0; i < w.size() + end; i++) {
            int c = i < w.size() ? idx(lang, w[i]) : 0;
            if (c < 0) return -99;
            s += t[(a * N + b) * N + c]; a = b; b = c;
        }
        return s / 100 / (w.size() + end);
    }
};

struct Dict {
    struct Tab { uint32_t n = 0; const uint32_t* h = nullptr; const uint8_t* f = nullptr; };
    Tab en, uk, ru;
    uint32_t bits = 0; const uint8_t* bloom = nullptr;
    Tri triEn, triUk, triRu;
    struct Bloom { uint32_t bits = 0; const uint8_t* p = nullptr; } pre[2];  // початки слів, 4-8 літер: EN+UK, RU
    const Tri& tri(int lang) const { return lang == L_EN ? triEn : lang == L_RU ? triRu : triUk; }

    bool load(const uint8_t* p, size_t size) {
        if (size < 4 || memcmp(p, "LFD2", 4)) return false;
        p += 4;
        for (Tab* t : {&en, &uk, &ru}) {
            memcpy(&t->n, p, 4); p += 4;
            t->h = (const uint32_t*)p; p += 4 * (size_t)t->n;
            t->f = p; p += (t->n + 3) & ~3u;
        }
        memcpy(&bits, p, 4); bloom = p + 4; p = bloom + bits / 8;
        for (Tri* t : {&triEn, &triUk, &triRu}) { memcpy(t->t.data(), p, t->t.size() * 2); p += t->t.size() * 2; }
        for (Bloom& b : pre) { memcpy(&b.bits, p, 4); b.p = p + 4; p += 4 + b.bits / 8; }
        return true;
    }
    int freq(int lang, const WStr& w) const {
        const Tab& t = lang == L_EN ? en : lang == L_UK ? uk : ru;
        uint32_t k = (uint32_t)hash64(w), a = 0, b = t.n;
        while (a < b) { uint32_t m = (a + b) / 2; if (t.h[m] < k) a = m + 1; else b = m; }
        return a < t.n && t.h[a] == k ? t.f[a] : 0;
    }
    bool form(const WStr& w) const {  // будь-яка форма слова з повного словника
        return has(bloom, bits, w);
    }
    bool prefix(int lang, const WStr& w) const { const Bloom& b = pre[lang == L_RU]; return has(b.p, b.bits, w.substr(0, 8)); }
    static bool has(const uint8_t* bl, uint32_t n, const WStr& w) {
        uint64_t h = hash64(w); uint32_t x = (uint32_t)h, y = (uint32_t)(h >> 32) | 1;
        for (int i = 0; i < 9; i++) {
            uint32_t b = (uint32_t)(((uint64_t)(uint32_t)(x + i * y) * n) >> 32);
            if (!(bl[b >> 3] >> (b & 7) & 1)) return false;
        }
        return true;
    }
};

struct Engine {
    Dict dict;
    std::unordered_set<WStr> words, exceptions, shortUk, shortEn, shortRu;

    Engine() {
        auto fill = [](std::unordered_set<WStr>& s, const char16_t* p) {
            WStr w;
            for (;; p++) if (*p == u' ' || !*p) { s.insert(w); w.clear(); if (!*p) break; } else w += *p;
        };
        fill(shortUk, u"а в з і й о у я є як не на до за по це то чи же ні ти ми ви "
                      u"де ну бо що їх її та от ще вже із зі ок те ті ці би ця їм цю їй аж ту");
        fill(shortRu, u"а в и к о с у я не на но по до за из от он мы вы ты то же бы да её ее их им ну уж во со ко об ни ли");
        fill(shortEn, u"a i an as at be by do go he if in is it me my no of on or so to up us we ok hi am");
    }

    // Слово без розділових знаків по краях, малими літерами.
    static WStr core(const WStr& s) {
        size_t a = 0, b = s.size();
        auto in = [](char16_t c, const char16_t* set) { for (; *set; set++) if (*set == c) return true; return false; };
        while (a < b && in(s[a], u"(\"'«[{")) a++;
        while (b > a && in(s[b - 1], u".,;:!?)\"'»]}")) b--;
        WStr r;
        for (size_t i = a; i < b; i++) r += low(s[i]);
        return r;
    }
    static bool wordOf(int lang, const WStr& w) {  // лише літери мови, апостроф і дефіс усередині
        if (w.empty()) return false;
        bool prev = false;
        for (char16_t c : w) {
            bool l = lang == L_EN ? latin(c) : cyr(c);
            if (!l && !((c == u'\'' || c == u'-') && prev)) return false;
            prev = l;
        }
        return prev;
    }
    int freq(int lang, const WStr& w) const { return wordOf(lang, w) ? dict.freq(lang, w) : 0; }

    const std::unordered_set<WStr>& shorts(int lang) const { return lang == L_EN ? shortEn : lang == L_RU ? shortRu : shortUk; }
    // Справжнє слово кириличної мови (для захисту від хибних виправлень).
    bool cyrWord(int lang, const WStr& w) const {
        return wordOf(lang, w) && (lang == L_UK ? dict.form(w) : dict.freq(L_RU, w) >= 20);
    }

    // Українська <-> російська: ті самі клавіші, різняться лише кілька літер (і/ы, ї/ъ, є/э).
    bool shouldFixCyr(const WStr& a, const WStr& b, int src, int dst) const {
        if (!wordOf(dst, b) || b.size() < a.size()) return false;
        if (b.size() < 3) return shorts(dst).count(b) && !shorts(src).count(a);
        int fa = freq(src, a), fb = freq(dst, b);
        // набране теж трапляється: виправляти, лише якщо відповідник набагато частіший ("мені", а не "мены")
        if (cyrWord(src, a) ? src == L_UK || fb < 45 || fb - fa < 20 : fa >= 25 && fb - fa < 5) return false;
        return dst == L_UK ? dict.form(b) || freq(L_UK, b) >= 25 : freq(L_RU, b) >= 25;
    }

    // Через дефіс: обидві частини мають бути словами.
    bool known(int lang, const WStr& w) const {
        if (!wordOf(lang, w)) return false;
        if (words.count(w)) return true;
        if (lang == L_UK && w.size() >= 4 && dict.form(w)) return true;
        if (dict.freq(lang, w) >= 15) return true;
        size_t d = w.find(u'-');
        return d != WStr::npos && d >= 2 && w.size() - d > 2 && known(lang, w.substr(0, d)) && known(lang, w.substr(d + 1));
    }

    // Незнайоме слово (бренд, назва): набране неможливе для своєї мови, а відповідник схожий на справжній.
    double T_DIFF = 2.0, T_MIN = -3.3;
    bool looksLike(const WStr& old, const WStr& a, const WStr& b, int src, int dst) const {
        if (b.size() < 5 || !wordOf(dst, b) || b.find(u'-') != WStr::npos) return false;
        size_t up = 0; for (char16_t c : old) up += low(c) != c && c != 0x2019;
        if (up > 1) return false;  // абревіатури та коди
        const Tri &d = dict.tri(dst), &s = dict.tri(src);
        double sb = d.score(dst, b), sa = wordOf(src, a) ? s.score(src, a) : -9;
        return sb >= T_MIN && sb - sa >= T_DIFF;
    }

    // Посеред слова: жодне слово мови так не починається, а в іншій розкладці це звичайний початок.
    bool shouldFixPrefix(const WStr& old, const WStr& neu, int src, int dst) const {
        if ((src != L_EN && dst != L_EN) || old.size() < 4 || old.size() > 24) return false;
        WStr a, b; size_t up = 0;
        for (char16_t c : old) { a += low(c); up += low(c) != c; }
        for (char16_t c : neu) b += low(c);
        if (up > 1) return false;
        const Tri &d = dict.tri(dst), &s = dict.tri(src);
        for (char16_t c : b) if (Tri::idx(dst, c) < 0) return false;
        bool letters = true;
        for (char16_t c : a) letters &= Tri::idx(src, c) > 0;
        if (letters && dict.prefix(src, a)) return false;
        for (auto* set : {&words, &exceptions})
            for (auto& w : *set) if (w.compare(0, a.size(), a) == 0) return false;
        // знак після справжнього слова: "file.txt", "don't"
        if (!letters) {
            size_t i = 0; while (i < a.size() && Tri::idx(src, a[i]) > 0) i++;
            if (i >= 2 && freq(src, a.substr(0, i)) >= 25) return false;
        }
        double sb = d.prefixScore(dst, b), sa = letters ? s.prefixScore(src, a) : -9;
        return dict.prefix(dst, b) ? sb - sa >= P_KNOWN : b.size() >= 5 && sb >= T_MIN && sb - sa >= P_NEW;
    }
    double P_KNOWN = 1.5, P_NEW = 3.0;

    // fragment: початок слова невідомий (наприклад, після стирання), тому суворіше.
    bool shouldFix(const WStr& old, const WStr& neu, int src, int dst, bool fragment = false) const {
        for (const WStr* s : {&old, &neu})
            for (char16_t c : *s) if (c >= u'0' && c <= u'9') return false;
        for (char16_t c : old) if (c == u'@' || c == u'\\' || c == u'_') return false;
        if (old.find(u"://") != WStr::npos) return false;
        WStr a = core(old), b = core(neu);
        if (b.empty() || a == b || exceptions.count(a) || exceptions.count(b) || words.count(a)) return false;
        if (words.count(b)) return true;
        if (!wordOf(dst, b)) return false;
        if (fragment && b.size() < 4) return false;
        if (src != L_EN && dst != L_EN) return shouldFixCyr(a, b, src, dst);
        if (b.size() < 3) {
            if (src != L_EN && (a == u"шт" || a == u"мм" || a == u"см" || a == u"ш")) return false;  // одиниці
            return shorts(dst).count(b) && !shorts(src).count(a);
        }
        int fa = freq(src, a), fb = freq(dst, b);
        bool common = fb >= 45 && fb - fa >= 25;  // "еру" замість "the"
        if (src != L_EN && !common && a.size() >= 3 && cyrWord(src, a)) return false;
        if ((fa == 0 || common) && known(dst, b)) return true;
        if (fa == 0) return !fragment && looksLike(old, a, b, src, dst);
        if (common) return false;
        // Знак на краю, який в іншій розкладці є літерою: "[nj" = "хто", "oj," = "щоб".
        size_t lead = 0, tail = 0;
        while (lead < old.size() && !latin(low(old[lead])) && !cyr(low(old[lead]))) lead++;
        while (tail < old.size() && !latin(low(old[old.size() - 1 - tail])) && !cyr(low(old[old.size() - 1 - tail]))) tail++;
        bool lit = b.size() > a.size();  // край справді став літерою
        if (lit && lead && fb >= 40) return true;
        if (lit && tail && fb >= 40 && fb - fa >= 8) return true;
        // обидва варіанти трапляються: потрібна велика різниця частот (10 = у 10 разів)
        return fb >= 30 && fa < 35 && fb - fa >= 15;
    }

    // Кілька можливих мов (наприклад, українська й російська): вибрати кращу. pref - кирилиця, якою писали востаннє.
    struct Cand { int lang; WStr text; };
    int choose(const WStr& old, const std::vector<Cand>& c, int src, int pref, bool prefixOnly, bool fragment = false) const {
        int best = -1; double top = -1e9;
        for (size_t i = 0; i < c.size(); i++) {
            if (prefixOnly ? !shouldFixPrefix(old, c[i].text, src, c[i].lang) : !shouldFix(old, c[i].text, src, c[i].lang, fragment)) continue;
            WStr b = core(c[i].text);
            bool k = prefixOnly ? dict.prefix(c[i].lang, b) : b.size() < 3 ? shorts(c[i].lang).count(b) != 0 : c[i].lang == L_EN ? known(L_EN, b) : cyrWord(c[i].lang, b);
            double v = (k ? 100 : 0) + (c[i].lang == pref ? 15 : 0) + (prefixOnly ? 0 : freq(c[i].lang, b));
            if (v > top) { top = v; best = (int)i; }
        }
        return best;
    }

    // ------------------------------------------------------------ одруківки
    // Слово, за яке можна ручатися: достатньо часте і (для української) є в повному словнику.
    int solid(int lang, const WStr& w) const {
        int f = dict.freq(lang, w);
        return f >= 32 && (lang != L_UK || dict.form(w)) ? f : 0;
    }
    static bool adjacent(int lang, char16_t x, char16_t y) {  // сусідні клавіші або літери, які часто плутають
        static const char16_t* en[] = {u"qwertyuiop", u"asdfghjkl;", u"zxcvbnm,./"};
        static const char16_t* uk[] = {u"йцукенгшщзхї", u"фівапролджє'", u"ячсмитьбю. "};
        static const char16_t* ru[] = {u"йцукенгшщзхъ", u"фывапролджэё", u"ячсмитьбю. "};
        auto rows = lang == L_EN ? en : lang == L_RU ? ru : uk;
        int xr = -1, xc = 0, yr = -1, yc = 0;
        for (int r = 0; r < 3; r++) for (int c = 0; rows[r][c]; c++) {
            if (rows[r][c] == x) { xr = r; xc = c; }
            if (rows[r][c] == y) { yr = r; yc = c; }
        }
        if (xr < 0 || yr < 0) return false;
        if (xr == yr) return abs(xc - yc) == 1;
        if (yr < xr) { std::swap(xr, yr); std::swap(xc, yc); }
        return yr - xr == 1 && (xc == yc || xc == yc + 1);
    }

    // Поширені англійські помилки: вони такі часті, що трапляються навіть у словниках.
    static const std::unordered_map<WStr, WStr>& classics() {
        static const std::unordered_map<WStr, WStr> m = [] {
            std::unordered_map<WStr, WStr> r; WStr a, w; bool second = false;
            for (const char16_t* p = u"teh the adn and hte the taht that waht what wiht with jsut just knwo know recieve receive recieved received becuase because beacuse because beleive believe thier their freind friend freinds friends wich which adress address seperate separate definately definitely occured occurred untill until tommorow tomorrow tommorrow tomorrow goverment government enviroment environment begining beginning beggining beginning buisness business calender calendar collegue colleague comming coming commitee committee dissapointed disappointed existance existence foriegn foreign happend happened immediatly immediately independant independent knowlege knowledge neccessary necessary necesary necessary occassion occasion posession possession prefered preferred probaly probably recomend recommend refered referred relevent relevant succesful successful sucessful successful suprise surprise truely truly wierd weird writting writing arguement argument accomodate accommodate acheive achieve agressive aggressive apparantly apparently embarassed embarrassed maintainance maintenance publically publicly langauge language soem some abotu about peopel people";; p++) {
                if (*p && *p != u' ') { w += *p; continue; }
                if (second) r[a] = w; else a = w;
                second = !second; w.clear();
                if (!*p) return r;
            }
        }();
        return m;
    }

    // Виправляє лише очевидне: незнайоме слово, від якого рівно один крок до одного частого слова.
    bool fixTypo(const WStr& old, int lang, WStr& out) const {
        WStr a = core(old);
        if (a.size() < 3 || a.size() > 24 || !wordOf(lang, a) || a.find(u'-') != WStr::npos || a.find(u'\'') != WStr::npos) return false;
        size_t at = 0;  // де починається слово серед розділових знаків
        while (at < old.size() && low(old[at]) != a[0]) at++;
        if (at + a.size() > old.size()) return false;
        size_t ups = 0; for (size_t i = 0; i < a.size(); i++) ups += isUp(old[at + i]);
        bool cap = ups == 1 && isUp(old[at]);
        if (ups && !cap) return false;  // абревіатури, коди, змішаний регістр
        if (words.count(a) || exceptions.count(a)) return false;
        if (lang == L_EN) {
            auto c = classics().find(a);
            if (c != classics().end() && !exceptions.count(c->second)) {
                WStr w = c->second; if (cap) w[0] = upc(w[0]);
                out = old.substr(0, at) + w + old.substr(at + a.size());
                return true;
            }
        }
        size_t n = a.size();
        if (n < 4) return false;
        // Справжні слова не чіпати. Для української вирішує повний словник: часті одруківки
        // ("скількі") трапляються і в списках частот, тож сама лише частота нічого не доводить.
        int fa = dict.freq(lang, a), need = 38;
        if (lang == L_UK) {
            if (dict.form(a) || words.count(a)) return false;
            bool ruLetters = a.find_first_of(u"іїєґ'") == WStr::npos;
            if (ruLetters && dict.freq(L_RU, a) >= 25) return false;  // російське слово
            need = std::max(need, fa + 13);
        } else if (fa >= 10 || known(lang, a) || (lang == L_RU && dict.form(a))) return false;
        if (n == 4 || cap) need = std::max(need, 46);  // коротке або схоже на ім'я: лише дуже часті слова
        double best = 0, second = 0; WStr win;
        auto tryIt = [&](const WStr& w, int bonus) {
            int f = solid(lang, w);
            if (!f || f < need - 8 || exceptions.count(w)) return;
            double v = f + bonus;
            if (w == win) { best = std::max(best, v); return; }
            if (v > best) { second = best; best = v; win = w; } else second = std::max(second, v);
        };
        static const WStr abcEn = u"abcdefghijklmnopqrstuvwxyz", abcUk = u"абвгґдеєжзиіїйклмнопрстуфхцчшщьюя", abcRu = u"абвгдеёжзийклмнопрстуфхцчшщъыьэюя";
        const WStr& abc = lang == L_EN ? abcEn : lang == L_RU ? abcRu : abcUk;
        for (size_t i = 0; i + 1 < n; i++) if (a[i] != a[i + 1]) { WStr w = a; std::swap(w[i], w[i + 1]); tryIt(w, 14); }
        for (size_t i = 1; i < n; i++) {
            bool twin = a[i] == a[i - 1] || (i + 1 < n && a[i] == a[i + 1]);
            bool slip = adjacent(lang, a[i], a[i - 1]) || (i + 1 < n && adjacent(lang, a[i], a[i + 1]));
            if (twin || slip) { WStr w = a; w.erase(i, 1); tryIt(w, twin ? 12 : 3); }
        }
        for (size_t i = 1; i <= n; i++) for (char16_t c : abc) { WStr w = a; w.insert(i, 1, c); tryIt(w, a[i - 1] == c ? 8 : i == n ? -6 : 4); }
        for (size_t i = 0; i < n; i++) for (char16_t c : abc) if (c != a[i]) {
            bool mix = confusable(a[i], c);
            if (!mix && (!i || !adjacent(lang, a[i], c))) continue;
            WStr w = a; w[i] = c; tryIt(w, mix ? 6 : i + 1 == n ? -6 : i + 2 == n ? -2 : 3);
        }
        if (win.empty() || best < need || best - second < TY_GAP) return false;
        if (cap) win[0] = upc(win[0]);
        out = old.substr(0, at) + win + old.substr(at + n);
        return true;
    }
    static bool confusable(char16_t x, char16_t y) {  // плутають на слух або між мовами
        static const char16_t* sets[] = {u"иіыеэєї", u"оа", u"гґ", u"её", u"зс", u"aeiou"};
        for (auto set : sets) {
            bool p = false, q = false;
            for (auto c = set; *c; c++) { p |= *c == x; q |= *c == y; }
            if (p && q) return true;
        }
        return false;
    }
    double TY_GAP = 8;

    // Регістр: "пРИВІТ" -> "Привіт"; далі по колу: ПРИВІТ -> привіт -> Привіт -> ПРИВІТ.
    static WStr nextCase(const WStr& s, bool* capsLock = nullptr) {
        size_t up = 0, lo = 0, inv = 0; bool prevLetter = false, startLow = false;
        for (char16_t c : s) {
            bool U = isUp(c), L = !U && upc(c) != c, letter = U || L;
            up += U; lo += L;
            if (letter && !prevLetter) startLow = L; else if (U && startLow) { inv++; startLow = false; }
            prevLetter = letter || c == u'\'' || c == 0x2019;
        }
        bool swap = inv && up > lo;
        if (capsLock) *capsLock = swap || (up > 1 && !lo);
        WStr r; bool first = true;
        for (char16_t c : s) {
            bool letter = isUp(c) || upc(c) != c;
            if (swap) r += isUp(c) ? low(c) : upc(c);
            else if (up && !lo) r += up == 1 && s.size() == 1 ? low(c) : isUp(c) ? low(c) : c;
            else if (!up) { r += first && letter ? upc(c) : c; if (letter) first = false; }
            else r += upc(c);
        }
        return r;
    }
};
