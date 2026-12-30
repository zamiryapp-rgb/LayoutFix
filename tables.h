#pragma once
static const wchar_t *T_EN[2] = {L"1234567890-=\0\0qwertyuiop[]\0\0asdfghjkl;'`\0\\zxcvbnm,./", L"!@#$%^&*()_+\0\0QWERTYUIOP{}\0\0ASDFGHJKL:\"~\0|ZXCVBNM<>?"};
static const wchar_t *T_UK[2] = {L"1234567890-=\0\0йцукенгшщзхї\0\0фівапролджє'\0ґячсмитьбю.", L"!\"№;%:?*()_+\0\0ЙЦУКЕНГШЩЗХЇ\0\0ФІВАПРОЛДЖЄ'\0ҐЯЧСМИТЬБЮ,"};
static wchar_t tabChar(DWORD scan, bool shift, bool uk) { return scan >= 2 && scan <= 53 ? (uk ? T_UK : T_EN)[shift][scan - 2] : 0; }
