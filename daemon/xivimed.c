/* xivimed: the native half of xivime.
 *
 * Accepts connections from xivime.ime (the IMM32 IME running inside Wine) on
 * a loopback TCP port and gives each one an fcitx5 input context. Keys go to
 * fcitx5 over D-Bus; what fcitx5 answers (composition, candidates, committed
 * text, whether an input method is active) goes back in the reply.
 *
 * It never logs text: no keys, no composition, no committed strings.
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <systemd/sd-bus.h>

#include "../common/proto.h"

#define FCITX_NAME "org.fcitx.Fcitx5"
#define IM_PATH "/org/freedesktop/portal/inputmethod"
#define IM_IFACE "org.fcitx.Fcitx.InputMethod1"
#define IC_IFACE "org.fcitx.Fcitx.InputContext1"
#define CTL_PATH "/controller"
#define CTL_IFACE "org.fcitx.Fcitx.Controller1"

/* fcitx5 capability flags. KeyEventOrderFix is deliberately not set: without
 * it fcitx5 emits every signal a key causes before it replies to the key, so
 * the reply marks the point where the state is complete. */
#define CAP_PREEDIT (1ull << 1)
#define CAP_FORMATTED_PREEDIT (1ull << 4)
#define CAP_CLIENT_SIDE_INPUT_PANEL (1ull << 39)

#define MAX_CLIENTS 8
/* How long one request from the IME may spend waiting for fcitx5, all calls
 * together. Shorter than the IME's longest wait (1500 ms), so that the IME
 * gets an answer rather than a timeout when fcitx5 is slow. */
#define REQUEST_BUDGET_MS 1200
/* After fcitx5 failed to answer in time it is left alone for this long, so a
 * hung fcitx5 costs one wait and not one per request. */
#define FCITX_BACKOFF_MS 3000
#define IC_RETRY_MS 1000
/* A connection has this long to send a valid XM_HELLO. */
#define HELLO_DEADLINE_MS 2000

struct client
{
    int fd;
    int authed;
    long long accepted_at;
    unsigned char in[XIVIME_MAX_FRAME + 4];
    size_t in_len;

    char ic[192]; /* fcitx5 input context object path; empty when there is none */
    sd_bus_slot *slot;
    long long ic_retry_at;
    int open; /* an input method other than the plain keyboard is active */

    /* what fcitx5 reported; commit is cleared once it has been delivered */
    char commit[4096];
    size_t commit_len;
    unsigned char preedit[8192]; /* u16 segments | (u32 format, str)* | i32 cursor */
    size_t preedit_len;
    unsigned char cands[16384]; /* i32 selected | u16 count | (str label, str text)* */
    size_t cands_len;
};

static sd_bus *bus;
static struct client *clients[MAX_CLIENTS];
static char token[XIVIME_TOKEN_LEN + 1];        /* the client proves itself with this */
static char daemon_token[XIVIME_TOKEN_LEN + 1]; /* and the daemon with this */
static char endpoint_path[512];
static int verbose, keep_annotations;
static int bus_lost;
static long long request_deadline; /* now_ms() value */
static long long fcitx_retry_at;
/* signal handlers fill these in place only once a whole update has parsed */
static unsigned char scratch[16384];
static volatile sig_atomic_t stopping;

static void logmsg( const char *fmt, ... )
{
    va_list args;
    va_start( args, fmt );
    fputs( "xivimed: ", stderr );
    vfprintf( stderr, fmt, args );
    fputc( '\n', stderr );
    va_end( args );
}

static long long now_ms( void )
{
    struct timespec ts;
    clock_gettime( CLOCK_MONOTONIC, &ts );
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void store16( unsigned char *p, uint16_t v )
{
    p[0] = (unsigned char)v;
    p[1] = (unsigned char)(v >> 8);
}

static void store32( unsigned char *p, uint32_t v )
{
    store16( p, (uint16_t)v );
    store16( p + 2, (uint16_t)(v >> 16) );
}

/* ---- per-client fcitx5 state --------------------------------------------- */

static void clear_preedit( struct client *c )
{
    struct xbuf b;
    xb_init( &b, c->preedit, sizeof(c->preedit) );
    xb_put16( &b, 0 );
    xb_put32( &b, 0 );
    c->preedit_len = b.pos;
}

static void clear_candidates( struct client *c )
{
    struct xbuf b;
    xb_init( &b, c->cands, sizeof(c->cands) );
    xb_put32( &b, (uint32_t)-1 );
    xb_put16( &b, 0 );
    c->cands_len = b.pos;
}

static void clear_state( struct client *c )
{
    c->commit_len = 0;
    clear_preedit( c );
    clear_candidates( c );
}

/* Mozc appends " [description]" to a candidate; the application only wants
 * the word. Returns the length to keep. */
static size_t candidate_text_len( const char *text, size_t len )
{
    size_t i;
    int depth = 0;

    while (len && text[len - 1] == ' ') len--;
    if (keep_annotations || !len || text[len - 1] != ']') return len;

    for (i = len; i-- > 0;)
    {
        if (text[i] == ']') depth++;
        else if (text[i] == '[' && !--depth) break;
    }
    if (depth || i < 2 || text[i - 1] != ' ') return len;
    len = i - 1;
    while (len && text[len - 1] == ' ') len--;
    return len;
}

static void on_commit( struct client *c, sd_bus_message *m )
{
    const char *text;
    size_t len;

    if (sd_bus_message_read( m, "s", &text ) < 0) return;
    len = strlen( text );
    if (len > sizeof(c->commit) - c->commit_len)
    {
        /* cut between characters, not inside one */
        len = sizeof(c->commit) - c->commit_len;
        while (len && ((unsigned char)text[len] & 0xc0) == 0x80) len--;
    }
    memcpy( c->commit + c->commit_len, text, len );
    c->commit_len += len;
}

static void on_preedit( struct client *c, sd_bus_message *m )
{
    struct xbuf b;
    uint16_t count = 0;
    const char *text;
    int32_t format, cursor = 0;

    xb_init( &b, scratch, sizeof(c->preedit) );
    xb_put16( &b, 0 );
    if (sd_bus_message_enter_container( m, 'a', "(si)" ) < 0) return;
    while (sd_bus_message_read( m, "(si)", &text, &format ) > 0)
    {
        if (!*text) continue;
        xb_put32( &b, (uint32_t)format );
        xb_put_str( &b, text, strlen( text ) );
        count++;
    }
    sd_bus_message_exit_container( m );
    sd_bus_message_read( m, "i", &cursor );
    xb_put32( &b, (uint32_t)cursor );

    if (b.bad) { clear_preedit( c ); return; }
    store16( scratch, count );
    memcpy( c->preedit, scratch, b.pos );
    c->preedit_len = b.pos;
}

static void on_client_side_ui( struct client *c, sd_bus_message *m )
{
    struct xbuf b;
    uint16_t count = 0;
    const char *label, *text;
    int32_t selected = -1;

    xb_init( &b, scratch, sizeof(c->cands) );
    xb_put32( &b, 0 );
    xb_put16( &b, 0 );
    /* preedit, cursor, upper and lower auxiliary text: not used */
    if (sd_bus_message_skip( m, "a(si)ia(si)a(si)" ) < 0) return;
    if (sd_bus_message_enter_container( m, 'a', "(ss)" ) < 0) return;
    while (sd_bus_message_read( m, "(ss)", &label, &text ) > 0)
    {
        xb_put_str( &b, label, strlen( label ) );
        xb_put_str( &b, text, candidate_text_len( text, strlen( text ) ) );
        count++;
    }
    sd_bus_message_exit_container( m );
    sd_bus_message_read( m, "i", &selected );

    if (b.bad) { clear_candidates( c ); return; }
    store32( scratch, (uint32_t)selected );
    store16( scratch + 4, count );
    memcpy( c->cands, scratch, b.pos );
    c->cands_len = b.pos;
}

static void set_open_from_im( struct client *c, const char *unique_name )
{
    c->open = *unique_name && strncmp( unique_name, "keyboard-", 9 ) != 0;
}

static int on_signal( sd_bus_message *m, void *userdata, sd_bus_error *error )
{
    struct client *c = userdata;
    const char *member = sd_bus_message_get_member( m );

    if (!member) return 0;
    if (!strcmp( member, "CommitString" )) on_commit( c, m );
    else if (!strcmp( member, "UpdateFormattedPreedit" )) on_preedit( c, m );
    else if (!strcmp( member, "UpdateClientSideUI" )) on_client_side_ui( c, m );
    else if (!strcmp( member, "CurrentIM" ))
    {
        const char *name, *unique, *lang;
        if (sd_bus_message_read( m, "sss", &name, &unique, &lang ) >= 0) set_open_from_im( c, unique );
    }
    return 0;
}

/* Dispatch everything that is already queued on the bus connection. */
static void drain_bus( void )
{
    int r;

    while ((r = sd_bus_process( bus, NULL )) > 0) {}
    if (r < 0) bus_lost = 1;
}

static void ic_forget( struct client *c )
{
    c->slot = sd_bus_slot_unref( c->slot );
    c->ic[0] = 0;
    c->open = 0;
    clear_state( c );
}

static void ic_destroy( struct client *c )
{
    sd_bus_message *m = NULL;

    if (c->ic[0] && sd_bus_message_new_method_call( bus, &m, FCITX_NAME, c->ic, IC_IFACE, "DestroyIC" ) >= 0)
    {
        sd_bus_message_set_expect_reply( m, 0 );
        sd_bus_send( bus, m, NULL );
        sd_bus_message_unref( m );
        sd_bus_flush( bus );
    }
    ic_forget( c );
}

/* One method call to fcitx5, bounded by what is left of the request's time
 * budget. Never starts fcitx5: a daemon without an input method stays idle. */
static int fcitx_callv( const char *path, const char *iface, const char *member, sd_bus_message **reply,
                        const char *types, va_list args )
{
    sd_bus_error error = SD_BUS_ERROR_NULL;
    sd_bus_message *m = NULL;
    long long now = now_ms(), left = request_deadline - now;
    int r;

    if (now < fcitx_retry_at) return -EAGAIN;
    if (left <= 0) return -ETIMEDOUT;

    r = sd_bus_message_new_method_call( bus, &m, FCITX_NAME, path, iface, member );
    if (r >= 0) r = sd_bus_message_set_auto_start( m, 0 );
    if (r >= 0 && types && *types) r = sd_bus_message_appendv( m, types, args );
    if (r >= 0) r = sd_bus_call( bus, m, (uint64_t)left * 1000, &error, reply );
    sd_bus_message_unref( m );
    if (r < 0)
    {
        logmsg( "%s failed: %s", member, error.message ? error.message : strerror( -r ) );
        if (r == -ETIMEDOUT) fcitx_retry_at = now_ms() + FCITX_BACKOFF_MS;
    }
    sd_bus_error_free( &error );
    return r;
}

static int fcitx_call( const char *path, const char *iface, const char *member, sd_bus_message **reply,
                       const char *types, ... )
{
    va_list args;
    int r;

    va_start( args, types );
    r = fcitx_callv( path, iface, member, reply, types, args );
    va_end( args );
    return r;
}

/* Call a method on the client's input context. On failure the context is
 * dropped, so the next request starts over with a new one. */
static int ic_call( struct client *c, sd_bus_message **reply, const char *member, const char *types, ... )
{
    va_list args;
    int r;

    if (!c->ic[0]) return -ENOTCONN;
    va_start( args, types );
    r = fcitx_callv( c->ic, IC_IFACE, member, reply, types, args );
    va_end( args );
    /* after a timeout fcitx5 may still act on the call: do not leave a
     * context behind that nobody listens to */
    if (r == -ETIMEDOUT) ic_destroy( c );
    else if (r < 0) ic_forget( c );
    return r;
}

static void read_current_im( struct client *c )
{
    sd_bus_message *reply = NULL;
    const char *unique;

    if (fcitx_call( CTL_PATH, CTL_IFACE, "CurrentInputMethod", &reply, NULL ) >= 0 &&
        sd_bus_message_read( reply, "s", &unique ) >= 0)
        set_open_from_im( c, unique );
    sd_bus_message_unref( reply );
}

/* fcitx5 numbers its input contexts from 1 in every run, so after a restart
 * an old object path can name somebody else's context. Nothing may be sent
 * to the old paths: drop them all as soon as the bus name changes hands. */
static int on_fcitx_owner_changed( sd_bus_message *m, void *userdata, sd_bus_error *error )
{
    int i;

    for (i = 0; i < MAX_CLIENTS; i++)
    {
        if (!clients[i]) continue;
        ic_forget( clients[i] );
        clients[i]->ic_retry_at = 0;
    }
    fcitx_retry_at = 0;
    if (verbose) logmsg( "fcitx5 started or stopped; input contexts dropped" );
    return 0;
}

static int ic_ensure( struct client *c )
{
    sd_bus_message *reply = NULL;
    uint64_t caps = CAP_PREEDIT | CAP_FORMATTED_PREEDIT | CAP_CLIENT_SIDE_INPUT_PANEL;
    const char *path = "";
    int r;

    if (c->ic[0]) return 1;
    if (now_ms() < c->ic_retry_at) return 0;
    c->ic_retry_at = now_ms() + IC_RETRY_MS;

    /* "wayland:" matters: for an "x11:" display fcitx5 refuses to hand the
     * candidate list to the client. */
    r = fcitx_call( IM_PATH, IM_IFACE, "CreateInputContext", &reply, "a(ss)", 2, "program", "xivime", "display",
                    "wayland:" );
    if (r >= 0) r = sd_bus_message_read( reply, "o", &path );
    if (r < 0 || !*path || strlen( path ) >= sizeof(c->ic))
    {
        sd_bus_message_unref( reply );
        return 0;
    }
    strcpy( c->ic, path );
    sd_bus_message_unref( reply );

    r = sd_bus_match_signal( bus, &c->slot, FCITX_NAME, c->ic, IC_IFACE, NULL, on_signal, c );
    if (r < 0)
    {
        logmsg( "cannot subscribe to fcitx5 signals: %s", strerror( -r ) );
        ic_destroy( c );
        return 0;
    }

    if (ic_call( c, NULL, "SetSupportedCapability", "t", caps ) < 0) return 0;
    if (ic_call( c, NULL, "SetCapability", "t", caps ) < 0) return 0;
    if (ic_call( c, NULL, "FocusIn", "" ) < 0) return 0;
    read_current_im( c );
    drain_bus();
    if (!c->ic[0]) return 0; /* fcitx5 went away in the meantime */
    if (verbose) logmsg( "input context ready (input method %s)", c->open ? "active" : "inactive" );
    return 1;
}

/* ---- requests from the IME ----------------------------------------------- */

static int send_all( int fd, const unsigned char *data, size_t len )
{
    while (len)
    {
        ssize_t n = send( fd, data, len, MSG_NOSIGNAL );
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return 0;
        data += n;
        len -= n;
    }
    return 1;
}

static int send_welcome( struct client *c, uint32_t seq )
{
    unsigned char out[XIVIME_FRAME_HEADER + XIVIME_TOKEN_LEN + 4];
    struct xbuf b;

    xb_init( &b, out, sizeof(out) );
    xb_put32( &b, sizeof(out) - 4 );
    xb_put8( &b, XM_WELCOME );
    xb_put32( &b, seq );
    xb_put( &b, daemon_token, XIVIME_TOKEN_LEN );
    xb_put32( &b, XIVIME_PROTO_VERSION );
    return !b.bad && send_all( c->fd, out, b.pos );
}

static int send_state( struct client *c, uint32_t seq, int handled )
{
    static unsigned char out[XIVIME_MAX_FRAME];
    struct xbuf b;

    xb_init( &b, out, sizeof(out) );
    xb_put32( &b, 0 );
    xb_put8( &b, XM_STATE );
    xb_put32( &b, seq );
    xb_put8( &b, handled ? 1 : 0 );
    xb_put8( &b, c->open ? 1 : 0 );
    xb_put_str( &b, c->commit, c->commit_len );
    xb_put( &b, c->preedit, c->preedit_len );
    xb_put( &b, c->cands, c->cands_len );
    if (b.bad) return 0;

    store32( out, (uint32_t)(b.pos - 4) );
    c->commit_len = 0;
    return send_all( c->fd, out, b.pos );
}

static int handle_key( struct client *c, struct xbuf *in )
{
    uint32_t keysym = xb_get32( in ), keycode = xb_get32( in ), mods = xb_get32( in );
    int release = xb_get8( in ), handled = 0;
    sd_bus_message *reply = NULL;

    if (in->bad) return -1;
    if (!ic_ensure( c )) return 0;
    /* fcitx5 takes focus for this context by itself when a key arrives */
    if (ic_call( c, &reply, "ProcessKeyEvent", "uuubu", keysym, keycode, mods, release, (uint32_t)0 ) >= 0)
        sd_bus_message_read( reply, "b", &handled );
    sd_bus_message_unref( reply );
    drain_bus();
    return handled;
}

static void set_open( struct client *c, int open )
{
    if (!ic_ensure( c ) || c->open == open) return;
    /* the controller acts on the most recently focused context */
    if (ic_call( c, NULL, "FocusIn", "" ) < 0) return;
    fcitx_call( CTL_PATH, CTL_IFACE, open ? "Activate" : "Deactivate", NULL, NULL );
    read_current_im( c );
    drain_bus();
}

/* Returns 0 when the connection has to be closed. */
static int handle_frame( struct client *c, uint8_t type, uint32_t seq, struct xbuf *in )
{
    int handled = 0;

    request_deadline = now_ms() + REQUEST_BUDGET_MS;
    drain_bus(); /* notice an fcitx5 restart before using an old context */

    if (!c->authed)
    {
        const unsigned char *sent = type == XM_HELLO ? xb_get( in, XIVIME_TOKEN_LEN ) : NULL;
        unsigned char diff = 0;
        uint32_t pid, version;
        int i;

        if (!sent) return 0;
        for (i = 0; i < XIVIME_TOKEN_LEN; i++) diff |= sent[i] ^ (unsigned char)token[i];
        if (diff) return 0;
        pid = xb_get32( in );
        version = xb_get32( in );
        /* the answer carries this side's version, so the IME can say what is wrong */
        if (!send_welcome( c, seq )) return 0;
        if (in->bad || version != XIVIME_PROTO_VERSION)
        {
            logmsg( "the IME in the Wine prefix is a different version (protocol %u, this daemon %u); "
                    "run: xivime install", in->bad ? 0 : version, XIVIME_PROTO_VERSION );
            return 0;
        }
        c->authed = 1;
        if (verbose) logmsg( "client connected (pid %u)", pid );
        ic_ensure( c ); /* so that the first key does not pay for it */
        return 1;
    }

    switch (type)
    {
    case XM_KEY:
        if ((handled = handle_key( c, in )) < 0) return 0;
        break;
    case XM_FOCUS:
    {
        int focused = xb_get8( in );
        if (in->bad) return 0;
        if (ic_ensure( c )) ic_call( c, NULL, focused ? "FocusIn" : "FocusOut", "" );
        drain_bus();
        break;
    }
    case XM_RESET:
        if (c->ic[0]) ic_call( c, NULL, "Reset", "" );
        drain_bus();
        /* whatever the reset flushed out is not wanted */
        clear_state( c );
        break;
    case XM_SELECT:
    {
        int32_t index = (int32_t)xb_get32( in );
        if (in->bad) return 0;
        if (c->ic[0]) ic_call( c, NULL, "SelectCandidate", "i", index );
        drain_bus();
        handled = 1;
        break;
    }
    case XM_SET_OPEN:
    {
        int open = xb_get8( in );
        if (in->bad) return 0;
        set_open( c, open );
        break;
    }
    default:
        return 0;
    }
    return send_state( c, seq, handled );
}

static void client_close( int slot )
{
    struct client *c = clients[slot];

    if (verbose) logmsg( "client disconnected" );
    ic_destroy( c );
    close( c->fd );
    free( c );
    clients[slot] = NULL;
}

static void client_accept( int listener )
{
    int fd = accept4( listener, NULL, NULL, SOCK_CLOEXEC ), one = 1, i;
    struct client *c;

    if (fd < 0) return;
    for (i = 0; i < MAX_CLIENTS && clients[i]; i++) {}
    if (i == MAX_CLIENTS)
    {
        /* full: the connection that has gone longest without a valid XM_HELLO makes room */
        int j;
        for (j = 0; j < MAX_CLIENTS; j++)
            if (!clients[j]->authed && (i == MAX_CLIENTS || clients[j]->accepted_at < clients[i]->accepted_at)) i = j;
        if (i < MAX_CLIENTS) client_close( i );
    }
    if (i == MAX_CLIENTS || !(c = calloc( 1, sizeof(*c) )))
    {
        close( fd );
        return;
    }
    setsockopt( fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one) );
    c->fd = fd;
    c->accepted_at = now_ms();
    clear_state( c );
    clients[i] = c;
}

static void client_read( int slot )
{
    struct client *c = clients[slot];
    ssize_t n = recv( c->fd, c->in + c->in_len, sizeof(c->in) - c->in_len, 0 );
    size_t pos = 0;

    if (n < 0 && errno == EINTR) return;
    if (n <= 0) { client_close( slot ); return; }
    c->in_len += n;

    while (c->in_len - pos >= 4)
    {
        struct xbuf in;
        uint32_t len, seq;
        uint8_t type;

        xb_init( &in, c->in + pos, c->in_len - pos );
        len = xb_get32( &in );
        if (len < XIVIME_FRAME_HEADER - 4 || len > XIVIME_MAX_FRAME) { client_close( slot ); return; }
        if (c->in_len - pos - 4 < len) break;
        in.size = 4 + len;
        type = xb_get8( &in );
        seq = xb_get32( &in );
        if (!handle_frame( c, type, seq, &in )) { client_close( slot ); return; }
        pos += 4 + len;
    }
    memmove( c->in, c->in + pos, c->in_len - pos );
    c->in_len -= pos;
}

/* ---- setup --------------------------------------------------------------- */

static int write_endpoint( int port )
{
    const char *runtime = getenv( "XDG_RUNTIME_DIR" );
    char dir[400], tmp[560];
    FILE *file;
    int fd;

    if (!runtime || !*runtime || strlen( runtime ) > 300)
    {
        logmsg( "XDG_RUNTIME_DIR is not set or too long" );
        return 0;
    }
    snprintf( dir, sizeof(dir), "%s/xivime", runtime );
    if (mkdir( dir, 0700 ) < 0 && errno != EEXIST)
    {
        logmsg( "cannot create %s: %s", dir, strerror( errno ) );
        return 0;
    }
    snprintf( endpoint_path, sizeof(endpoint_path), "%s/endpoint", dir );
    snprintf( tmp, sizeof(tmp), "%s.%d", endpoint_path, (int)getpid() );

    if ((fd = open( tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600 )) < 0 || !(file = fdopen( fd, "w" )))
    {
        logmsg( "cannot write %s: %s", tmp, strerror( errno ) );
        return 0;
    }
    fprintf( file, "%d %s %s\n", port, token, daemon_token );
    if (fclose( file ) || rename( tmp, endpoint_path ) < 0)
    {
        logmsg( "cannot write %s: %s", endpoint_path, strerror( errno ) );
        return 0;
    }
    return 1;
}

/* Another instance may have replaced the file since; only remove our own. */
static void remove_endpoint( void )
{
    char text[128] = "";
    FILE *file = fopen( endpoint_path, "r" );

    if (!file) return;
    if (!fgets( text, sizeof(text), file )) text[0] = 0;
    fclose( file );
    if (strstr( text, token )) unlink( endpoint_path );
}

static int make_token( char *out )
{
    unsigned char raw[XIVIME_TOKEN_LEN / 2];
    size_t i;

    if (getrandom( raw, sizeof(raw), 0 ) != (ssize_t)sizeof(raw)) return 0;
    for (i = 0; i < sizeof(raw); i++) sprintf( out + 2 * i, "%02x", raw[i] );
    return 1;
}

static int open_listener( int *port )
{
    struct sockaddr_in addr = {.sin_family = AF_INET, .sin_addr.s_addr = htonl( INADDR_LOOPBACK )};
    socklen_t len = sizeof(addr);
    int fd = socket( AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0 );

    if (fd < 0 || bind( fd, (struct sockaddr *)&addr, sizeof(addr) ) < 0 || listen( fd, 32 ) < 0 ||
        getsockname( fd, (struct sockaddr *)&addr, &len ) < 0)
    {
        logmsg( "cannot listen on 127.0.0.1: %s", strerror( errno ) );
        return -1;
    }
    *port = ntohs( addr.sin_port );
    return fd;
}

static void on_stop_signal( int sig ) { stopping = 1; }

int main( int argc, char **argv )
{
    struct sigaction sa = {.sa_handler = on_stop_signal};
    sigset_t stop_signals, wait_mask;
    int listener, port, i, r;

    for (i = 1; i < argc; i++)
    {
        if (!strcmp( argv[i], "--verbose" )) verbose = 1;
        else if (!strcmp( argv[i], "--annotations" )) keep_annotations = 1;
        else
        {
            fprintf( stderr, "usage: xivimed [--verbose] [--annotations]\n"
                             "  --verbose      log connections and fcitx5 errors in more detail\n"
                             "  --annotations  keep Mozc's \"[description]\" suffix on candidates\n" );
            return strcmp( argv[i], "--help" ) ? 2 : 0;
        }
    }

    signal( SIGPIPE, SIG_IGN );
    /* The stop signals are only let through while waiting in ppoll, so one
     * cannot slip in between the check of 'stopping' and the wait. */
    sigemptyset( &stop_signals );
    sigaddset( &stop_signals, SIGTERM );
    sigaddset( &stop_signals, SIGINT );
    sigprocmask( SIG_BLOCK, &stop_signals, &wait_mask );
    sigaction( SIGTERM, &sa, NULL );
    sigaction( SIGINT, &sa, NULL );

    if ((r = sd_bus_open_user( &bus )) < 0)
    {
        logmsg( "cannot connect to the session bus: %s", strerror( -r ) );
        return 1;
    }
    r = sd_bus_add_match( bus, NULL,
                          "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
                          "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg0='" FCITX_NAME "'",
                          on_fcitx_owner_changed, NULL );
    if (r < 0)
    {
        logmsg( "cannot watch for fcitx5 restarts: %s", strerror( -r ) );
        return 1;
    }
    if (!make_token( token ) || !make_token( daemon_token ) || (listener = open_listener( &port )) < 0 ||
        !write_endpoint( port ))
        return 1;
    logmsg( "listening on 127.0.0.1:%d", port );

    while (!stopping)
    {
        struct pollfd fds[2 + MAX_CLIENTS];
        int slots[MAX_CLIENTS], count = 2, bus_fd;
        long long now, wait = -1;
        struct timespec ts;
        uint64_t until;

        drain_bus();
        if (bus_lost || (bus_fd = sd_bus_get_fd( bus )) < 0)
        {
            logmsg( "lost the session bus" );
            break;
        }

        now = now_ms();
        fds[0] = (struct pollfd){.fd = listener, .events = POLLIN};
        fds[1] = (struct pollfd){.fd = bus_fd, .events = (short)sd_bus_get_events( bus )};
        for (i = 0; i < MAX_CLIENTS; i++)
        {
            if (!clients[i]) continue;
            if (!clients[i]->authed)
            {
                long long left = clients[i]->accepted_at + HELLO_DEADLINE_MS - now;
                if (left <= 0) { client_close( i ); continue; }
                if (wait < 0 || left < wait) wait = left;
            }
            slots[count - 2] = i;
            fds[count++] = (struct pollfd){.fd = clients[i]->fd, .events = POLLIN};
        }
        if (sd_bus_get_timeout( bus, &until ) >= 0 && until != UINT64_MAX)
        {
            long long left = (long long)(until / 1000) - now;
            if (left < 0) left = 0;
            if (wait < 0 || left < wait) wait = left;
        }
        if (wait > 60000) wait = 60000;
        ts.tv_sec = wait / 1000;
        ts.tv_nsec = (wait % 1000) * 1000000;

        if (ppoll( fds, count, wait < 0 ? NULL : &ts, &wait_mask ) < 0)
        {
            if (errno == EINTR) continue;
            logmsg( "poll: %s", strerror( errno ) );
            break;
        }
        if (fds[1].revents & (POLLHUP | POLLERR))
        {
            logmsg( "lost the session bus" );
            break;
        }
        for (i = 2; i < count; i++)
            if (fds[i].revents) client_read( slots[i - 2] );
        if (fds[0].revents & POLLIN) client_accept( listener );
    }

    for (i = 0; i < MAX_CLIENTS; i++)
        if (clients[i]) client_close( i );
    remove_endpoint();
    sd_bus_flush_close_unref( bus );
    return stopping ? 0 : 1;
}
