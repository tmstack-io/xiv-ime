/* xivime: an IMM32 IME for Wine that hands the actual input method work to
 * fcitx5 (through xivimed, see link.c).
 *
 * What the application sees is an ordinary Windows IME: open / close status,
 * a composition string, a candidate list and result strings, all through
 * IMM32. The application draws them itself; this module has no windows.
 *
 * Which keys go to fcitx5, and when:
 *
 *   - Input method inactive: only keys that could switch it on (see
 *     key_is_hotkey). Everything else is left to the application untouched,
 *     so ordinary play never waits on the daemon.
 *   - Active, nothing composed: keys that type a character are claimed in
 *     ImeProcessKey but only sent to fcitx5 from ImeToAsciiEx. An application
 *     calls TranslateMessage (which leads to ImeToAsciiEx) only while a text
 *     field has focus. A game outside its chat box therefore never feeds
 *     fcitx5, and still sees the key as a key press.
 *   - Composing: every key goes to fcitx5 from ImeToAsciiEx.
 *
 * If the daemon does not answer, the IME closes itself and keys pass through.
 *
 * The log never contains text: no characters, composition or results.
 */
#include <stdarg.h>
#include <stdio.h>

#include "xivime.h"

#define UI_CLASS L"XivImeUI"
#define KEY_TIMEOUT_MS 400
#define HOTKEY_TIMEOUT_MS 1500 /* the first activation starts Mozc's conversion server */
#define MAX_CANDIDATES 16
#define MAX_COMP 512
#define MAX_CLAUSES 32
#define COMP_FLAGS (GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS | GCS_DELTASTART)

static HINSTANCE g_inst;
static CRITICAL_SECTION g_lock;
static HANDLE g_log = INVALID_HANDLE_VALUE;
static BOOL g_log_tried;

static struct
{
    BOOL composing;        /* the application was sent WM_IME_STARTCOMPOSITION */
    BOOL cands_open;       /* ... and IMN_OPENCANDIDATE */
    BOOL pre_handled;      /* ImeProcessKey already gave the current key to fcitx5 */
    BOOL await_translate;  /* a key was claimed; ImeToAsciiEx should follow */
    WCHAR comp[MAX_COMP];  /* what the application currently shows */
    BYTE attr[MAX_COMP];
    UINT comp_len, cursor;
} g;

/* One answer from the daemon, converted to what IMM32 wants. */
struct update
{
    BOOL handled, open;
    WCHAR commit[4096]; /* as many characters as the daemon sends bytes at most */
    UINT commit_len;
    WCHAR comp[MAX_COMP];
    BYTE attr[MAX_COMP];
    DWORD clause[MAX_CLAUSES + 1]; /* clause boundaries, first is 0 */
    UINT comp_len, clause_count, cursor;
    int selected;
    UINT cand_count;
    WCHAR cands[MAX_CANDIDATES][96];
};

struct msg_queue
{
    XIM_TRANSMSG msgs[12];
    UINT count;
};

/* ---- logging ------------------------------------------------------------- */

/* XIVIME_LOG names the log file; "off" disables it. Default: C:\xivime.log */
void trace( const char *fmt, ... )
{
    char buf[512];
    va_list args;
    DWORD written;
    int n, len;

    if (!g_log_tried)
    {
        WCHAR path[MAX_PATH];
        DWORD len = GetEnvironmentVariableW( L"XIVIME_LOG", path, MAX_PATH );

        g_log_tried = TRUE;
        if (!len || len >= MAX_PATH) lstrcpyW( path, L"C:\\xivime.log" );
        if (lstrcmpiW( path, L"off" ))
            g_log = CreateFileW( path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL, NULL );
    }
    if (g_log == INVALID_HANDLE_VALUE) return;

    n = snprintf( buf, sizeof(buf), "%08lu %04lx ", (unsigned long)GetTickCount(), (unsigned long)GetCurrentThreadId() );
    va_start( args, fmt );
    len = vsnprintf( buf + n, sizeof(buf) - n - 1, fmt, args );
    va_end( args );
    if (len < 0) len = 0;
    if (len > (int)sizeof(buf) - n - 2) len = sizeof(buf) - n - 2; /* truncated: drop the terminator too */
    n += len;
    buf[n++] = '\n';
    WriteFile( g_log, buf, n, &written, NULL );
}

/* ---- writing IMM32 structures -------------------------------------------- */

static void queue_msg( struct msg_queue *q, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (q->count >= ARRAYSIZE(q->msgs)) return;
    q->msgs[q->count].message = msg;
    q->msgs[q->count].wParam = wparam;
    q->msgs[q->count].lParam = lparam;
    q->count++;
}

static DWORD align4( DWORD v ) { return (v + 3) & ~3u; }

/* Fill ctx->hCompStr with the composition string and / or a result string. */
static BOOL write_comp_str( XIM_INPUTCONTEXT *ctx, const struct update *u )
{
    DWORD comp_clause_size = (u->clause_count + 1) * sizeof(DWORD), result_clause_size = 2 * sizeof(DWORD);
    DWORD attr_size = align4( u->comp_len ), comp_size = align4( (u->comp_len + 1) * sizeof(WCHAR) );
    DWORD result_size = align4( (u->commit_len + 1) * sizeof(WCHAR) );
    DWORD size = sizeof(XIM_COMPOSITIONSTRING) + attr_size + comp_clause_size + comp_size + result_clause_size + result_size;
    XIM_COMPOSITIONSTRING *cs;
    HIMCC handle;
    DWORD offset, *clause;
    BYTE *base;

    if (!(handle = ImmReSizeIMCC( ctx->hCompStr, size ))) return FALSE;
    ctx->hCompStr = handle;
    if (!(cs = ImmLockIMCC( handle ))) return FALSE;

    base = (BYTE *)cs;
    memset( cs, 0, size );
    cs->dwSize = size;
    offset = sizeof(*cs);

    if (u->comp_len)
    {
        cs->dwCompAttrLen = u->comp_len;
        cs->dwCompAttrOffset = offset;
        memcpy( base + offset, u->attr, u->comp_len );
        offset += attr_size;

        cs->dwCompClauseLen = comp_clause_size;
        cs->dwCompClauseOffset = offset;
        memcpy( base + offset, u->clause, comp_clause_size );
        offset += comp_clause_size;

        cs->dwCompStrLen = u->comp_len;
        cs->dwCompStrOffset = offset;
        memcpy( base + offset, u->comp, u->comp_len * sizeof(WCHAR) );
        offset += comp_size;

        cs->dwCursorPos = u->cursor;
    }

    if (u->commit_len)
    {
        cs->dwResultClauseLen = result_clause_size;
        cs->dwResultClauseOffset = offset;
        clause = (DWORD *)(base + offset);
        clause[0] = 0;
        clause[1] = u->commit_len;
        offset += result_clause_size;

        cs->dwResultStrLen = u->commit_len;
        cs->dwResultStrOffset = offset;
        memcpy( base + offset, u->commit, u->commit_len * sizeof(WCHAR) );
    }

    ImmUnlockIMCC( handle );
    return TRUE;
}

/* Fill ctx->hCandInfo with one candidate list ('show' FALSE clears it). */
static BOOL write_candidates( XIM_INPUTCONTEXT *ctx, const struct update *u, BOOL show )
{
    UINT i, count = show ? u->cand_count : 0;
    DWORD list_header = sizeof(CANDIDATELIST) + (count ? count - 1 : 0) * sizeof(DWORD);
    DWORD size = sizeof(XIM_CANDIDATEINFO) + list_header, offset;
    XIM_CANDIDATEINFO *info;
    CANDIDATELIST *list;
    HIMCC handle;

    for (i = 0; i < count; i++) size += align4( (lstrlenW( u->cands[i] ) + 1) * sizeof(WCHAR) );

    if (!(handle = ImmReSizeIMCC( ctx->hCandInfo, size ))) return FALSE;
    ctx->hCandInfo = handle;
    if (!(info = ImmLockIMCC( handle ))) return FALSE;

    memset( info, 0, size );
    info->dwSize = size;
    if (count)
    {
        info->dwCount = 1;
        info->dwOffset[0] = sizeof(*info);

        list = (CANDIDATELIST *)((BYTE *)info + info->dwOffset[0]);
        list->dwSize = size - sizeof(*info);
        list->dwStyle = IME_CAND_READ;
        list->dwCount = count;
        list->dwSelection = (UINT)u->selected < count ? (UINT)u->selected : 0;
        list->dwPageStart = 0;
        list->dwPageSize = count;

        offset = list_header;
        for (i = 0; i < count; i++)
        {
            DWORD len = (lstrlenW( u->cands[i] ) + 1) * sizeof(WCHAR);
            list->dwOffset[i] = offset;
            memcpy( (BYTE *)list + offset, u->cands[i], len );
            offset += align4( len );
        }
    }

    ImmUnlockIMCC( handle );
    return TRUE;
}

/* Deliver queued messages outside of ImeToAsciiEx. Called without the IME
 * lock: ImmGenerateMessage sends the messages one by one, and the application
 * may call back into the IME from its handler. When that nested call has
 * messages of its own, they go behind the ones still waiting here. */
static void generate_messages( HIMC himc, XIM_INPUTCONTEXT *ctx, const struct msg_queue *q )
{
    DWORD pending = ctx->dwNumMsgBuf;
    XIM_TRANSMSG *buf;
    HIMCC handle;

    if (!q->count) return;
    if (pending > 64) pending = 0;
    if (!(handle = ImmReSizeIMCC( ctx->hMsgBuf, (pending + q->count) * sizeof(XIM_TRANSMSG) ))) return;
    ctx->hMsgBuf = handle;
    if (!(buf = ImmLockIMCC( handle ))) return;
    memcpy( buf + pending, q->msgs, q->count * sizeof(XIM_TRANSMSG) );
    ImmUnlockIMCC( handle );
    ctx->dwNumMsgBuf = pending + q->count;
    ImmGenerateMessage( himc );
}

/* ---- daemon answers ------------------------------------------------------ */

static UINT utf8_to_wide( const char *text, size_t len, WCHAR *out, UINT capacity )
{
    int n;
    if (!text || !len || !capacity) return 0;
    n = MultiByteToWideChar( CP_UTF8, 0, text, (int)len, out, (int)capacity );
    return n > 0 ? (UINT)n : 0;
}

static BOOL parse_update( struct xbuf *in, struct update *u )
{
    char raw[MAX_COMP * 3];
    WCHAR wide[512];
    UINT segments, count, i, n, raw_len = 0, start;
    BOOL converting = FALSE;
    BYTE seg_attr[MAX_CLAUSES];
    UINT seg_end[MAX_CLAUSES];
    const char *text;
    size_t len;
    int cursor;

    memset( u, 0, sizeof(*u) );
    u->handled = xb_get8( in );
    u->open = xb_get8( in );
    text = xb_get_str( in, &len );
    u->commit_len = utf8_to_wide( text, len, u->commit, ARRAYSIZE(u->commit) );

    segments = xb_get16( in );
    for (i = 0; i < segments; i++)
    {
        DWORD format = xb_get32( in );

        text = xb_get_str( in, &len );
        if (in->bad) return FALSE;
        n = utf8_to_wide( text, len, u->comp + u->comp_len, MAX_COMP - u->comp_len );
        if (!n || u->clause_count == MAX_CLAUSES || raw_len + len > sizeof(raw)) continue;
        memcpy( raw + raw_len, text, len );
        raw_len += (UINT)len;
        u->comp_len += n;
        if (format & XIVIME_FMT_HIGHLIGHT) converting = TRUE;
        seg_attr[u->clause_count] = (format & XIVIME_FMT_HIGHLIGHT) != 0;
        seg_end[u->clause_count++] = u->comp_len;
    }
    cursor = (int)xb_get32( in );

    /* The highlighted segment is the one being converted; while there is one,
     * the other segments are converted text, otherwise all of it is raw input. */
    for (i = 0, start = 0; i < u->clause_count; start = seg_end[i++])
    {
        BYTE attr = seg_attr[i] ? ATTR_TARGET_CONVERTED : converting ? ATTR_CONVERTED : ATTR_INPUT;
        memset( u->attr + start, attr, seg_end[i] - start );
        u->clause[i + 1] = seg_end[i];
    }
    /* fcitx5 counts the cursor in UTF-8 bytes */
    if (cursor < 0 || (UINT)cursor > raw_len) cursor = (int)raw_len;
    u->cursor = cursor ? (UINT)MultiByteToWideChar( CP_UTF8, 0, raw, cursor, NULL, 0 ) : 0;
    if (u->cursor > u->comp_len) u->cursor = u->comp_len;

    u->selected = (int)xb_get32( in );
    count = xb_get16( in );
    for (i = 0; i < count; i++)
    {
        xb_get_str( in, &len ); /* label ("1. "): applications number the list themselves */
        text = xb_get_str( in, &len );
        if (in->bad) return FALSE;
        if (u->cand_count == MAX_CANDIDATES) continue;
        /* every entry is kept, even an unusable one, so that 'selected' stays right */
        n = utf8_to_wide( text, len, wide, ARRAYSIZE(wide) );
        if (!n) wide[n++] = ' ';
        if (n > ARRAYSIZE(u->cands[0]) - 1)
        {
            n = ARRAYSIZE(u->cands[0]) - 1;
            if (IS_HIGH_SURROGATE( wide[n - 1] )) n--;
        }
        memcpy( u->cands[u->cand_count], wide, n * sizeof(WCHAR) );
        u->cands[u->cand_count++][n] = 0;
    }
    return !in->bad;
}

/* Turn a daemon answer into IMM32 state and the messages announcing it. */
static void apply_update( XIM_INPUTCONTEXT *ctx, const struct update *u, struct msg_queue *q )
{
    /* Mozc also offers suggestions while typing (selected < 0). IMM32 has no
     * notion of a list without a selection, so only real conversions are shown. */
    BOOL show_cands = u->cand_count && u->selected >= 0 && u->comp_len;
    BOOL changed = u->comp_len != g.comp_len || u->cursor != g.cursor ||
                   memcmp( u->comp, g.comp, u->comp_len * sizeof(WCHAR) ) || memcmp( u->attr, g.attr, u->comp_len );

    if (g.cands_open && !show_cands)
    {
        write_candidates( ctx, u, FALSE );
        queue_msg( q, WM_IME_NOTIFY, IMN_CLOSECANDIDATE, 1 );
        g.cands_open = FALSE;
    }

    if ((u->commit_len || u->comp_len) && !g.composing)
    {
        queue_msg( q, WM_IME_STARTCOMPOSITION, 0, 0 );
        g.composing = TRUE;
    }
    if (u->commit_len || (g.composing && changed))
    {
        LPARAM flags = 0;
        WPARAM last = 0;

        write_comp_str( ctx, u );
        if (u->commit_len)
        {
            flags |= GCS_RESULTSTR | GCS_RESULTCLAUSE;
            last = u->commit[u->commit_len - 1];
        }
        /* a commit that ends the composition is announced as a result only */
        if (changed && (u->comp_len || !u->commit_len))
        {
            flags |= COMP_FLAGS;
            if (u->comp_len) last = u->comp[u->comp_len - 1];
        }
        queue_msg( q, WM_IME_COMPOSITION, last, flags );
    }
    if (g.composing && !u->comp_len)
    {
        queue_msg( q, WM_IME_ENDCOMPOSITION, 0, 0 );
        g.composing = FALSE;
    }

    memcpy( g.comp, u->comp, u->comp_len * sizeof(WCHAR) );
    memcpy( g.attr, u->attr, u->comp_len );
    g.comp_len = u->comp_len;
    g.cursor = u->cursor;

    if (show_cands)
    {
        write_candidates( ctx, u, TRUE );
        queue_msg( q, WM_IME_NOTIFY, g.cands_open ? IMN_CHANGECANDIDATE : IMN_OPENCANDIDATE, 1 );
        g.cands_open = TRUE;
    }
}

/* Make the IMM32 open status follow fcitx5. This is what ImmSetOpenStatus
 * does, except that the notification is queued behind the composition
 * messages instead of overtaking them. */
static void sync_open( XIM_INPUTCONTEXT *ctx, BOOL open, struct msg_queue *q )
{
    if (!ctx->fOpen == !open) return;
    ctx->fOpen = open;
    queue_msg( q, WM_IME_NOTIFY, IMN_SETOPENSTATUS, 0 );
}

/* End the composition on the application side, optionally keeping the text. */
static void finish_composition( XIM_INPUTCONTEXT *ctx, struct msg_queue *q, BOOL commit )
{
    struct update u;

    if (!g.composing && !g.cands_open) return;
    memset( &u, 0, sizeof(u) );
    u.selected = -1;
    if (commit && g.comp_len)
    {
        memcpy( u.commit, g.comp, g.comp_len * sizeof(WCHAR) );
        u.commit_len = g.comp_len;
    }
    apply_update( ctx, &u, q );
}

/* One request to the daemon. On success the answer has been applied and
 * '*handled' says whether fcitx5 used the key. On failure the IME shuts
 * itself: composition dropped, status closed, so keys reach the application. */
static BOOL daemon_request( XIM_INPUTCONTEXT *ctx, struct msg_queue *q, BYTE type, const void *payload,
                            DWORD payload_len, DWORD timeout_ms, BOOL *handled )
{
    struct update u;
    struct xbuf reply;
    BOOL ok = link_request( type, payload, payload_len, timeout_ms, &reply );

    if (handled) *handled = FALSE;
    if (ok && !parse_update( &reply, &u ))
    {
        /* fcitx5 and this side no longer agree on the state: start over */
        link_fail( "xivimed sent an answer that makes no sense" );
        ok = FALSE;
    }
    if (!ok)
    {
        finish_composition( ctx, q, FALSE );
        sync_open( ctx, FALSE, q );
        return FALSE;
    }
    if (type == XM_RESET) finish_composition( ctx, q, FALSE );
    else apply_update( ctx, &u, q );
    sync_open( ctx, u.open, q );
    if (handled) *handled = u.handled;
    return TRUE;
}

enum key_result { KEY_UNUSED, KEY_HANDLED, KEY_LOST /* the daemon did not answer */ };

static enum key_result send_key( XIM_INPUTCONTEXT *ctx, struct msg_queue *q, const struct key_info *key, DWORD timeout_ms )
{
    unsigned char payload[13];
    struct xbuf out;
    BOOL handled;

    if (!key->keysym) return KEY_UNUSED;
    xb_init( &out, payload, sizeof(payload) );
    xb_put32( &out, key->keysym );
    xb_put32( &out, key->keycode );
    xb_put32( &out, key->mods );
    xb_put8( &out, 0 );
    if (!daemon_request( ctx, q, XM_KEY, payload, sizeof(payload), timeout_ms, &handled )) return KEY_LOST;
    return handled ? KEY_HANDLED : KEY_UNUSED;
}

/* Drop the composition here and in fcitx5. */
static void cancel_composition( XIM_INPUTCONTEXT *ctx, struct msg_queue *q )
{
    if (!g.composing && !g.cands_open) return;
    daemon_request( ctx, q, XM_RESET, NULL, 0, KEY_TIMEOUT_MS, NULL );
}

/* ---- IME UI window ------------------------------------------------------- */

static LRESULT CALLBACK ui_wnd_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_IME_SETCONTEXT:
    case WM_IME_NOTIFY:
    case WM_IME_CONTROL:
    case WM_IME_SELECT:
    case WM_IME_STARTCOMPOSITION:
    case WM_IME_COMPOSITION:
    case WM_IME_ENDCOMPOSITION:
    case WM_IME_COMPOSITIONFULL:
    case WM_IME_REQUEST:
    case WM_IME_CHAR:
    case WM_IME_KEYDOWN:
    case WM_IME_KEYUP:
        /* the application draws everything; the IME has no UI of its own */
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

/* ---- IME entry points ---------------------------------------------------- */

BOOL WINAPI ImeInquire( XIM_IMEINFO *info, WCHAR *ui_class, DWORD flags )
{
    WNDCLASSEXW wc = {.cbSize = sizeof(wc)};

    wc.style = CS_IME;
    wc.lpfnWndProc = ui_wnd_proc;
    wc.cbWndExtra = 2 * sizeof(LONG_PTR);
    wc.hInstance = g_inst;
    wc.lpszClassName = UI_CLASS;
    RegisterClassExW( &wc );

    lstrcpyW( ui_class, UI_CLASS );
    memset( info, 0, sizeof(*info) );
    info->fdwProperty = IME_PROP_UNICODE | IME_PROP_AT_CARET;
    info->fdwConversionCaps = IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE | IME_CMODE_KATAKANA | IME_CMODE_ROMAN;
    info->fdwSentenceCaps = IME_SMODE_PHRASEPREDICT;
    info->fdwUICaps = UI_CAP_2700;
    info->fdwSCSCaps = 0;
    info->fdwSelectCaps = SELECT_CAP_CONVERSION | SELECT_CAP_SENTENCE;
    return TRUE;
}

BOOL WINAPI ImeDestroy( UINT reserved )
{
    UnregisterClassW( UI_CLASS, g_inst );
    return TRUE;
}

BOOL WINAPI ImeSelect( HIMC himc, BOOL select )
{
    XIM_INPUTCONTEXT *ctx;

    if (!(ctx = ImmLockIMC( himc ))) return TRUE;
    if (select) ctx->fdwConversion = IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE | IME_CMODE_ROMAN;
    ImmUnlockIMC( himc );
    return TRUE;
}

BOOL WINAPI ImeSetActiveContext( HIMC himc, BOOL active )
{
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;
    unsigned char focused = active ? 1 : 0;

    if (!(ctx = ImmLockIMC( himc ))) return TRUE;
    /* Only a process that already talks to the daemon reports focus. The
     * connection itself is opened by the first key that needs it: Wine loads
     * the IME into every process of the prefix, and most never type. */
    EnterCriticalSection( &g_lock );
    if (ctx->hWnd && link_is_up())
    {
        if (!active) cancel_composition( ctx, &q );
        /* the answer carries fcitx5's open status, which the context then follows */
        daemon_request( ctx, &q, XM_FOCUS, &focused, 1, KEY_TIMEOUT_MS, NULL );
    }
    LeaveCriticalSection( &g_lock );
    generate_messages( himc, ctx, &q );
    ImmUnlockIMC( himc );
    return TRUE;
}

BOOL WINAPI NotifyIME( HIMC himc, DWORD action, DWORD index, DWORD value )
{
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;

    if (!(ctx = ImmLockIMC( himc ))) return FALSE;
    EnterCriticalSection( &g_lock );

    switch (action)
    {
    case NI_CONTEXTUPDATED:
        if (value == IMC_SETOPENSTATUS)
        {
            /* the application changed the status through ImmSetOpenStatus: fcitx5 follows */
            unsigned char open = ctx->fOpen ? 1 : 0;
            if (!open) cancel_composition( ctx, &q );
            daemon_request( ctx, &q, XM_SET_OPEN, &open, 1, HOTKEY_TIMEOUT_MS, NULL );
        }
        break;
    case NI_COMPOSITIONSTR:
        /* FFXIV sends CPS_CANCEL whenever its chat box closes */
        if (index == CPS_CANCEL) cancel_composition( ctx, &q );
        else if (index == CPS_COMPLETE && g.composing)
        {
            struct xbuf reply;
            finish_composition( ctx, &q, TRUE );
            link_request( XM_RESET, NULL, 0, KEY_TIMEOUT_MS, &reply );
        }
        break;
    case NI_CLOSECANDIDATE:
        if (g.cands_open)
        {
            struct update none = {.selected = -1};
            write_candidates( ctx, &none, FALSE );
            queue_msg( &q, WM_IME_NOTIFY, IMN_CLOSECANDIDATE, 1 );
            g.cands_open = FALSE;
        }
        break;
    case NI_SELECTCANDIDATESTR:
        if (g.cands_open)
        {
            unsigned char payload[4];
            struct xbuf out;
            xb_init( &out, payload, sizeof(payload) );
            xb_put32( &out, value );
            daemon_request( ctx, &q, XM_SELECT, payload, sizeof(payload), KEY_TIMEOUT_MS, NULL );
        }
        break;
    }

    LeaveCriticalSection( &g_lock );
    generate_messages( himc, ctx, &q );
    ImmUnlockIMC( himc );
    return TRUE;
}

BOOL WINAPI ImeProcessKey( HIMC himc, UINT vkey, LPARAM lparam, const BYTE *state )
{
    UINT scan = (lparam >> 16) & 0x1ff;
    BOOL up = (lparam >> 31) & 1, ret = FALSE;
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;
    struct key_info key;

    vkey = LOWORD(vkey);
    if (!(ctx = ImmLockIMC( himc ))) return FALSE;
    EnterCriticalSection( &g_lock );

    if (g.await_translate)
    {
        /* The last claimed key never reached ImeToAsciiEx: the application is
         * not translating keys, so no text field has focus any more. */
        g.await_translate = FALSE;
        cancel_composition( ctx, &q );
    }
    g.pre_handled = FALSE;

    if (up || key_is_modifier( vkey )) ret = FALSE;
    else if (g.composing) ret = TRUE;
    else if (key_is_hotkey( vkey, state ))
    {
        /* Handled right here, so that the input method can be switched even
         * where the application does not translate keys. */
        key_translate( vkey, scan, state, &key );
        ret = g.pre_handled = send_key( ctx, &q, &key, HOTKEY_TIMEOUT_MS ) == KEY_HANDLED;
    }
    else if (!ctx->fOpen) ret = FALSE;
    else if ((state[VK_CONTROL] & 0x80) || (state[VK_MENU] & 0x80) || (state[VK_LWIN] & 0x80) || (state[VK_RWIN] & 0x80))
        ret = FALSE;
    else
    {
        key_translate( vkey, scan, state, &key );
        ret = key.printable;
    }

    if (ret && !g.pre_handled) g.await_translate = TRUE;
    LeaveCriticalSection( &g_lock );
    generate_messages( himc, ctx, &q );
    ImmUnlockIMC( himc );
    return ret;
}

UINT WINAPI ImeToAsciiEx( UINT vkey, UINT scan, const BYTE *state, XIM_TRANSMSGLIST *out, UINT flags, HIMC himc )
{
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;
    struct key_info key;
    UINT i;

    vkey = LOWORD(vkey);
    if (scan & 0x8000) return 0; /* key up */
    if (!(ctx = ImmLockIMC( himc ))) return 0;
    EnterCriticalSection( &g_lock );

    g.await_translate = FALSE;
    if (g.pre_handled) g.pre_handled = FALSE;
    else
    {
        BOOL was_composing = g.composing;
        enum key_result result;

        key_translate( vkey, scan, state, &key );
        result = send_key( ctx, &q, &key, KEY_TIMEOUT_MS );
        /* A key fcitx5 did not use goes to the application as if there were
         * no IME. Not so the key during which the daemon was lost while
         * composing: it was meant for the composition that just vanished
         * (an Enter would send the half-typed chat line). */
        if (result == KEY_UNUSED || (result == KEY_LOST && !was_composing))
        {
            /* with Ctrl or Alt held the key is a shortcut (Ctrl+V), not the letter */
            BOOL shortcut = (key.mods & (XIVIME_MOD_CTRL | XIVIME_MOD_ALT | XIVIME_MOD_SUPER)) != 0;

            if (key.printable && !shortcut) queue_msg( &q, WM_CHAR, key.ch, 1 | ((LPARAM)(scan & 0x1ff) << 16) );
            else queue_msg( &q, WM_KEYDOWN, vkey, 1 | ((LPARAM)(scan & 0x1ff) << 16) );
        }
    }

    LeaveCriticalSection( &g_lock );
    ImmUnlockIMC( himc );

    /* Wine drops everything when the count reaches the size of its buffer */
    if (q.count >= out->uMsgCount) q.count = out->uMsgCount ? out->uMsgCount - 1 : 0;
    for (i = 0; i < q.count; i++) out->TransMsg[i] = q.msgs[i];
    return q.count;
}

BOOL WINAPI ImeSetCompositionString( HIMC himc, DWORD index, const void *comp, DWORD comp_len,
                                     const void *read, DWORD read_len )
{
    return FALSE;
}

BOOL WINAPI ImeConfigure( HKL hkl, HWND hwnd, DWORD mode, void *data ) { return FALSE; }
DWORD WINAPI ImeConversionList( HIMC himc, const WCHAR *source, CANDIDATELIST *dest, DWORD dest_len, UINT flag ) { return 0; }
LRESULT WINAPI ImeEscape( HIMC himc, UINT escape, void *data ) { return 0; }
BOOL WINAPI ImeRegisterWord( const WCHAR *reading, DWORD style, const WCHAR *string ) { return FALSE; }
BOOL WINAPI ImeUnregisterWord( const WCHAR *reading, DWORD style, const WCHAR *string ) { return FALSE; }
UINT WINAPI ImeGetRegisterWordStyle( UINT count, STYLEBUFW *styles ) { return 0; }
UINT WINAPI ImeEnumRegisterWord( REGISTERWORDENUMPROCW proc, const WCHAR *reading, DWORD style,
                                 const WCHAR *string, void *data ) { return 0; }
DWORD WINAPI ImeGetImeMenuItems( HIMC himc, DWORD flags, DWORD type, IMEMENUITEMINFOW *parent,
                                 IMEMENUITEMINFOW *menu, DWORD size ) { return 0; }

BOOL WINAPI DllMain( HINSTANCE inst, DWORD reason, void *reserved )
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        g_inst = inst;
        InitializeCriticalSection( &g_lock );
        DisableThreadLibraryCalls( inst );
    }
    return TRUE;
}
