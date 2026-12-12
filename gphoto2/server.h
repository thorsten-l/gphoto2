#ifndef GPHOTO2_SERVER_H
#define GPHOTO2_SERVER_H

#include <gp-params.h>

/*
 * HTTP side of gphoto2-webapi (server.c): settings, the server main loop.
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

#endif 
