/* Windows key events -> what fcitx5 expects (X11 keysym, keycode, modifiers). */
#include "xivime.h"

#ifndef VK_DBE_ALPHANUMERIC
#define VK_DBE_ALPHANUMERIC 0xF0
#define VK_DBE_KATAKANA 0xF1
#define VK_DBE_HIRAGANA 0xF2
#define VK_DBE_ROMAN 0xF5
#define VK_DBE_NOROMAN 0xF6
#endif

static const struct
{
    BYTE vkey;
    WORD keysym;
    BYTE keycode;
} special_keys[] =
{
    {VK_BACK, 0xff08, 22},
    {VK_TAB, 0xff09, 23},
    {VK_RETURN, 0xff0d, 36},
    {VK_ESCAPE, 0xff1b, 9},
    {VK_PRIOR, 0xff55, 112},
    {VK_NEXT, 0xff56, 117},
    {VK_END, 0xff57, 115},
    {VK_HOME, 0xff50, 110},
    {VK_LEFT, 0xff51, 113},
    {VK_UP, 0xff52, 111},
    {VK_RIGHT, 0xff53, 114},
    {VK_DOWN, 0xff54, 116},
    {VK_INSERT, 0xff63, 118},
    {VK_DELETE, 0xffff, 119},
    /* Japanese keyboard. winex11 reports Hankaku/Zenkaku as VK_DBE_SBCSCHAR. */
    {VK_KANJI, 0xff2a, 49},
    {VK_DBE_SBCSCHAR, 0xff2a, 49},
    {VK_DBE_DBCSCHAR, 0xff2a, 49},
    {VK_CONVERT, 0xff23, 100},
    {VK_NONCONVERT, 0xff22, 102},
    {VK_KANA, 0xff27, 101},
    {VK_DBE_HIRAGANA, 0xff27, 101},
    {VK_DBE_KATAKANA, 0xff26, 101},
    {VK_DBE_ALPHANUMERIC, 0xff30, 66},
};

BOOL key_is_modifier( UINT vkey )
{
    switch (vkey)
    {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT:
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
    case VK_LWIN: case VK_RWIN:
    case VK_CAPITAL: case VK_NUMLOCK: case VK_SCROLL:
        return TRUE;
    }
    return FALSE;
}

static BOOL down( const BYTE *state, UINT vkey ) { return (state[vkey] & 0x80) != 0; }

BOOL key_is_hotkey( UINT vkey, const BYTE *state )
{
    switch (vkey)
    {
    case VK_KANA: case VK_JUNJA: case VK_FINAL: case VK_KANJI:
    case VK_CONVERT: case VK_NONCONVERT: case VK_ACCEPT: case VK_MODECHANGE:
    case VK_DBE_ALPHANUMERIC: case VK_DBE_KATAKANA: case VK_DBE_HIRAGANA:
    case VK_DBE_SBCSCHAR: case VK_DBE_DBCSCHAR: case VK_DBE_ROMAN: case VK_DBE_NOROMAN:
        return TRUE;
    case VK_SPACE:
        return down( state, VK_CONTROL ) || down( state, VK_MENU ) || down( state, VK_LWIN ) || down( state, VK_RWIN );
    }
    return FALSE;
}

void key_translate( UINT vkey, UINT scan, const BYTE *state, struct key_info *info )
{
    BYTE plain[256];
    WCHAR chars[4];
    UINT i;
    int n;

    memset( info, 0, sizeof(*info) );
    if (down( state, VK_SHIFT )) info->mods |= XIVIME_MOD_SHIFT;
    if (down( state, VK_CONTROL )) info->mods |= XIVIME_MOD_CTRL;
    if (down( state, VK_MENU )) info->mods |= XIVIME_MOD_ALT;
    if (down( state, VK_LWIN ) || down( state, VK_RWIN )) info->mods |= XIVIME_MOD_SUPER;
    if (state[VK_CAPITAL] & 1) info->mods |= XIVIME_MOD_CAPS;
    if (state[VK_NUMLOCK] & 1) info->mods |= XIVIME_MOD_NUM;

    for (i = 0; i < ARRAYSIZE(special_keys); i++)
    {
        if (special_keys[i].vkey != vkey) continue;
        info->keysym = special_keys[i].keysym;
        info->keycode = special_keys[i].keycode;
        return;
    }
    if (vkey >= VK_F1 && vkey <= VK_F12)
    {
        info->keysym = 0xffbe + (vkey - VK_F1);
        return;
    }

    /* The character this key types, ignoring Ctrl and Alt: fcitx5 wants the
     * key's own symbol plus the modifier bits, not a control character. */
    memcpy( plain, state, sizeof(plain) );
    plain[VK_CONTROL] = plain[VK_LCONTROL] = plain[VK_RCONTROL] = 0;
    plain[VK_MENU] = plain[VK_LMENU] = plain[VK_RMENU] = 0;
    n = ToUnicodeEx( vkey, scan & 0xff, plain, chars, ARRAYSIZE(chars), 0, GetKeyboardLayout( 0 ) );
    if (n != 1 || chars[0] < 0x20 || chars[0] == 0x7f) return;

    info->ch = chars[0];
    info->printable = TRUE;
    /* Latin-1 characters are their own keysym; the rest use the Unicode range */
    info->keysym = chars[0] < 0x100 ? chars[0] : 0x01000000 | chars[0];
    /* On the main block an X11 keycode is the PC scan code plus 8. The two
     * keys only a Japanese keyboard has are the exception. */
    if ((scan & 0x1ff) == 0x7d) info->keycode = 132;     /* yen */
    else if ((scan & 0x1ff) == 0x73) info->keycode = 97; /* backslash / ro */
    else if (!(scan & 0x100)) info->keycode = (scan & 0xff) + 8;
}
