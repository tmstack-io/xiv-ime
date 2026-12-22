/* The connection from xivime.ime to xivimed: one loopback TCP socket, strict
 * request / reply. See common/proto.h. */
#include <winsock2.h>
#include <stdio.h>

#include "xivime.h"

#define RETRY_DELAY_MS 3000
#define CONNECT_TIMEOUT_MS 250 /* TCP connect on loopback: immediate unless the daemon is stuck */
#define HELLO_TIMEOUT_MS 1500  /* the daemon sets up its fcitx5 input context before answering */

static SOCKET sock = INVALID_SOCKET;
static BOOL wsa_started;
static BOOL backing_off;
static DWORD backoff_start;
static DWORD next_seq;
static unsigned char frame[XIVIME_MAX_FRAME + 4];

BOOL link_is_up( void ) { return sock != INVALID_SOCKET; }

void link_close( void )
{
    if (sock != INVALID_SOCKET) closesocket( sock );
    sock = INVALID_SOCKET;
}

void link_fail( const char *why )
{
    trace( "link: %s; leaving the daemon alone for %d ms", why, RETRY_DELAY_MS );
    link_close();
    backing_off = TRUE;
    backoff_start = GetTickCount();
}

/* Wine exposes the Unix file system as \\?\unix\... and, by default, as Z:. */
static HANDLE open_unix_file( const WCHAR *unix_path )
{
    static const WCHAR *const prefixes[] = {L"\\\\?\\unix", L"Z:"};
    WCHAR path[MAX_PATH + 16];
    HANDLE file;
    UINT i, j, len;

    for (i = 0; i < ARRAYSIZE(prefixes); i++)
    {
        len = lstrlenW( prefixes[i] );
        lstrcpyW( path, prefixes[i] );
        for (j = 0; unix_path[j] && len < ARRAYSIZE(path) - 1; j++) path[len++] = unix_path[j] == '/' ? '\\' : unix_path[j];
        path[len] = 0;
        file = CreateFileW( path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                            OPEN_EXISTING, 0, NULL );
        if (file != INVALID_HANDLE_VALUE) return file;
    }
    return INVALID_HANDLE_VALUE;
}

/* The daemon publishes "<port> <client token> <daemon token>" in
 * $XDG_RUNTIME_DIR/xivime/endpoint. XIVIME_ENDPOINT overrides the location
 * (a Unix path). */
static BOOL read_endpoint( int *port, char token[XIVIME_TOKEN_LEN + 1], char daemon_token[XIVIME_TOKEN_LEN + 1] )
{
    WCHAR path[MAX_PATH];
    char text[128];
    HANDLE file;
    DWORD len, size = 0;

    len = GetEnvironmentVariableW( L"XIVIME_ENDPOINT", path, MAX_PATH );
    if (!len || len >= MAX_PATH)
    {
        len = GetEnvironmentVariableW( L"XDG_RUNTIME_DIR", path, MAX_PATH - 32 );
        if (!len || len >= MAX_PATH - 32) return FALSE;
        lstrcatW( path, L"/xivime/endpoint" );
    }

    file = path[0] == '/' ? open_unix_file( path )
                          : CreateFileW( path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL );
    if (file == INVALID_HANDLE_VALUE) return FALSE;
    if (!ReadFile( file, text, sizeof(text) - 1, &size, NULL )) size = 0;
    CloseHandle( file );
    text[size] = 0;

    return sscanf( text, "%d %32s %32s", port, token, daemon_token ) == 3 && strlen( token ) == XIVIME_TOKEN_LEN &&
           strlen( daemon_token ) == XIVIME_TOKEN_LEN && *port > 0 && *port < 65536;
}

/* The socket is non-blocking. Requests are a few bytes, so a send that would
 * block means the daemon has stopped reading: that is a failure, not a wait. */
static BOOL send_all( const unsigned char *data, int len )
{
    while (len > 0)
    {
        int n = send( sock, (const char *)data, len, 0 );
        if (n <= 0) return FALSE;
        data += n;
        len -= n;
    }
    return TRUE;
}

/* Read exactly 'len' bytes, giving up at 'deadline' (a GetTickCount value). */
static BOOL recv_all( unsigned char *data, int len, DWORD deadline )
{
    while (len > 0)
    {
        LONG left = (LONG)(deadline - GetTickCount());
        struct timeval tv;
        fd_set readable;
        int n;

        if (left <= 0) return FALSE;
        tv.tv_sec = left / 1000;
        tv.tv_usec = (left % 1000) * 1000;
        FD_ZERO( &readable );
        FD_SET( sock, &readable );
        if (select( 0, &readable, NULL, NULL, &tv ) <= 0) return FALSE;
        if ((n = recv( sock, (char *)data, len, 0 )) <= 0) return FALSE;
        data += n;
        len -= n;
    }
    return TRUE;
}

/* Connect without ever blocking longer than CONNECT_TIMEOUT_MS. */
static BOOL connect_socket( int port )
{
    struct sockaddr_in addr = {0};
    struct timeval tv = {0, CONNECT_TIMEOUT_MS * 1000};
    fd_set writable, failed;
    u_long nonblocking = 1;
    int one = 1, error = 0, len = sizeof(error);

    addr.sin_family = AF_INET;
    addr.sin_port = htons( (u_short)port );
    addr.sin_addr.s_addr = htonl( INADDR_LOOPBACK );
    if ((sock = socket( AF_INET, SOCK_STREAM, IPPROTO_TCP )) == INVALID_SOCKET) return FALSE;
    if (ioctlsocket( sock, FIONBIO, &nonblocking )) return FALSE;
    setsockopt( sock, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof(one) );

    if (!connect( sock, (struct sockaddr *)&addr, sizeof(addr) )) return TRUE;
    if (WSAGetLastError() != WSAEWOULDBLOCK) return FALSE;
    FD_ZERO( &writable );
    FD_SET( sock, &writable );
    FD_ZERO( &failed );
    FD_SET( sock, &failed );
    if (select( 0, NULL, &writable, &failed, &tv ) <= 0 || !FD_ISSET( sock, &writable )) return FALSE;
    return !getsockopt( sock, SOL_SOCKET, SO_ERROR, (char *)&error, &len ) && !error;
}

static BOOL exchange( BYTE type, BYTE expect, const void *payload, DWORD payload_len, DWORD timeout_ms,
                      struct xbuf *reply )
{
    DWORD seq = ++next_seq, deadline = GetTickCount() + timeout_ms;
    struct xbuf out, in;
    DWORD len;

    xb_init( &out, frame, sizeof(frame) );
    xb_put32( &out, XIVIME_FRAME_HEADER - 4 + payload_len );
    xb_put8( &out, type );
    xb_put32( &out, seq );
    xb_put( &out, payload, payload_len );
    if (out.bad || !send_all( frame, (int)out.pos )) return FALSE;

    if (!recv_all( frame, 4, deadline )) return FALSE;
    xb_init( &in, frame, 4 );
    len = xb_get32( &in );
    if (len < XIVIME_FRAME_HEADER - 4 || len > XIVIME_MAX_FRAME) return FALSE;
    if (!recv_all( frame + 4, (int)len, deadline )) return FALSE;

    xb_init( &in, frame + 4, len );
    if (xb_get8( &in ) != expect || xb_get32( &in ) != seq) return FALSE;
    xb_init( reply, frame + XIVIME_FRAME_HEADER, len - (XIVIME_FRAME_HEADER - 4) );
    return TRUE;
}

static BOOL link_connect( void )
{
    unsigned char hello[XIVIME_TOKEN_LEN + 8], diff = 0;
    char token[XIVIME_TOKEN_LEN + 1], daemon_token[XIVIME_TOKEN_LEN + 1];
    const unsigned char *proof;
    struct xbuf out, reply;
    int port, i;

    if (backing_off && GetTickCount() - backoff_start < RETRY_DELAY_MS) return FALSE;
    backing_off = FALSE;

    if (!read_endpoint( &port, token, daemon_token ))
    {
        link_fail( "no endpoint file (is xivimed running?)" );
        return FALSE;
    }
    if (!wsa_started)
    {
        WSADATA data;
        if (WSAStartup( MAKEWORD( 2, 2 ), &data ))
        {
            link_fail( "WSAStartup failed" );
            return FALSE;
        }
        wsa_started = TRUE;
    }

    if (!connect_socket( port ))
    {
        link_fail( "cannot connect to xivimed" );
        return FALSE;
    }

    xb_init( &out, hello, sizeof(hello) );
    xb_put( &out, token, XIVIME_TOKEN_LEN );
    xb_put32( &out, GetCurrentProcessId() );
    xb_put32( &out, XIVIME_PROTO_VERSION );
    if (!exchange( XM_HELLO, XM_WELCOME, hello, (DWORD)out.pos, HELLO_TIMEOUT_MS, &reply ))
    {
        link_fail( "xivimed did not accept the connection" );
        return FALSE;
    }
    /* Whoever answers must know the other half of the endpoint file. A stale
     * file can name a port that some other program has since taken. */
    if (!(proof = xb_get( &reply, XIVIME_TOKEN_LEN ))) diff = 1;
    else for (i = 0; i < XIVIME_TOKEN_LEN; i++) diff |= proof[i] ^ (unsigned char)daemon_token[i];
    if (diff)
    {
        link_fail( "the program on xivimed's port is not xivimed" );
        return FALSE;
    }
    if (xb_get32( &reply ) != XIVIME_PROTO_VERSION || reply.bad)
    {
        link_fail( "xivimed is a different version than this IME (run: xivime install)" );
        return FALSE;
    }
    trace( "link: connected to xivimed on port %d", port );
    return TRUE;
}

BOOL link_request( BYTE type, const void *payload, DWORD payload_len, DWORD timeout_ms, struct xbuf *reply )
{
    if (sock == INVALID_SOCKET && !link_connect()) return FALSE;
    if (exchange( type, XM_STATE, payload, payload_len, timeout_ms, reply )) return TRUE;
    link_fail( "no answer from xivimed" );
    return FALSE;
}
