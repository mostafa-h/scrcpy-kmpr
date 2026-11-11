#include "fps_pipe_server.h"

#include "util/log.h"

/* =========================================================================
 * Windows implementation
 * ========================================================================= */
#ifdef _WIN32

#include <SDL3/SDL.h>
#include <stdio.h>    /* snprintf */
#include <string.h>   /* strcmp, memset */

#include "input_manager.h"

/*
 * Pull in the Win32 API.  We include windows.h as narrowly as possible to
 * avoid polluting the global namespace.
 */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

/* -----------------------------------------------------------------------
 * Constants
 * --------------------------------------------------------------------- */

/*
 * Pipe buffer sizes.  4 KB in / 4 KB out is plenty for a line-based
 * command protocol.
 */
#define PIPE_BUF_SIZE   4096

/*
 * How long ConnectNamedPipe waits before checking the stop event (ms).
 * Kept short so Stop() returns quickly.
 */
#define CONNECT_TIMEOUT_MS  200

/* =========================================================================
 * Protocol layer
 *
 * Text protocol: UTF-8 lines terminated by '\n'.
 * The client sends one command per line; the server replies on the same
 * connection.  \r\n line endings are also accepted (\r is stripped).
 *
 * Reply format:
 *   success      → the result string followed by '\n'
 *   error        → "ERROR <reason>\n"
 *   unknown cmd  → "ERROR unknown command\n"
 *
 * Adding a command
 * ----------------
 *   1. Write a static handler: bool cmd_foo(HANDLE pipe, const char *args)
 *      - args points to everything after the command name (trimmed), or ""
 *      - return true to keep the connection, false to disconnect
 *   2. Add one row to SC_COMMAND_TABLE[]:
 *        { "foo", cmd_foo },
 *   Nothing else changes.
 * ========================================================================= */

/* -----------------------------------------------------------------------
 * Reply helper
 * --------------------------------------------------------------------- */

/*
 * Write a reply line to the pipe.  Appends '\n' automatically.
 * Returns false on write error (caller should disconnect).
 */
static bool
pipe_reply(HANDLE pipe, const char *msg) {
    /* Write message + newline in one call where possible */
    char buf[PIPE_BUF_SIZE];
    int  len = 0;

    /* Copy message, hard-truncating at buf boundary (leave room for \n) */
    while (len < (int)(sizeof buf) - 2 && msg[len]) {
        buf[len] = msg[len];
        len++;
    }
    buf[len++] = '\n';

    DWORD written;
    DWORD total   = (DWORD) len;
    DWORD offset  = 0;

    while (offset < total) {
        if (!WriteFile(pipe, buf + offset, total - offset, &written, NULL)) {
            return false;
        }
        offset += written;
    }
    return true;
}

static bool
pipe_reply_error(HANDLE pipe, const char *reason) {
    char buf[PIPE_BUF_SIZE];
    /* "ERROR <reason>" — snprintf is safe here */
    snprintf(buf, sizeof buf, "ERROR %s", reason);
    return pipe_reply(pipe, buf);
}

/* -----------------------------------------------------------------------
 * Command handlers
 *
 * Signature: bool handler(HANDLE pipe, const char *args)
 *   pipe  — the connected pipe handle (write replies here)
 *   args  — everything after the command name, leading whitespace stripped;
 *           empty string "" if no arguments were given
 *   return true  → keep reading commands from this client
 *   return false → disconnect immediately after this command
 * --------------------------------------------------------------------- */

/*
 * ping → pong
 * Simple round-trip health-check.  The mapper app can use this to confirm
 * scrcpy is running and the pipe server is alive before sending real commands.
 */
static bool
cmd_ping(HANDLE pipe, struct sc_input_manager *im, const char *args) {
    (void) args;
    return pipe_reply(pipe, "pong");
}

/* -----------------------------------------------------------------------
 * load-profile <path>
 *
 * Hot-reload the FPS mapping from the given absolute JSON path.
 * Replies "OK" on success or "ERROR <reason>" on failure.
 * The phone connection is never touched; only mapper state changes.
 * --------------------------------------------------------------------- */

static bool
cmd_load_profile(HANDLE pipe, struct sc_input_manager *im,
                 const char *args) {
    if (!args || !*args) {
        return pipe_reply_error(pipe, "missing path");
    }

    if (!im) {
        return pipe_reply_error(pipe,
            "hot-reload not available (no input manager)");
    }

    char reason[512];
    bool ok = sc_input_manager_load_profile(im, args, reason, sizeof reason);
    if (ok) {
        return pipe_reply(pipe, "OK");
    }
    return pipe_reply_error(pipe, reason);
}

/* -----------------------------------------------------------------------
 * Command dispatch table
 *
 * Each entry maps a command name string to its handler function.
 * Lookup is linear (table is tiny); O(n) is fine here.
 *
 * To add a command: write a handler above and add one row here.
 * --------------------------------------------------------------------- */

typedef bool (*sc_cmd_handler_fn)(HANDLE pipe,
                                  struct sc_input_manager *im,
                                  const char *args);

typedef struct {
    const char        *name;
    sc_cmd_handler_fn  handler;
} sc_command_entry;

static const sc_command_entry SC_COMMAND_TABLE[] = {
    { "ping",         cmd_ping         },
    { "load-profile", cmd_load_profile },
};

#define SC_COMMAND_TABLE_COUNT     (sizeof SC_COMMAND_TABLE / sizeof SC_COMMAND_TABLE[0])

/* -----------------------------------------------------------------------
 * Dispatcher
 *
 * Receives a single null-terminated, trimmed line.
 * Splits on the first whitespace to separate command name from arguments,
 * looks up the name in SC_COMMAND_TABLE, calls the handler, or replies
 * with "ERROR unknown command" if not found.
 * --------------------------------------------------------------------- */

static bool
dispatch_command(HANDLE pipe, struct sc_input_manager *im, char *line) {
    /* Skip leading whitespace */
    while (*line == ' ' || *line == '\t') {
        line++;
    }

    if (*line == '\0') {
        /* Empty line — ignore silently, stay connected */
        return true;
    }

    /* Find end of command name */
    char *name_end = line;
    while (*name_end && *name_end != ' ' && *name_end != '\t') {
        name_end++;
    }

    /* Null-terminate the name in-place */
    char saved = *name_end;
    *name_end = '\0';
    const char *name = line;

    /* Skip whitespace between name and args */
    const char *args = (saved == '\0') ? "" : name_end + 1;
    while (*args == ' ' || *args == '\t') {
        args++;
    }

    /* Table lookup */
    for (size_t i = 0; i < SC_COMMAND_TABLE_COUNT; i++) {
        if (strcmp(SC_COMMAND_TABLE[i].name, name) == 0) {
            return SC_COMMAND_TABLE[i].handler(pipe, im, args);
        }
    }

    LOGW("[fps_pipe] unknown command: \"%s\"", name);
    return pipe_reply_error(pipe, "unknown command");
}

/* -----------------------------------------------------------------------
 * Line reader
 *
 * Accumulates raw bytes from ReadFile into a line buffer.  Each complete
 * '\n'-terminated line is extracted and dispatched.  Handles:
 *   • Lines shorter than BUF (normal case)
 *   • \r\n line endings (\r stripped)
 *   • Lines that span multiple ReadFile calls
 *   • Lines longer than the buffer (truncated, logged, skipped)
 * --------------------------------------------------------------------- */

/* Maximum line length including the null terminator */
#define LINE_MAX 1024

typedef struct {
    char   buf[LINE_MAX];
    size_t len;           /* bytes currently in buf */
} sc_line_reader;

/*
 * Feed newly received bytes into the reader.
 * Calls dispatch_command for every complete line found.
 * Returns false if a pipe write error occurs (caller should disconnect).
 */
static bool
line_reader_feed(sc_line_reader *lr, HANDLE pipe,
                 struct sc_input_manager *im,
                 const char *data, DWORD data_len) {
    for (DWORD i = 0; i < data_len; i++) {
        char c = data[i];

        if (c == '\n') {
            /* End of line — strip trailing \r if present */
            if (lr->len > 0 && lr->buf[lr->len - 1] == '\r') {
                lr->len--;
            }
            lr->buf[lr->len] = '\0';

            if (!dispatch_command(pipe, im, lr->buf)) {
                return false;
            }
            lr->len = 0;

        } else if (lr->len < LINE_MAX - 1) {
            lr->buf[lr->len++] = c;

        } else {
            /*
             * Line too long — log once at the first overflow byte and
             * keep discarding until we see a newline.
             */
            if (lr->len == LINE_MAX - 1) {
                LOGW("[fps_pipe] incoming line exceeds %d bytes — truncating",
                     LINE_MAX - 1);
                /* Mark as overflowed by filling the buffer */
                lr->len = LINE_MAX;
            }
            /* discard byte — lr->len stays at LINE_MAX as overflow marker */
        }
    }
    return true;
}

/* -----------------------------------------------------------------------
 * Client handler
 *
 * Called once per connected client.  Reads lines continuously until the
 * client disconnects or a command handler returns false.
 *
 * The pipe handle is valid on entry and must NOT be closed here.
 * --------------------------------------------------------------------- */

static void
handle_client(HANDLE pipe, struct sc_input_manager *im) {
    sc_line_reader lr;
    lr.len = 0;

    char raw[PIPE_BUF_SIZE];
    DWORD n;

    while (ReadFile(pipe, raw, sizeof raw, &n, NULL)) {
        if (!line_reader_feed(&lr, pipe, im, raw, n)) {
            break; /* write error or handler requested disconnect */
        }
    }
    /* ERROR_BROKEN_PIPE / ERROR_NO_DATA = client closed connection */
}

/* -----------------------------------------------------------------------
 * Background thread
 * --------------------------------------------------------------------- */

typedef struct {
    HANDLE                   stop_event;
    struct sc_input_manager *im;        /* may be NULL */
} sc_pipe_thread_args;

static int SDLCALL
pipe_thread_func(void *userdata) {
    sc_pipe_thread_args *args = (sc_pipe_thread_args *) userdata;
    HANDLE                   stop_event = args->stop_event;
    struct sc_input_manager *im         = args->im;
    SDL_free(args);

    LOGI("[fps_pipe] server thread started — pipe: %s", SC_FPS_PIPE_NAME);

    while (true) {
        /* ----------------------------------------------------------------
         * Step 1: Create a new pipe instance.
         *
         * We create a fresh instance each iteration because once a client
         * has connected and disconnected, the same pipe handle cannot be
         * reused for a new connection.
         * -------------------------------------------------------------- */
        HANDLE pipe = CreateNamedPipeA(
            SC_FPS_PIPE_NAME,
            PIPE_ACCESS_DUPLEX,          /* bidirectional for future use  */
            PIPE_TYPE_BYTE |
            PIPE_READMODE_BYTE |
            PIPE_WAIT,                   /* blocking reads                */
            PIPE_UNLIMITED_INSTANCES,
            PIPE_BUF_SIZE,
            PIPE_BUF_SIZE,
            0,                           /* default timeout               */
            NULL                         /* default security              */
        );

        if (pipe == INVALID_HANDLE_VALUE) {
            LOGE("[fps_pipe] CreateNamedPipe failed: error %lu",
                 (unsigned long) GetLastError());
            /*
             * Back off before retrying so we don't spin-burn the CPU if
             * the pipe name is somehow unavailable.
             */
            if (WaitForSingleObject(stop_event, 1000) == WAIT_OBJECT_0) {
                break;
            }
            continue;
        }

        LOGI("[fps_pipe] pipe created — waiting for client");

        /* ----------------------------------------------------------------
         * Step 2: Wait for a client, checking the stop event periodically.
         *
         * ConnectNamedPipe is blocking, so we use an overlapped operation
         * plus WaitForMultipleObjects to stay interruptible.
         * -------------------------------------------------------------- */
        OVERLAPPED ov;
        memset(&ov, 0, sizeof ov);
        ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (!ov.hEvent) {
            LOGE("[fps_pipe] CreateEvent failed: error %lu",
                 (unsigned long) GetLastError());
            CloseHandle(pipe);
            break;
        }

        bool client_connected = false;
        bool should_stop      = false;

        BOOL ok = ConnectNamedPipe(pipe, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                /* Overlapped — wait with timeout loop */
                HANDLE handles[2] = { ov.hEvent, stop_event };
                while (true) {
                    DWORD wait = WaitForMultipleObjects(2, handles,
                                                        FALSE,
                                                        CONNECT_TIMEOUT_MS);
                    if (wait == WAIT_OBJECT_0) {
                        /* Connection event signalled */
                        DWORD transferred;
                        if (GetOverlappedResult(pipe, &ov, &transferred,
                                                FALSE)) {
                            client_connected = true;
                        }
                        break;
                    } else if (wait == WAIT_OBJECT_0 + 1) {
                        /* Stop event signalled */
                        CancelIo(pipe);
                        should_stop = true;
                        break;
                    }
                    /* WAIT_TIMEOUT — loop and check again */
                }
            } else if (err == ERROR_PIPE_CONNECTED) {
                /* Client connected before ConnectNamedPipe returned */
                client_connected = true;
            } else {
                LOGE("[fps_pipe] ConnectNamedPipe failed: error %lu",
                     (unsigned long) err);
            }
        } else {
            /* Synchronous success (unusual but valid) */
            client_connected = true;
        }

        CloseHandle(ov.hEvent);

        if (should_stop) {
            CloseHandle(pipe);
            break;
        }

        if (client_connected) {
            LOGI("[fps_pipe] client connected");
            handle_client(pipe, im);
            LOGI("[fps_pipe] client disconnected");
            DisconnectNamedPipe(pipe);
        }

        CloseHandle(pipe);

        /* Check stop event before looping */
        if (WaitForSingleObject(stop_event, 0) == WAIT_OBJECT_0) {
            break;
        }
    }

    LOGI("[fps_pipe] server thread exiting");
    return 0;
}

/* -----------------------------------------------------------------------
 * Public API — Windows
 * --------------------------------------------------------------------- */

bool
sc_fps_pipe_server_start(struct sc_fps_pipe_server *srv,
                         struct sc_input_manager   *im) {
    srv->running    = false;
    srv->thread     = NULL;
    srv->stop_event = NULL;
    srv->im         = im;

    /* Manual-reset event, initially non-signalled */
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!ev) {
        LOGE("[fps_pipe] could not create stop event: error %lu",
             (unsigned long) GetLastError());
        return false;
    }
    srv->stop_event = (void *) ev;

    sc_pipe_thread_args *args = SDL_malloc(sizeof *args);
    if (!args) {
        LOGE("[fps_pipe] out of memory");
        CloseHandle(ev);
        srv->stop_event = NULL;
        return false;
    }
    args->stop_event = ev;
    args->im         = im;

    SDL_Thread *thread = SDL_CreateThread(pipe_thread_func,
                                          "fps-pipe-server",
                                          args);
    if (!thread) {
        LOGE("[fps_pipe] could not create thread: %s", SDL_GetError());
        SDL_free(args);
        CloseHandle(ev);
        srv->stop_event = NULL;
        return false;
    }

    srv->thread  = (void *) thread;
    srv->running = true;
    return true;
}

void
sc_fps_pipe_server_stop(struct sc_fps_pipe_server *srv) {
    if (!srv->running) {
        return;
    }

    /* Signal the background thread to exit */
    SetEvent((HANDLE) srv->stop_event);

    /* Wait for it to finish */
    int status;
    SDL_WaitThread((SDL_Thread *) srv->thread, &status);

    CloseHandle((HANDLE) srv->stop_event);
    srv->stop_event = NULL;
    srv->thread     = NULL;
    srv->running    = false;
}

/* =========================================================================
 * Non-Windows stubs
 * ========================================================================= */
#else  /* !_WIN32 */

bool
sc_fps_pipe_server_start(struct sc_fps_pipe_server *srv,
                         struct sc_input_manager   *im) {
    (void) srv;
    (void) im;
    return true; /* no-op on non-Windows */
}

void
sc_fps_pipe_server_stop(struct sc_fps_pipe_server *srv) {
    (void) srv; /* no-op */
}

#endif /* _WIN32 */