/* xivime: an IMM32 IME module for Wine.
 *
 * Stage 0 (this file): a self-contained probe. It has a tiny fake conversion
 * engine instead of fcitx5, and it logs every call Wine / the application
 * makes into the IME. Its job is to answer, inside the real game:
 *   - does Wine load a registry-configured IME and route keys through it,
 *   - does the game draw the composition string and candidate list itself,
 *   - which calls does the game make when a text field gains / loses focus.
 *
 * Keys that type characters are logged as "CHAR" only, never by value.
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "immdev_min.h"

#define UI_CLASS L"XivImeUI"

static HINSTANCE g_inst;
static HANDLE g_log = INVALID_HANDLE_VALUE;
static BOOL g_log_tried;

/* ---- logging ------------------------------------------------------------- */

static void log_open( void )
{
    WCHAR path[MAX_PATH];
    DWORD len;

    if (g_log_tried) return;
    g_log_tried = TRUE;

    len = GetEnvironmentVariableW( L"XIVIME_LOG", path, MAX_PATH );
    if (!len || len >= MAX_PATH) lstrcpyW( path, L"C:\\xivime.log" );
    if (!lstrcmpiW( path, L"off" )) return;

    g_log = CreateFileW( path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL );
}

static void trace( const char *fmt, ... )
{
    char buf[512];
    va_list args;
    DWORD written;
    int n;

    log_open();
    if (g_log == INVALID_HANDLE_VALUE) return;

    n = snprintf( buf, sizeof(buf), "%08lu %04lx ", (unsigned long)GetTickCount(),
                  (unsigned long)GetCurrentThreadId() );
    va_start( args, fmt );
    n += vsnprintf( buf + n, sizeof(buf) - n - 2, fmt, args );
    va_end( args );
    if (n > (int)sizeof(buf) - 2) n = sizeof(buf) - 2;
    buf[n++] = '\n';
    WriteFile( g_log, buf, n, &written, NULL );
}

static const char *key_name( UINT vkey, char *buf, size_t size )
{
    switch (vkey)
    {
    case VK_RETURN: return "ENTER";
    case VK_ESCAPE: return "ESC";
    case VK_SPACE: return "SPACE";
    case VK_BACK: return "BACK";
    case VK_TAB: return "TAB";
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: return "SHIFT";
    case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL: return "CTRL";
    case VK_MENU: case VK_LMENU: case VK_RMENU: return "ALT";
    case VK_LEFT: case VK_RIGHT: case VK_UP: case VK_DOWN: return "ARROW";
    case VK_KANJI: return "VK_KANJI";
    case VK_DBE_SBCSCHAR: return "VK_DBE_SBCSCHAR";
    case VK_DBE_DBCSCHAR: return "VK_DBE_DBCSCHAR";
    case VK_CONVERT: return "VK_CONVERT";
    case VK_NONCONVERT: return "VK_NONCONVERT";
    case VK_PROCESSKEY: return "VK_PROCESSKEY";
    }
    if (vkey >= VK_F1 && vkey <= VK_F24) return "FKEY";
    /* anything that types a character is never logged by value */
    if ((vkey >= '0' && vkey <= '9') || (vkey >= 'A' && vkey <= 'Z') ||
        (vkey >= VK_NUMPAD0 && vkey <= VK_DIVIDE) || (vkey >= 0xBA && vkey <= 0xE2))
        return "CHAR";
    snprintf( buf, size, "vk%02x", vkey );
    return buf;
}

/* ---- fake conversion engine (stage 0 only) ------------------------------ */

static const WCHAR *const fake_cands[] = {L"日本語", L"ニホンゴ", L"にほんご", L"二本後"};
#define FAKE_CAND_COUNT (sizeof(fake_cands) / sizeof(fake_cands[0]))

static struct
{
    WCHAR raw[32];
    UINT raw_len;
    BOOL converting;
    UINT sel;
} eng;

struct msg_queue
{
    XIM_TRANSMSG msgs[8];
    UINT count;
};

static void queue_msg( struct msg_queue *q, UINT msg, WPARAM wparam, LPARAM lparam )
{
    if (q->count >= ARRAYSIZE(q->msgs)) return;
    q->msgs[q->count].message = msg;
    q->msgs[q->count].wParam = wparam;
    q->msgs[q->count].lParam = lparam;
    q->count++;
}

static DWORD align4( DWORD v ) { return (v + 3) & ~3u; }

/* Fill ctx->hCompStr with a composition string and / or a result string. */
static BOOL write_comp_str( XIM_INPUTCONTEXT *ctx, const WCHAR *comp, UINT comp_len, BYTE attr,
                            const WCHAR *result, UINT result_len )
{
    DWORD attr_size = align4( comp_len ), clause_size = 2 * sizeof(DWORD);
    DWORD comp_size = align4( (comp_len + 1) * sizeof(WCHAR) );
    DWORD result_size = align4( (result_len + 1) * sizeof(WCHAR) );
    DWORD size = sizeof(XIM_COMPOSITIONSTRING) + attr_size + clause_size + comp_size + clause_size + result_size;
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

    if (comp_len)
    {
        cs->dwCompAttrLen = comp_len;
        cs->dwCompAttrOffset = offset;
        memset( base + offset, attr, comp_len );
        offset += attr_size;

        cs->dwCompClauseLen = clause_size;
        cs->dwCompClauseOffset = offset;
        clause = (DWORD *)(base + offset);
        clause[0] = 0;
        clause[1] = comp_len;
        offset += clause_size;

        cs->dwCompStrLen = comp_len;
        cs->dwCompStrOffset = offset;
        memcpy( base + offset, comp, comp_len * sizeof(WCHAR) );
        offset += comp_size;

        cs->dwCursorPos = comp_len;
    }

    if (result_len)
    {
        cs->dwResultClauseLen = clause_size;
        cs->dwResultClauseOffset = offset;
        clause = (DWORD *)(base + offset);
        clause[0] = 0;
        clause[1] = result_len;
        offset += clause_size;

        cs->dwResultStrLen = result_len;
        cs->dwResultStrOffset = offset;
        memcpy( base + offset, result, result_len * sizeof(WCHAR) );
    }

    ImmUnlockIMCC( handle );
    return TRUE;
}

/* Fill ctx->hCandInfo with one candidate list (count == 0 clears it). */
static BOOL write_candidates( XIM_INPUTCONTEXT *ctx, const WCHAR *const *cands, UINT count, UINT sel )
{
    DWORD list_header = sizeof(CANDIDATELIST) + (count ? count - 1 : 0) * sizeof(DWORD);
    DWORD size = sizeof(XIM_CANDIDATEINFO) + list_header, offset;
    XIM_CANDIDATEINFO *info;
    CANDIDATELIST *list;
    HIMCC handle;
    UINT i;

    for (i = 0; i < count; i++) size += align4( (lstrlenW( cands[i] ) + 1) * sizeof(WCHAR) );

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
        list->dwSelection = sel;
        list->dwPageStart = 0;
        list->dwPageSize = count < 9 ? count : 9;

        offset = list_header;
        for (i = 0; i < count; i++)
        {
            DWORD len = (lstrlenW( cands[i] ) + 1) * sizeof(WCHAR);
            list->dwOffset[i] = offset;
            memcpy( (BYTE *)list + offset, cands[i], len );
            offset += align4( len );
        }
    }

    ImmUnlockIMCC( handle );
    return TRUE;
}

static const WCHAR *engine_display( UINT *len )
{
    if (eng.converting)
    {
        *len = lstrlenW( fake_cands[eng.sel] );
        return fake_cands[eng.sel];
    }
    *len = eng.raw_len;
    return eng.raw;
}

static void engine_reset( void )
{
    memset( &eng, 0, sizeof(eng) );
}

/* End the composition: commit it when 'commit', drop it otherwise. */
static void engine_finish( XIM_INPUTCONTEXT *ctx, struct msg_queue *q, BOOL commit )
{
    WCHAR result[32];
    const WCHAR *text;
    BOOL had_cands = eng.converting;
    UINT len;

    if (!eng.raw_len) return;

    text = engine_display( &len );
    memcpy( result, text, len * sizeof(WCHAR) );
    engine_reset();

    if (had_cands)
    {
        write_candidates( ctx, NULL, 0, 0 );
        queue_msg( q, WM_IME_NOTIFY, IMN_CLOSECANDIDATE, 1 );
    }

    if (commit)
    {
        write_comp_str( ctx, NULL, 0, 0, result, len );
        queue_msg( q, WM_IME_COMPOSITION, result[0], GCS_RESULTSTR | GCS_RESULTCLAUSE );
    }
    else
    {
        write_comp_str( ctx, NULL, 0, 0, NULL, 0 );
        queue_msg( q, WM_IME_COMPOSITION, 0, GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS );
    }
    queue_msg( q, WM_IME_ENDCOMPOSITION, 0, 0 );
}

static void engine_update( XIM_INPUTCONTEXT *ctx, struct msg_queue *q )
{
    const WCHAR *text;
    UINT len;

    text = engine_display( &len );
    write_comp_str( ctx, text, len, eng.converting ? ATTR_TARGET_CONVERTED : ATTR_INPUT, NULL, 0 );
    queue_msg( q, WM_IME_COMPOSITION, text[len - 1],
               GCS_COMPSTR | GCS_COMPATTR | GCS_COMPCLAUSE | GCS_CURSORPOS | GCS_DELTASTART );
}

static void engine_key( XIM_INPUTCONTEXT *ctx, struct msg_queue *q, UINT vkey )
{
    if (vkey >= 'A' && vkey <= 'Z')
    {
        if (eng.converting) engine_finish( ctx, q, TRUE );
        if (eng.raw_len >= ARRAYSIZE(eng.raw) - 1) return;
        if (!eng.raw_len) queue_msg( q, WM_IME_STARTCOMPOSITION, 0, 0 );
        eng.raw[eng.raw_len++] = 0xFF41 + (vkey - 'A'); /* full-width latin */
        engine_update( ctx, q );
        return;
    }

    if (!eng.raw_len) return;

    switch (vkey)
    {
    case VK_SPACE:
        if (!eng.converting)
        {
            eng.converting = TRUE;
            eng.sel = 0;
            write_candidates( ctx, fake_cands, FAKE_CAND_COUNT, eng.sel );
            queue_msg( q, WM_IME_NOTIFY, IMN_OPENCANDIDATE, 1 );
        }
        else
        {
            eng.sel = (eng.sel + 1) % FAKE_CAND_COUNT;
            write_candidates( ctx, fake_cands, FAKE_CAND_COUNT, eng.sel );
            queue_msg( q, WM_IME_NOTIFY, IMN_CHANGECANDIDATE, 1 );
        }
        engine_update( ctx, q );
        break;
    case VK_RETURN:
        engine_finish( ctx, q, TRUE );
        break;
    case VK_ESCAPE:
        engine_finish( ctx, q, FALSE );
        break;
    case VK_BACK:
        if (eng.converting || eng.raw_len == 1) engine_finish( ctx, q, FALSE );
        else
        {
            eng.raw_len--;
            engine_update( ctx, q );
        }
        break;
    }
}

/* Deliver queued messages outside of ImeToAsciiEx. */
static void generate_messages( HIMC himc, XIM_INPUTCONTEXT *ctx, const struct msg_queue *q )
{
    XIM_TRANSMSG *buf;
    HIMCC handle;

    if (!q->count) return;
    if (!(handle = ImmReSizeIMCC( ctx->hMsgBuf, q->count * sizeof(XIM_TRANSMSG) ))) return;
    ctx->hMsgBuf = handle;
    if (!(buf = ImmLockIMCC( handle ))) return;
    memcpy( buf, q->msgs, q->count * sizeof(XIM_TRANSMSG) );
    ImmUnlockIMCC( handle );
    ctx->dwNumMsgBuf = q->count;
    ImmGenerateMessage( himc );
}

/* Hankaku/Zenkaku arrives as VK_DBE_SBCSCHAR from winex11, VK_KANJI elsewhere. */
static BOOL is_toggle_key( UINT vkey, const BYTE *state )
{
    if ((state[VK_CONTROL] & 0x80) || (state[VK_MENU] & 0x80)) return FALSE;
    if (vkey == VK_KANJI || vkey == VK_DBE_SBCSCHAR || vkey == VK_DBE_DBCSCHAR) return TRUE;
    return FALSE;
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
        trace( "UI msg=%#x wparam=%#Ix lparam=%#Ix", msg, wparam, lparam );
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

    trace( "ImeInquire flags=%#lx hkl=%p pid=%lu", flags, GetKeyboardLayout( 0 ), GetCurrentProcessId() );
    return TRUE;
}

BOOL WINAPI ImeDestroy( UINT reserved )
{
    trace( "ImeDestroy" );
    UnregisterClassW( UI_CLASS, g_inst );
    return TRUE;
}

BOOL WINAPI ImeSelect( HIMC himc, BOOL select )
{
    XIM_INPUTCONTEXT *ctx;

    if ((ctx = ImmLockIMC( himc )))
    {
        char class_name[64] = "";

        if (ctx->hWnd) GetClassNameA( ctx->hWnd, class_name, sizeof(class_name) );
        trace( "ImeSelect himc=%p select=%d hwnd=%p class=%s open=%d", himc, select, ctx->hWnd, class_name,
              ctx->fOpen );
        if (select) ctx->fdwConversion = IME_CMODE_NATIVE | IME_CMODE_FULLSHAPE | IME_CMODE_ROMAN;
        ImmUnlockIMC( himc );
    }
    else trace( "ImeSelect himc=%p select=%d (no context)", himc, select );
    return TRUE;
}

BOOL WINAPI ImeSetActiveContext( HIMC himc, BOOL active )
{
    XIM_INPUTCONTEXT *ctx;

    if ((ctx = ImmLockIMC( himc )))
    {
        trace( "ImeSetActiveContext himc=%p active=%d hwnd=%p open=%d", himc, active, ctx->hWnd, ctx->fOpen );
        ImmUnlockIMC( himc );
    }
    else trace( "ImeSetActiveContext himc=%p active=%d (no context)", himc, active );
    return TRUE;
}

BOOL WINAPI NotifyIME( HIMC himc, DWORD action, DWORD index, DWORD value )
{
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;

    trace( "NotifyIME himc=%p action=%#lx index=%#lx value=%#lx", himc, action, index, value );
    if (!(ctx = ImmLockIMC( himc ))) return FALSE;

    switch (action)
    {
    case NI_CONTEXTUPDATED:
        if (value == IMC_SETOPENSTATUS)
        {
            trace( "  open status -> %d", ctx->fOpen );
            if (!ctx->fOpen) engine_finish( ctx, &q, FALSE );
        }
        else if (value == IMC_SETCOMPOSITIONWINDOW)
            trace( "  composition window style=%#lx pos=%ld,%ld", ctx->cfCompForm.dwStyle,
                  ctx->cfCompForm.ptCurrentPos.x, ctx->cfCompForm.ptCurrentPos.y );
        else if (value == IMC_SETCANDIDATEPOS)
            trace( "  candidate pos style=%#lx pos=%ld,%ld", ctx->cfCandForm[0].dwStyle,
                  ctx->cfCandForm[0].ptCurrentPos.x, ctx->cfCandForm[0].ptCurrentPos.y );
        break;
    case NI_COMPOSITIONSTR:
        if (index == CPS_COMPLETE) engine_finish( ctx, &q, TRUE );
        else if (index == CPS_CANCEL) engine_finish( ctx, &q, FALSE );
        break;
    }

    generate_messages( himc, ctx, &q );
    ImmUnlockIMC( himc );
    return TRUE;
}

BOOL WINAPI ImeProcessKey( HIMC himc, UINT vkey, LPARAM lparam, const BYTE *state )
{
    UINT scan = (lparam >> 16) & 0x1ff;
    BOOL up = (lparam >> 31) & 1, ret = FALSE;
    XIM_INPUTCONTEXT *ctx;
    char name[16];

    vkey = LOWORD(vkey);
    if (!(ctx = ImmLockIMC( himc ))) return FALSE;

    if (up) ret = FALSE;
    else if (is_toggle_key( vkey, state ))
    {
        /* notifies the application through WM_IME_NOTIFY / IMN_SETOPENSTATUS */
        ImmSetOpenStatus( himc, !ctx->fOpen );
        ret = TRUE;
    }
    else if (!ctx->fOpen) ret = FALSE;
    else if (eng.raw_len) ret = TRUE;
    else if ((state[VK_CONTROL] & 0x80) || (state[VK_MENU] & 0x80)) ret = FALSE;
    else ret = vkey >= 'A' && vkey <= 'Z';

    trace( "ImeProcessKey himc=%p key=%s scan=%#x %s open=%d composing=%d conv=%#lx comp=%#lx@%ld,%ld "
          "cand=%#lx@%ld,%ld focus=%p -> %d", himc, key_name( vkey, name, sizeof(name) ), scan,
          up ? "up" : "down", ctx->fOpen, eng.raw_len != 0, ctx->fdwConversion, ctx->cfCompForm.dwStyle,
          ctx->cfCompForm.ptCurrentPos.x, ctx->cfCompForm.ptCurrentPos.y, ctx->cfCandForm[0].dwStyle,
          ctx->cfCandForm[0].ptCurrentPos.x, ctx->cfCandForm[0].ptCurrentPos.y, GetFocus(), ret );

    ImmUnlockIMC( himc );
    return ret;
}

UINT WINAPI ImeToAsciiEx( UINT vkey, UINT scan, const BYTE *state, XIM_TRANSMSGLIST *out, UINT flags, HIMC himc )
{
    struct msg_queue q = {0};
    XIM_INPUTCONTEXT *ctx;
    UINT i;

    vkey = LOWORD(vkey);
    if (scan & 0x8000) return 0; /* key up */
    if (!(ctx = ImmLockIMC( himc ))) return 0;

    if (ctx->fOpen && !is_toggle_key( vkey, state )) engine_key( ctx, &q, vkey );
    ImmUnlockIMC( himc );

    if (q.count > out->uMsgCount) q.count = out->uMsgCount;
    for (i = 0; i < q.count; i++) out->TransMsg[i] = q.msgs[i];

    trace( "ImeToAsciiEx himc=%p -> %u messages", himc, q.count );
    return q.count;
}

BOOL WINAPI ImeSetCompositionString( HIMC himc, DWORD index, const void *comp, DWORD comp_len,
                                     const void *read, DWORD read_len )
{
    trace( "ImeSetCompositionString himc=%p index=%#lx", himc, index );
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
        DisableThreadLibraryCalls( inst );
    }
    return TRUE;
}
