/* Wire protocol between xivime.ime (inside Wine) and xivimed (native).
 *
 * Transport: TCP on 127.0.0.1. Wine 10.8 has no AF_UNIX, so a Windows module
 * cannot reach a Unix socket. The daemon writes
 * "<port> <client token> <daemon token>\n" to $XDG_RUNTIME_DIR/xivime/endpoint
 * (mode 0600). The client token proves that the client can read that file;
 * the daemon token, returned in XM_WELCOME, proves the same of whoever is
 * listening on the port, before the client sends it any key.
 *
 * Every frame:   u32 length of what follows | u8 type | u32 seq | payload
 * Integers are little-endian. A string is u16 byte length + UTF-8 bytes.
 *
 * The IME sends one request and waits for exactly one reply with the same
 * seq: XM_WELCOME for XM_HELLO, XM_STATE for everything else. There are no
 * unsolicited frames.
 *
 * The two sides are installed separately (the IME is copied into the Wine
 * prefix, the daemon comes from the package), so each tells the other its
 * XIVIME_PROTO_VERSION and both refuse to go on when the numbers differ.
 *
 *   XM_HELLO    client token[32] | u32 pid | u32 protocol version
 *   XM_KEY      u32 keysym | u32 keycode | u32 modifiers | u8 release
 *   XM_FOCUS    u8 focused
 *   XM_RESET    (drop the composition)
 *   XM_SELECT   i32 candidate index on the current page
 *   XM_SET_OPEN u8 open
 *
 *   XM_WELCOME  daemon token[32] | u32 protocol version
 *   XM_STATE    u8 handled | u8 open
 *               | str commit
 *               | u16 segments | (u32 format, str text)* | i32 cursor (bytes)
 *               | i32 selected candidate | u16 candidates | (str label, str text)*
 */
#ifndef XIVIME_PROTO_H
#define XIVIME_PROTO_H

#include <stdint.h>
#include <string.h>

#define XIVIME_PROTO_VERSION 1 /* change whenever a frame layout changes */
#define XIVIME_TOKEN_LEN 32
#define XIVIME_MAX_FRAME 65536
#define XIVIME_FRAME_HEADER 9 /* length + type + seq */

enum
{
    XM_HELLO = 1,
    XM_KEY = 2,
    XM_FOCUS = 3,
    XM_RESET = 4,
    XM_SELECT = 5,
    XM_SET_OPEN = 6,
    XM_STATE = 0x80,
    XM_WELCOME = 0x81,
};

/* modifier bits, as fcitx5 defines them */
#define XIVIME_MOD_SHIFT 0x01
#define XIVIME_MOD_CAPS 0x02
#define XIVIME_MOD_CTRL 0x04
#define XIVIME_MOD_ALT 0x08
#define XIVIME_MOD_NUM 0x10
#define XIVIME_MOD_SUPER 0x40

/* text format bits of a composition segment, as fcitx5 defines them */
#define XIVIME_FMT_UNDERLINE 0x08
#define XIVIME_FMT_HIGHLIGHT 0x10

struct xbuf
{
    unsigned char *data;
    size_t size, pos;
    int bad; /* set on overflow / underflow; later calls are no-ops */
};

static inline void xb_init( struct xbuf *b, void *data, size_t size )
{
    b->data = data;
    b->size = size;
    b->pos = 0;
    b->bad = 0;
}

static inline void xb_put( struct xbuf *b, const void *src, size_t len )
{
    if (b->bad || len > b->size - b->pos) { b->bad = 1; return; }
    if (len) memcpy( b->data + b->pos, src, len );
    b->pos += len;
}

static inline void xb_put8( struct xbuf *b, uint8_t v ) { xb_put( b, &v, 1 ); }

static inline void xb_put16( struct xbuf *b, uint16_t v )
{
    unsigned char raw[2] = {(unsigned char)v, (unsigned char)(v >> 8)};
    xb_put( b, raw, 2 );
}

static inline void xb_put32( struct xbuf *b, uint32_t v )
{
    unsigned char raw[4] = {(unsigned char)v, (unsigned char)(v >> 8), (unsigned char)(v >> 16), (unsigned char)(v >> 24)};
    xb_put( b, raw, 4 );
}

static inline void xb_put_str( struct xbuf *b, const char *text, size_t len )
{
    if (len > 0xffff) len = 0xffff;
    xb_put16( b, (uint16_t)len );
    xb_put( b, text, len );
}

static inline const unsigned char *xb_get( struct xbuf *b, size_t len )
{
    const unsigned char *p;
    if (b->bad || len > b->size - b->pos) { b->bad = 1; return NULL; }
    p = b->data + b->pos;
    b->pos += len;
    return p;
}

static inline uint8_t xb_get8( struct xbuf *b )
{
    const unsigned char *p = xb_get( b, 1 );
    return p ? p[0] : 0;
}

static inline uint16_t xb_get16( struct xbuf *b )
{
    const unsigned char *p = xb_get( b, 2 );
    return p ? (uint16_t)(p[0] | p[1] << 8) : 0;
}

static inline uint32_t xb_get32( struct xbuf *b )
{
    const unsigned char *p = xb_get( b, 4 );
    return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
}

/* Returns a pointer into the buffer (not NUL-terminated) and its length. */
static inline const char *xb_get_str( struct xbuf *b, size_t *len )
{
    *len = xb_get16( b );
    return (const char *)xb_get( b, *len );
}

#endif
