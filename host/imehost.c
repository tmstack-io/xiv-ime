/* imehost: a stand-in for the game. A window that, like a game, draws IME
 * state itself: it reads the composition string and candidate list through
 * IMM32 and reports what it received. With "auto" it types a scripted key
 * sequence through SendInput, so the whole key -> IME -> application path can
 * be checked without a person at the keyboard. The script expects fcitx5 with
 * Mozc behind the IME (scripts/selftest.sh sets that up).
 *
 * usage: imehost.exe <log file> [auto | auto-daemon-loss]
 */
#include <stdarg.h>
#include <stdio.h>
#define COBJMACROS
#include <windows.h>
#include <objbase.h>
#include <imm.h>

static HANDLE g_out = INVALID_HANDLE_VALUE;

static void out( const WCHAR *fmt, ... )
{
    WCHAR wbuf[1024];
    char buf[3072];
    va_list args;
    DWORD written;
    int n;

    va_start( args, fmt );
    n = _vsnwprintf( wbuf, ARRAYSIZE(wbuf) - 2, fmt, args );
    va_end( args );
    if (n < 0) n = ARRAYSIZE(wbuf) - 2;
    wbuf[n++] = '\n';
    n = WideCharToMultiByte( CP_UTF8, 0, wbuf, n, buf, sizeof(buf), NULL, NULL );
    WriteFile( g_out, buf, n, &written, NULL );
}

static void report_string( HWND hwnd, DWORD index, const WCHAR *label )
{
    WCHAR text[256];
    HIMC himc = ImmGetContext( hwnd );
    LONG size = ImmGetCompositionStringW( himc, index, text, sizeof(text) - sizeof(WCHAR) );

    if (size >= 0)
    {
        text[size / sizeof(WCHAR)] = 0;
        out( L"    %s = \"%s\"", label, text );
    }
    ImmReleaseContext( hwnd, himc );
}

static void report_candidates( HWND hwnd )
{
    BYTE buffer[4096];
    CANDIDATELIST *list = (CANDIDATELIST *)buffer;
    HIMC himc = ImmGetContext( hwnd );
    DWORD i, size = ImmGetCandidateListW( himc, 0, list, sizeof(buffer) );

    if (!size) out( L"    candidates: none" );
    else
    {
        out( L"    candidates: count=%lu selection=%lu page=%lu+%lu", list->dwCount, list->dwSelection,
             list->dwPageStart, list->dwPageSize );
        for (i = 0; i < list->dwCount; i++)
            out( L"      %c %s", i == list->dwSelection ? '>' : ' ', (WCHAR *)(buffer + list->dwOffset[i]) );
    }
    ImmReleaseContext( hwnd, himc );
}

static LRESULT CALLBACK wnd_proc( HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam )
{
    switch (msg)
    {
    case WM_IME_SETCONTEXT:
        /* like a game: no system composition / candidate windows */
        lparam &= ~(ISC_SHOWUICOMPOSITIONWINDOW | ISC_SHOWUIALLCANDIDATEWINDOW);
        return DefWindowProcW( hwnd, msg, wparam, lparam );
    case WM_IME_STARTCOMPOSITION:
        out( L"WM_IME_STARTCOMPOSITION" );
        return 0;
    case WM_IME_COMPOSITION:
        out( L"WM_IME_COMPOSITION flags=%#Ix", lparam );
        if (lparam & GCS_COMPSTR) report_string( hwnd, GCS_COMPSTR, L"composition" );
        if (lparam & GCS_RESULTSTR) report_string( hwnd, GCS_RESULTSTR, L"RESULT" );
        return 0;
    case WM_IME_ENDCOMPOSITION:
        out( L"WM_IME_ENDCOMPOSITION" );
        return 0;
    case WM_IME_NOTIFY:
        switch (wparam)
        {
        case IMN_SETOPENSTATUS:
        {
            HIMC himc = ImmGetContext( hwnd );
            out( L"IMN_SETOPENSTATUS open=%d", ImmGetOpenStatus( himc ) );
            ImmReleaseContext( hwnd, himc );
            return 0;
        }
        case IMN_OPENCANDIDATE:
            out( L"IMN_OPENCANDIDATE" );
            report_candidates( hwnd );
            return 0;
        case IMN_CHANGECANDIDATE:
            out( L"IMN_CHANGECANDIDATE" );
            report_candidates( hwnd );
            return 0;
        case IMN_CLOSECANDIDATE:
            out( L"IMN_CLOSECANDIDATE" );
            return 0;
        }
        break;
    case WM_KEYDOWN:
        /* like the game: a key the IME claimed is still a key press */
        if (wparam == VK_PROCESSKEY) out( L"WM_KEYDOWN claimed by the IME, real key %#x", ImmGetVirtualKey( hwnd ) );
        else out( L"WM_KEYDOWN vk=%#Ix", wparam );
        break;
    case WM_CHAR:
        out( L"WM_CHAR '%c'", (WCHAR)wparam );
        return 0;
    case WM_DESTROY:
        PostQuitMessage( 0 );
        return 0;
    }
    return DefWindowProcW( hwnd, msg, wparam, lparam );
}

/* What the scripted run does. Besides typing, it can stop translating key
 * messages (a game does that whenever no text field has focus) and it can
 * tell the IME to drop the composition (the game does that when its chat box
 * closes). */
enum step_kind { KEY, TRANSLATE_OFF, TRANSLATE_ON, CANCEL, STOP_DAEMON };

struct step
{
    enum step_kind kind;
    WORD vkey, scan;
    const WCHAR *what;
};

static const struct step script[] =
{
    {KEY, 'A', 0x1e, L"closed: letter"},
    {KEY, 0xF3, 0x29, L"Hankaku/Zenkaku: open"},
    {KEY, 'N', 0x31, L"n"},
    {KEY, 'I', 0x17, L"i"},
    {KEY, 'H', 0x23, L"h"},
    {KEY, 'O', 0x18, L"o"},
    {KEY, 'N', 0x31, L"n"},
    {KEY, 'G', 0x22, L"g"},
    {KEY, 'O', 0x18, L"nihongo typed"},
    {KEY, VK_SPACE, 0x39, L"Space: convert"},
    {KEY, VK_SPACE, 0x39, L"Space: candidate list"},
    {KEY, VK_RETURN, 0x1c, L"Enter: commit"},
    {KEY, VK_RETURN, 0x1c, L"Enter with nothing composed"},
    {TRANSLATE_OFF, 0, 0, L"leave the text field"},
    {KEY, 'W', 0x11, L"open, outside the text field: letter"},
    {TRANSLATE_ON, 0, 0, L"enter the text field"},
    {KEY, 'K', 0x25, L"k"},
    {KEY, 'A', 0x1e, L"ka typed"},
    {CANCEL, 0, 0, L"application cancels the composition"},
    {KEY, 'N', 0x31, L"letter after the cancel"},
    {TRANSLATE_OFF, 0, 0, L"leave the text field while composing"},
    {KEY, 'W', 0x11, L"composing, outside the text field: letter"},
    {KEY, VK_NONCONVERT, 0x7b, L"Muhenkan outside the text field: close"},
    {TRANSLATE_ON, 0, 0, L"enter the text field again"},
    {KEY, 'B', 0x30, L"closed again: letter"},
    {KEY, VK_CONVERT, 0x79, L"Henkan: open"},
    {KEY, 0xF3, 0x29, L"Hankaku/Zenkaku: close"},
};

/* "auto-daemon-loss": the daemon dies in the middle of a composition. */
static const struct step loss_script[] =
{
    {KEY, 0xF3, 0x29, L"Hankaku/Zenkaku: open"},
    {KEY, 'K', 0x25, L"k"},
    {KEY, 'A', 0x1e, L"ka typed"},
    {STOP_DAEMON, 0, 0, L"the daemon dies"},
    {KEY, VK_RETURN, 0x1c, L"Enter while the daemon is gone"},
    {KEY, 'B', 0x30, L"letter after the loss"},
    {KEY, 0xF3, 0x29, L"Hankaku/Zenkaku after the loss"},
    {KEY, 'C', 0x2e, L"letter after the failed open"},
};

/* The test harness kills the daemon when this file appears and then removes it. */
#define STOP_MARKER L"C:\\xivime-stop-daemon"

static BOOL g_translate = TRUE;

static void send_key( WORD vkey, WORD scan )
{
    INPUT input[2] = {0};

    input[0].type = input[1].type = INPUT_KEYBOARD;
    input[0].ki.wVk = input[1].ki.wVk = vkey;
    input[0].ki.wScan = input[1].ki.wScan = scan;
    input[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput( 2, input, sizeof(INPUT) );
}

/* The game sets up TSF the same way; it only reads IMM32 candidate lists when
 * this fails. */
static HRESULT tsf_thread_mgr_available(void)
{
    static const GUID clsid_thread_mgr = {0x529a9e6b,0x6587,0x4f23,{0xab,0x9e,0x9c,0x7d,0x68,0x3e,0x3c,0x50}};
    static const GUID iid_thread_mgr_ex = {0x3e90ade3,0x7594,0x4cb0,{0xbb,0x58,0x69,0x62,0x8f,0x5f,0x45,0x8c}};
    IUnknown *mgr = NULL;
    HRESULT hr;

    CoInitializeEx( NULL, COINIT_APARTMENTTHREADED );
    hr = CoCreateInstance( &clsid_thread_mgr, NULL, CLSCTX_INPROC_SERVER, &iid_thread_mgr_ex, (void **)&mgr );
    if (mgr) IUnknown_Release( mgr );
    return hr;
}

int wmain( int argc, WCHAR **argv )
{
    WNDCLASSW wc = {0};
    WCHAR ime_file[MAX_PATH] = L"(none)";
    BOOL loss = argc > 2 && !lstrcmpiW( argv[2], L"auto-daemon-loss" );
    BOOL automatic = loss || (argc > 2 && !lstrcmpiW( argv[2], L"auto" ));
    const struct step *steps = loss ? loss_script : script;
    UINT step_count = loss ? ARRAYSIZE(loss_script) : ARRAYSIZE(script);
    UINT step = 0, waited = 0;
    HWND hwnd;
    HKL hkl;
    MSG msg;

    if (argc < 2) return 2;
    g_out = CreateFileW( argv[1], GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL );
    if (g_out == INVALID_HANDLE_VALUE) return 3;

    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = GetModuleHandleW( NULL );
    wc.lpszClassName = L"ImeHost";
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    RegisterClassW( &wc );
    hwnd = CreateWindowW( L"ImeHost", L"imehost", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 100, 100, 480, 200, NULL, NULL,
                          wc.hInstance, NULL );
    SetForegroundWindow( hwnd );
    SetFocus( hwnd );

    hkl = GetKeyboardLayout( 0 );
    ImmGetIMEFileNameW( hkl, ime_file, MAX_PATH );
    out( L"hkl=%p ime_file=%s is_ime=%d focus_ok=%d", hkl, ime_file, ImmIsIME( hkl ), GetFocus() == hwnd );

    out( L"tsf=%s", SUCCEEDED( tsf_thread_mgr_available() ) ? L"available" : L"unavailable" );

    if (automatic) SetTimer( hwnd, 1, 150, NULL );

    while (GetMessageW( &msg, NULL, 0, 0 ) > 0)
    {
        if (msg.message == WM_TIMER && msg.hwnd == hwnd)
        {
            /* typed keys go to the foreground window; wait until that is us */
            if (GetForegroundWindow() != hwnd && waited++ < 40)
            {
                SetForegroundWindow( hwnd );
                continue;
            }
            if (GetFileAttributesW( STOP_MARKER ) != INVALID_FILE_ATTRIBUTES) continue; /* not dead yet */
            if (step == step_count)
            {
                DestroyWindow( hwnd );
                continue;
            }
            out( L"--- %s", steps[step].what );
            switch (steps[step].kind)
            {
            case KEY: send_key( steps[step].vkey, steps[step].scan ); break;
            case STOP_DAEMON:
                CloseHandle( CreateFileW( STOP_MARKER, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL ) );
                break;
            case TRANSLATE_OFF: g_translate = FALSE; break;
            case TRANSLATE_ON: g_translate = TRUE; break;
            case CANCEL:
            {
                HIMC himc = ImmGetContext( hwnd );
                ImmNotifyIME( himc, NI_CLOSECANDIDATE, 0, 0 );
                ImmNotifyIME( himc, NI_COMPOSITIONSTR, CPS_CANCEL, 0 );
                ImmReleaseContext( hwnd, himc );
                break;
            }
            }
            step++;
            continue;
        }
        if (g_translate) TranslateMessage( &msg );
        DispatchMessageW( &msg );
    }

    CloseHandle( g_out );
    return 0;
}
