#pragma once
static const wchar_t *T_ALL[3][2] = {
    {L"1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;'`\0\\zxcvbnm,./", L"!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?"},
    {L"1234567890-=\0\0йцукенгшщзхї\0\0фівапролджє'\0ґячсмитьбю.", L"!\"№;%:?*()_+\0\0ЙЦУКЕНГШЩЗХЇ\0\0ФІВАПРОЛДЖЄ'\0ҐЯЧСМИТЬБЮ,"},
    {L"1234567890-=\0\0йцукенгшщзхъ\0\0фывапролджэё\0\\ячсмитьбю.", L"!\"№;%:?*()_+\0\0ЙЦУКЕНГШЩЗХЪ\0\0ФЫВАПРОЛДЖЭЁ\0/ЯЧСМИТЬБЮ,"}};
#define T_EN T_ALL[0]
static wchar_t tabChar(DWORD scan, bool shift, int lang) { return scan >= 2 && scan <= 53 ? T_ALL[lang][shift][scan - 2] : 0; }
