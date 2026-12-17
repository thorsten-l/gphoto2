#ifndef GPHOTO2_SERVER_H
#define GPHOTO2_SERVER_H

#include <stdbool.h>
#include <gp-params.h>

#include "mongoose.h"

/*
 * HTTP side of gphoto2-webapi: settings, the server main loop and the
 * internal interface of the HTTP modules.
 * The camera actions are declared in gphoto2-webapi.h.
 */

/* max. length of the string settings (without the terminating 0) */
#define WEBCFG_STR_LEN 63

/* settings of the server; read from and written to
 * $HOME/.gphoto/webapi.config, overridden by the command line options */
typedef struct _webapi_server_config
{
  char server_url[WEBCFG_STR_LEN+1];    /* listen address, --server-url */
  char auth_enabled;                    /* --auth-enabled / --auth-disabled */
  char auth_user[WEBCFG_STR_LEN+1];     /* --auth-user */
  char auth_password[WEBCFG_STR_LEN+1]; /* --auth-password (base64 in the file) */
  char server_done;                     /* set by /api/server/shutdown: leave the loop */
  char html_root[256];                  /* --html-root: static files for non-API paths */
} WebAPIServerConfig;

/* set the defaults and read the config file (called before the options
 * are parsed, so options override the file) */
extern void webapi_server_initialize(void);

/* --server: write the config file and run the HTTP server until
 * /api/server/shutdown or SIGINT/SIGTERM. Returns GP_OK, or GP_ERROR if
 * the listen address can not be used. */
extern int webapi_server(GPParams *params);

extern WebAPIServerConfig webcfg;

/* ------------------------------------------------------------------
 * Internal interface of the HTTP side (server.c, router.c, http.c,
 * auth.c, camera.c, stream.c, webcfg.c, host.c, api-*.c)
 */

/* http.c: response helpers */
extern const char *http_chunked_header;            /* 200, JSON, chunked */
extern const char *content_type_application_json;  /* + CORS header */
extern const char *content_type_text_html;

/* start / end a chunked JSON response on the connection c */
#define MG_HTTP_CHUNK_START mg_printf(c, http_chunked_header)
#define MG_HTTP_CHUNK_END mg_http_printf_chunk(c, "")

/* browsers may give up on a request whose response body stays incomplete
 * for ~5 minutes */
#define BULB_MAX_SECONDS 240

/* mongoose glob match ("#" = any rest) on the URI */
bool	http_match_uri (const struct mg_http_message *hm, const char *glob);
/* complete response { "return_code": ret } */
void	http_200 (struct mg_connection *c, int ret);
/* a job, a sequence (or with shutter_open_too a full press) blocks the
 * camera: answer 409 and return TRUE */
int	camera_busy (struct mg_connection *c, int shutter_open_too);
/* "1.5" -> 1500 (locale independent), -1 if invalid */
long	parse_seconds_ms (const char *value);

/* auth.c */
extern char auth_token[33];          /* session token (32 hex digits) */
void	auth_token_init (void);
int	auth_ok (struct mg_http_message *hm);

/* camera.c: while idle the camera is checked every CAMERA_CHECK_MS */
#define CAMERA_CHECK_MS 3000
extern int camera_connected;
extern int camera_fixed_port;        /* --port given: no auto detection */
extern unsigned long camera_check_at;
/* "connected", "model", "port" members of a JSON object */
void	camera_print_info (struct mg_connection *c);
/* close the camera; without a fixed port also forget its model and port */
void	camera_close (void);
/* idle: probe the camera, reconnect a lost one (streams: open streams) */
void	camera_check (int streams);

/* reconnect a camera that answers "busy" for this many API results in a row,
 * over at least this time (see camera_note_result()) */
#define CAMERA_BUSY_RECONNECT_COUNT 3
#define CAMERA_BUSY_RECONNECT_MS    5000
/* count a gphoto2 result of an API call (busy / ok); returns r */
int	camera_note_result (int r);
/* TRUE: writing this setting (path or widget name) hangs the connected
 * camera model - config/set and set-index refuse it with GP_ERROR_NOT_SUPPORTED */
int	camera_write_blocked (const char *name);
/* close and open the camera connection (fresh property values); GP result */
int	camera_reconnect (void);
/* server time when the camera last reported its date/time (connect, set) */
extern time_t camera_clock_read_at;

/* stream.c: capture-movie MJPEG streams */
#define MOVIE_BOUNDARY "gphoto2webapi"
/* do not queue more than this per connection (slow client: skip frames) */
#define MOVIE_MAX_QUEUED (512 * 1024)
/* close the streams after this many failed frames in a row (~5 s) */
#define MOVIE_MAX_ERRORS 25

/* per stream (c->data, see capture-movie): 'M', max. frames per second
 * (0 = as fast as possible) and the time of the last frame */
struct movie_state
{
  char tag;
  unsigned char fps;
  uint64_t last_ms;
};

extern long movie_wait_ms;           /* poll timeout wanted by the streams */
void	close_movie_streams (struct mg_mgr *mgr, struct mg_connection *except, int *closed);
/* one frame to every due stream; returns the number of open streams */
int	stream_movie_frames (struct mg_mgr *mgr);

/* webcfg.c */
void	webcfg_write_config (void);

/* host.c: "hostname", "os", "cpu", "memory" members of a JSON object */
void	host_print_info (struct mg_connection *c);

/* router.c: the mongoose event handler */
void	fn (struct mg_connection *c, int ev, void *ev_data);

/* api-*.c: the API calls; TRUE if hm was one of the module's calls (it
 * is answered then) */
int	api_server (struct mg_connection *c, struct mg_http_message *hm);
int	api_capture (struct mg_connection *c, struct mg_http_message *hm);
int	api_preview (struct mg_connection *c, struct mg_http_message *hm);
int	api_config (struct mg_connection *c, struct mg_http_message *hm);
int	api_file (struct mg_connection *c, struct mg_http_message *hm);

/* api-server.c: /api/version (also "/" without --html-root) */
int	server_http_version (struct mg_connection *c);
/* api-capture.c: close the "images" array, error_message, return_code */
void	capture_response_end (struct mg_connection *c, int ret);

#endif /* !defined(GPHOTO2_SERVER_H) */
