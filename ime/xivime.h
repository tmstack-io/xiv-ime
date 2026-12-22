/* Internal declarations shared by the files of xivime.ime. */
#ifndef XIVIME_H
#define XIVIME_H

#include "immdev_min.h"
#include "../common/proto.h"

/* xivime.c */
void trace( const char *fmt, ... );

/* link.c: the connection to xivimed. Callers hold the IME lock. */

/* Send one request and wait for its XM_STATE. 'reply' then covers the state
 * payload. Connects first when necessary. After a failure the daemon is left
 * alone for a few seconds, so a dead daemon costs one timeout, not one per key. */
BOOL link_request( BYTE type, const void *payload, DWORD payload_len, DWORD timeout_ms, struct xbuf *reply );
BOOL link_is_up( void );
void link_close( void );
/* Give up on the connection (for instance after an answer that makes no
 * sense) and leave the daemon alone for a few seconds. */
void link_fail( const char *why );

/* keymap.c */
struct key_info
{
    DWORD keysym;   /* X11 keysym; 0 when the key has no translation */
    DWORD keycode;  /* X11 keycode, best effort; 0 when unknown */
    DWORD mods;     /* XIVIME_MOD_* */
    WCHAR ch;       /* the character the key types, when 'printable' */
    BOOL printable;
};

BOOL key_is_modifier( UINT vkey );
/* Keys that may switch the input method on or off (Hankaku/Zenkaku, Henkan,
 * Ctrl+Space, ...). Only these are shown to fcitx5 while nothing is being composed. */
BOOL key_is_hotkey( UINT vkey, const BYTE *state );
void key_translate( UINT vkey, UINT scan, const BYTE *state, struct key_info *info );

#endif
