#ifndef SC_FPS_PIPE_SERVER_H
#define SC_FPS_PIPE_SERVER_H

/**
 * FPS Pipe Server
 *
 * Creates a Windows Named Pipe at \\.\pipe\scrcpy-fps and listens for
 * client connections on a dedicated background thread.
 *
 * The server loop:
 *   1. Create the pipe instance.
 *   2. Wait for a client to connect (blocking).
 *   3. Log connection, hand off to a client handler (currently no-op).
 *   4. Client disconnects → log, go back to step 1.
 *   5. Repeat until sc_fps_pipe_server_stop() is called.
 *
 * On non-Windows platforms the module compiles to empty stubs so the rest
 * of the codebase needs no #ifdefs.
 *
 * Future extension
 * ----------------
 * To add a command, implement sc_fps_pipe_server_handle_client() in
 * fps_pipe_server.c.  The pipe is a byte-stream; a simple line-based
 * protocol (one command per line, newline-terminated) is recommended.
 *
 * Thread safety
 * -------------
 * sc_fps_pipe_server_start() and sc_fps_pipe_server_stop() must be called
 * from the same thread (the main thread).  The pipe I/O runs entirely on
 * the background thread; it never touches SDL or the video pipeline.
 */

#include <stdbool.h>
#include <stddef.h>

/* Forward declaration — avoids circular include */
struct sc_input_manager;

#define SC_FPS_PIPE_NAME "\\\\.\\pipe\\scrcpy-fps"

struct sc_fps_pipe_server {
#ifdef _WIN32
    void   *thread;     /* SDL_Thread * — opaque to avoid pulling SDL here */
    void   *stop_event; /* HANDLE — signals the loop to exit              */
    bool    running;
#else
    int     _unused;   /* keep struct non-empty on other platforms         */
#endif
    struct sc_input_manager *im; /* for hot-reload commands               */
};

/**
 * Start the pipe server background thread.
 * Returns true on success, false if the thread or pipe could not be created.
 * Safe to call on non-Windows — returns true immediately (no-op).
 */
/* im is passed to the background thread so commands can call
 * sc_input_manager_load_profile.  May be NULL (disables hot-reload). */
bool sc_fps_pipe_server_start(struct sc_fps_pipe_server *srv,
                              struct sc_input_manager   *im);

/**
 * Signal the background thread to stop and wait for it to exit.
 * Safe to call if start failed or was never called.
 * Safe to call on non-Windows — no-op.
 */
void sc_fps_pipe_server_stop(struct sc_fps_pipe_server *srv);

#endif /* SC_FPS_PIPE_SERVER_H */