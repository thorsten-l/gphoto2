/*
 * Copyright 2002 Lutz Mueller <lutz@users.sourceforge.net>
 * Copyright 2004-2013 Marcus Meissner <marcus@jet.franken.de>
 * Copyright 2022-2026 Thorsten Ludewig <t.ludewig@gmail.com>
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA  02110-1301  USA
 */

/*
 * webapi-main.c - main program of gphoto2-webapi
 *
 * This file started as a copy of gphoto2's main.c. It still contains the
 * command line handling of gphoto2 (popt options, camera auto detection,
 * file name patterns, hooks, timeout thread), so all gphoto2 options work;
 * "--server" (the last option) starts the REST server (webapi_server() in
 * server.c) instead of a CLI action. With --server a missing camera is not
 * an error: the server waits for one (camera_check() in camera.c).
 */

#include "webapi-common.h"

#include <popt.h>

#ifdef HAVE_RL
#include <readline/readline.h>
#endif

#ifdef HAVE_CDK
#include "gphoto2-cmd-config.h"
#endif

#if defined(_MSC_VER)
#include <direct.h>
#define getcwd _getcwd
#endif

static int debug_option_given = 0;
char glob_cancel = 0;
int glob_frames = 0;
int glob_interval = 0;
int glob_bulblength = 0;

GPParams gp_params;

/* flag for SIGUSR1 handler */
volatile int capture_now = 0;

/* flag for SIGUSR2 handler */
volatile int end_next = 0;

static void
sig_handler_capture_now(int sig_num)
{
  signal(SIGUSR1, sig_handler_capture_now);
  capture_now = 1;
}

static void
sig_handler_end_next(int sig_num)
{
  signal(SIGUSR2, sig_handler_end_next);
  end_next = 1;
}

/* Set/init global variables                                    */
/* ------------------------------------------------------------ */

#ifdef HAVE_PTHREAD

typedef struct _ThreadData ThreadData;
struct _ThreadData
{
  Camera *camera;
  time_t timeout;
  CameraTimeoutFunc func;
};

static void
thread_cleanup_func(void *data)
{
  ThreadData *td = data;

  free(td);
}

/*
 * Camera driver timeouts (gp_camera_set_timeout_funcs): some drivers ask
 * to call a function regularly (e.g. keep-alive). The CLI starts a thread
 * per request that calls it every 'timeout' seconds until it is stopped.
 * Not used by the Canon EOS (ptp2) driver.
 */
static void *
thread_func(void *data)
{
  ThreadData *td = data;
  time_t t, last;

  pthread_cleanup_push(thread_cleanup_func, td);

  last = time(NULL);
  while (1)
  {
    t = time(NULL);
    if (t - last > td->timeout)
    {
      td->func(td->camera, NULL);
      last = t;
    }
    pthread_testcancel();
    usleep(100000); /* do not spin (also a cancellation point) */
  }

  pthread_cleanup_pop(1);
}

/*
 * The timeout ids are unsigned int, but pthread_t is a pointer on macOS
 * (and 64 bits wide on Linux): keep the threads in a table and hand out
 * its index + 1 as id (0 = no thread).
 */
#define MAX_TIMEOUT_THREADS 16
static pthread_t timeout_threads[MAX_TIMEOUT_THREADS];
static int timeout_thread_used[MAX_TIMEOUT_THREADS];

static unsigned int
start_timeout_func(Camera *camera, unsigned int timeout,
                   CameraTimeoutFunc func, void __unused__ *data)
{
  ThreadData *td;
  int i;

  for (i = 0; i < MAX_TIMEOUT_THREADS && timeout_thread_used[i]; i++)
    ;
  if (i == MAX_TIMEOUT_THREADS)
    return 0;

  td = malloc(sizeof(ThreadData));
  if (!td)
    return 0;
  memset(td, 0, sizeof(ThreadData));
  td->camera = camera;
  td->timeout = timeout;
  td->func = func;

  if (pthread_create(&timeout_threads[i], NULL, thread_func, td) != 0)
  {
    free(td);
    return 0;
  }
  timeout_thread_used[i] = TRUE;

  return i + 1;
}

static void
stop_timeout_func(Camera __unused__ *camera, unsigned int id,
                  void __unused__ *data)
{
  if (id < 1 || id > MAX_TIMEOUT_THREADS || !timeout_thread_used[id - 1])
    return;

  pthread_cancel(timeout_threads[id - 1]);
  pthread_join(timeout_threads[id - 1], NULL);
  timeout_thread_used[id - 1] = FALSE;
}

#endif

/*
 * Replace gp_params.camera by a new, unconfigured camera object (no model,
 * no port). Closing the old one is not enough when no camera is there: a
 * gp_camera_init() that does not find its USB device drops libgphoto2's use
 * count below 0 (2.5.34, see build-scripts/patches/). Then every call
 * returns GP_ERROR_CAMERA_BUSY and gp_camera_exit() does not close the port.
 */
int
camera_renew(void)
{
  Camera *camera = NULL;
#ifdef HAVE_PTHREAD
  unsigned int id;
#endif

  CR(gp_camera_new(&camera));
  gp_camera_exit(gp_params.camera, gp_params.context);
#ifdef HAVE_PTHREAD
  /* no thread may use the old object (gp_camera_exit did nothing if "in use") */
  for (id = 1; id <= MAX_TIMEOUT_THREADS; id++)
    stop_timeout_func(gp_params.camera, id, NULL);
  gp_camera_set_timeout_funcs(camera, start_timeout_func, stop_timeout_func, NULL);
#endif
  gp_camera_free(gp_params.camera); /* closes the port in any case */
  gp_params.camera = camera;
  return GP_OK;
}

/* Misc functions                                                       */
/* ------------------------------------------------------------------   */

void cli_error_print(char *format, ...)
{
  va_list pvar;

  fprintf(stderr, _("ERROR: "));
  va_start(pvar, format);
  vfprintf(stderr, format, pvar);
  va_end(pvar);
  fprintf(stderr, "\n");
}

static void
signal_resize(int __unused__ signo)
{
  const char *columns;

  columns = getenv("COLUMNS");
  if (columns && atoi(columns))
    gp_params.cols = atoi(columns);
}

static void
signal_exit(int __unused__ signo)
{
  /* If we already were told to cancel, abort. */
  if (glob_cancel)
  {
    if ((gp_params.flags & FLAGS_QUIET) == 0)
      printf(_("\nAborting...\n"));
    if (gp_params.camera)
      gp_camera_unref(gp_params.camera);
    if (gp_params.context)
      gp_context_unref(gp_params.context);
    if ((gp_params.flags & FLAGS_QUIET) == 0)
      printf(_("Aborted.\n"));
    exit(EXIT_FAILURE);
  }

  if ((gp_params.flags & FLAGS_QUIET) == 0)
    printf(_("\nCancelling...\n"));

  glob_cancel = 1;
  glob_interval = 0;
}

/* Main :)                                                              */
/* -------------------------------------------------------------------- */

typedef enum
{
  ARG_ABILITIES,
  ARG_ABOUT,
  ARG_CONFIG,
  ARG_DEBUG,
  ARG_DEBUG_LOGLEVEL,
  ARG_DEBUG_LOGFILE,
  ARG_HELP,
  ARG_KEEP,
  ARG_KEEP_RAW,
  ARG_LIST_CAMERAS,
  ARG_LIST_PORTS,
  ARG_MODEL,
  ARG_NO_KEEP,
  ARG_NO_RECURSE,
  ARG_PORT,
  ARG_QUIET,
  ARG_RESET,
  ARG_RESET_INTERVAL,
  ARG_SERVER,
  ARG_SERVER_URL,
  ARG_AUTH_ENABLED,
  ARG_AUTH_DISABLED,
  ARG_AUTH_USER,
  ARG_AUTH_PASSWORD,
  ARG_HTML_ROOT,
  ARG_SHOW_INFO,
  ARG_SPEED,
  ARG_STORAGE_INFO,
  ARG_SUMMARY,
  ARG_USAGE,
  ARG_USBID,
  ARG_VERSION
} Arg;

typedef enum
{
  CALLBACK_PARAMS_TYPE_NONE,
  CALLBACK_PARAMS_TYPE_PREINITIALIZE,
  CALLBACK_PARAMS_TYPE_INITIALIZE,
  CALLBACK_PARAMS_TYPE_QUERY,
  CALLBACK_PARAMS_TYPE_RUN
} CallbackParamsType;

typedef struct _CallbackParams CallbackParams;
struct _CallbackParams
{
  CallbackParamsType type;
  union
  {
    /*
     * CALLBACK_PARAMS_TYPE_RUN,
     * CALLBACK_PARAMS_TYPE_INITIALIZE,
     * CALLBACK_PARAMS_TYPE_PREINITIALIZE,
     */
    int r;

    /* CALLBACK_PARAMS_TYPE_QUERY */
    struct
    {
      Arg arg;
      char found;
    } q;

    /* CALLBACK_PARAMS_TYPE_NONE */
  } p;
};

/*! \brief popt callback with type CALLBACK_PARAMS_TYPE_QUERY
 */

static void
cb_arg_query(poptContext __unused__ ctx,
             enum poptCallbackReason __unused__ reason,
             const struct poptOption *opt, const char __unused__ *arg,
             CallbackParams *params)
{
  /* p.q.arg is an enum, but opt->val is an int */
  if (opt->val == (int)(params->p.q.arg))
    params->p.q.found = 1;
}

/*! \brief popt callback with type CALLBACK_PARAMS_TYPE_PREINITIALIZE
 */

static void
cb_arg_preinit(poptContext __unused__ ctx,
               enum poptCallbackReason __unused__ reason,
               const struct poptOption *opt, const char *arg,
               CallbackParams *params)
{
  int usb_product, usb_vendor;
  int usb_product_modified, usb_vendor_modified;
  switch (opt->val)
  {
  case ARG_USBID:
    gp_log(GP_LOG_DEBUG, "main", "Overriding USB "
                                 "IDs to '%s'...",
           arg);
    if (sscanf(arg, "0x%x:0x%x=0x%x:0x%x",
               &usb_vendor_modified,
               &usb_product_modified, &usb_vendor,
               &usb_product) != 4)
    {
      printf(_("Use the following syntax a:b=c:d "
               "to treat any USB device detected "
               "as a:b as c:d instead. "
               "a b c d should be hexadecimal "
               "numbers beginning with '0x'.\n"));
      params->p.r = GP_ERROR_BAD_PARAMETERS;
      break;
    }
    params->p.r = override_usbids_action(&gp_params, usb_vendor,
                                         usb_product, usb_vendor_modified,
                                         usb_product_modified);
    break;
  default:
    break;
  }
}

/*! \brief popt callback with type CALLBACK_PARAMS_TYPE_INITIALIZE
 */

static void
cb_arg_init(poptContext __unused__ ctx,
            enum poptCallbackReason __unused__ reason,
            const struct poptOption *opt, const char *arg,
            CallbackParams *params)
{
  switch (opt->val)
  {

  case ARG_KEEP_RAW:
    gp_params.flags |= FLAGS_KEEP_RAW;
    break;

  case ARG_KEEP:
    gp_params.flags |= FLAGS_KEEP;
    break;
  case ARG_NO_KEEP:
    gp_params.flags &= ~FLAGS_KEEP;
    break;

  case ARG_NO_RECURSE:
    gp_params.flags &= ~FLAGS_RECURSE;
    break;

  case ARG_MODEL:
    gp_log(GP_LOG_DEBUG, "main", "Processing 'model' "
                                 "option ('%s')...",
           arg);
    params->p.r = action_camera_set_model(&gp_params, arg);
    break;
  case ARG_PORT:
    gp_log(GP_LOG_DEBUG, "main", "Processing 'port' "
                                 "option ('%s')...",
           arg);
    params->p.r = action_camera_set_port(&gp_params, arg);
    break;

  case ARG_SPEED:
    params->p.r = action_camera_set_speed(&gp_params, atoi(arg));
    break;

  case ARG_QUIET:
    gp_params.flags |= FLAGS_QUIET;
    break;

  case ARG_RESET_INTERVAL:
    gp_params.flags |= FLAGS_RESET_CAPTURE_INTERVAL;
    break;

  case ARG_VERSION:
    params->p.r = print_version_action(&gp_params);
    break;
  default:
    break;
  }
}

/*! \brief popt callback with type CALLBACK_PARAMS_TYPE_RUN
 */

static void
cb_arg_run(poptContext __unused__ ctx,
           enum poptCallbackReason __unused__ reason,
           const struct poptOption *opt, const char *arg,
           CallbackParams *params)
{
  char *newfilename = NULL, *newfolder = NULL;

  switch (opt->val)
  {
  case ARG_ABILITIES:
    params->p.r = action_camera_show_abilities(&gp_params);
    break;
  case ARG_ABOUT:
    params->p.r = action_camera_about(&gp_params);
    break;
  case ARG_CONFIG:
#ifdef HAVE_CDK
    params->p.r = gp_cmd_config(gp_params.camera, gp_params.context);
#else
    gp_context_error(gp_params.context,
                     _("gphoto2 has been compiled without "
                       "support for CDK."));
    params->p.r = GP_ERROR_NOT_SUPPORTED;
#endif
    break;
  case ARG_LIST_CAMERAS:
    params->p.r = list_cameras_action(&gp_params);
    break;
  case ARG_LIST_PORTS:
    params->p.r = list_ports_action(&gp_params);
    break;
  case ARG_RESET:
  {
    GPPort *port;
    GPPortInfo info;

    /* If a camera is already open, close it, as we need a new port */
    if (gp_params.camera)
    {
      gp_camera_exit(gp_params.camera, gp_params.context);
      /* exit, not free. will reopen on next command. */
    }

    params->p.r = gp_port_new(&port);
    if (params->p.r != GP_OK)
    {
      gp_log(GP_LOG_ERROR, "port_reset", "new failed %d", params->p.r);
      break;
    }
    params->p.r = gp_camera_get_port_info(gp_params.camera, &info);
    if (params->p.r != GP_OK)
    {
      gp_log(GP_LOG_ERROR, "port_reset", "camera_get_port_info failed");
      break;
    }
    params->p.r = gp_port_set_info(port, info);
    if (params->p.r != GP_OK)
    {
      gp_log(GP_LOG_ERROR, "port_reset", "port_set_info failed");
      break;
    }
    params->p.r = gp_port_open(port);
    if (params->p.r != GP_OK)
    {
      gp_log(GP_LOG_ERROR, "port_reset", "open failed %d", params->p.r);
      break;
    }
    params->p.r = gp_port_reset(port);
    gp_port_close(port);
    gp_port_free(port);
    break;
  }

  case ARG_SERVER_URL:
    strncpy(webcfg.server_url, arg, WEBCFG_STR_LEN);
    webcfg.server_url[WEBCFG_STR_LEN] = 0;
    break;

  case ARG_SERVER:
    params->p.r = webapi_server(&gp_params);
    break;

  case ARG_AUTH_ENABLED:
    webcfg.auth_enabled = TRUE;
    break;

  case ARG_AUTH_DISABLED:
    webcfg.auth_enabled = FALSE;
    break;

  case ARG_AUTH_USER:
    strncpy(webcfg.auth_user, arg, WEBCFG_STR_LEN);
    webcfg.auth_user[WEBCFG_STR_LEN] = 0;
    break;

  case ARG_AUTH_PASSWORD:
    strncpy(webcfg.auth_password, arg, WEBCFG_STR_LEN);
    webcfg.auth_password[WEBCFG_STR_LEN] = 0;
    break;

  case ARG_HTML_ROOT:
    strncpy(webcfg.html_root, arg, 255);
    webcfg.html_root[255] = 0;
    break;

  case ARG_SHOW_INFO:
    /* Did the user specify a file or a range? */
    if (strchr(arg, '.'))
    {
      dissolve_filename(gp_params.folder, arg, &newfolder, &newfilename);
      params->p.r = print_info_action(&gp_params, newfolder, newfilename);
      free(newfolder);
      free(newfilename);
      break;
    }
    params->p.r = for_each_file_in_range(&gp_params,
                                         print_info_action, arg);
    break;
  case ARG_SUMMARY:
    params->p.r = action_camera_summary(&gp_params);
    break;
  case ARG_STORAGE_INFO:
    params->p.r = print_storage_info(&gp_params);
    break;
  default:
    break;
  };
}

/*! \brief Callback function called while parsing command line options.
 *
 * This callback function is called multiple times in multiple
 * phases. That should probably become separate functions.
 */

static void
cb_arg(poptContext __unused__ ctx,
       enum poptCallbackReason __unused__ reason,
       const struct poptOption *opt, const char *arg,
       void *data)
{
  CallbackParams *params = (CallbackParams *)data;

  /* Check if we are only to query. */
  switch (params->type)
  {
  case CALLBACK_PARAMS_TYPE_NONE:
    /* do nothing */
    break;
  case CALLBACK_PARAMS_TYPE_QUERY:
    cb_arg_query(ctx, reason, opt, arg, params);
    break;
  case CALLBACK_PARAMS_TYPE_PREINITIALIZE:
    cb_arg_preinit(ctx, reason, opt, arg, params);
    break;
  case CALLBACK_PARAMS_TYPE_INITIALIZE:
    /* Check if we are only to initialize. */
    cb_arg_init(ctx, reason, opt, arg, params);
    break;
  case CALLBACK_PARAMS_TYPE_RUN:
    cb_arg_run(ctx, reason, opt, arg, params);
    break;
  }
}

static void
report_failure(int result, int argc, char **argv)
{
  if (result >= 0)
    return;

  if (result == GP_ERROR_CANCEL)
  {
    fprintf(stderr, _("Operation cancelled.\n"));
    return;
  }
  if (result == -2000)
  {
    fprintf(stderr, _("*** Error: No camera found. ***\n\n"));
  }
  else
  {
    fprintf(stderr, _("*** Error (%i: '%s') ***       \n\n"), result,
            gp_result_as_string(result));
  }
  if (!debug_option_given)
  {
    int n;
    printf(_("For debugging messages, please use "
             "the --debug option.\n"
             "Debugging messages may help finding a "
             "solution to your problem.\n"
             "If you intend to send any error or "
             "debug messages to the gphoto\n"
             "developer mailing list "
             "<gphoto-devel@lists.sourceforge.net>, please run\n"
             "gphoto2 as follows:\n\n"));

    /*
     * Print the exact command line to assist bugreporters
     */
    printf("    env LANG=C gphoto2 --debug --debug-logfile=my-logfile.txt");
    for (n = 1; n < argc; n++)
    {
      if (strchr(argv[n], ' ') == NULL)
        printf(" %s", argv[n]);
      else
        printf(" \"%s\"", argv[n]);
    }
    printf("\n\n");
    printf(_("Please make sure there is sufficient quoting "
             "around the arguments.\n\n"));
  }
}

#define CR_MAIN(result)                             \
  do                                                \
  {                                                 \
    int r = (result);                               \
                                                    \
    if (r < 0)                                      \
    {                                               \
      report_failure(r, argc, argv);                \
                                                    \
      /* Run stop hook */                           \
      gp_params_run_hook(&gp_params, "stop", NULL); \
                                                    \
      gp_params_exit(&gp_params);                   \
      poptFreeContext(ctx);                         \
      return (EXIT_FAILURE);                        \
    }                                               \
  } while (0)

#define GPHOTO2_POPT_CALLBACK     \
  {NULL, '\0', POPT_ARG_CALLBACK, \
   (void *)&cb_arg, 0, (char *)&cb_params, NULL},

int main(int argc, char **argv, char **envp)
{
  CallbackParams cb_params;
  poptContext ctx;
  int i, help_option_given = 0;
  int usage_option_given = 0;
  int server_mode = 0;
  char *debug_logfile_name = NULL, *debug_loglevel = NULL;

  for (i = 1; i < argc; i++)
    if (strcmp(argv[i], "--server") == 0)
      server_mode = 1;

  const struct poptOption generalOptions[] = {
      GPHOTO2_POPT_CALLBACK{"help", '?', POPT_ARG_NONE, (void *)&help_option_given, ARG_HELP,
                            N_("Print complete help message on program usage"), NULL},
      {"usage", '\0', POPT_ARG_NONE, (void *)&usage_option_given, ARG_USAGE,
       N_("Print short message on program usage"), NULL},
      {"debug", '\0', POPT_ARG_NONE, (void *)&debug_option_given, ARG_DEBUG,
       N_("Turn on debugging"), NULL},
      {"debug-loglevel", '\0', POPT_ARG_STRING, (void *)&debug_loglevel, ARG_DEBUG_LOGLEVEL,
       N_("Set debug level [error|debug|data|all]"), NULL},
      {"debug-logfile", '\0', POPT_ARG_STRING, (void *)&debug_logfile_name, ARG_DEBUG_LOGFILE,
       N_("Name of file to write debug info to"), N_("FILENAME")},
      {"quiet", 'q', POPT_ARG_NONE, NULL, ARG_QUIET,
       N_("Quiet output (default=verbose)"), NULL},
      POPT_TABLEEND};

  const struct poptOption cameraOptions[] = {
      GPHOTO2_POPT_CALLBACK{"port", '\0', POPT_ARG_STRING, NULL, ARG_PORT,
                            N_("Specify device port"), N_("FILENAME")},
      {"speed", '\0', POPT_ARG_INT, NULL, ARG_SPEED,
       N_("Specify serial transfer speed"), N_("SPEED")},
      {"camera", '\0', POPT_ARG_STRING, NULL, ARG_MODEL,
       N_("Specify camera model"), N_("MODEL")},
      {"usbid", '\0', POPT_ARG_STRING, NULL, ARG_USBID,
       N_("(expert only) Override USB IDs"), N_("USBIDs")},
      POPT_TABLEEND};

  const struct poptOption infoOptions[] = {
      GPHOTO2_POPT_CALLBACK{"version", 'v', POPT_ARG_NONE, NULL, ARG_VERSION,
                            N_("Display version and exit"), NULL},
      {"list-cameras", '\0', POPT_ARG_NONE, NULL, ARG_LIST_CAMERAS,
       N_("List supported camera models"), NULL},
      {"list-ports", '\0', POPT_ARG_NONE, NULL, ARG_LIST_PORTS,
       N_("List supported port devices"), NULL},
      {"abilities", 'a', POPT_ARG_NONE, NULL, ARG_ABILITIES,
       N_("Display the camera/driver abilities in the libgphoto2 database"), NULL},
      POPT_TABLEEND};

  const struct poptOption configOptions[] = {
      GPHOTO2_POPT_CALLBACK
#ifdef HAVE_CDK
      {"config", '\0', POPT_ARG_NONE, NULL, ARG_CONFIG,
       N_("Configure"), NULL},
#endif
      {"reset", '\0', POPT_ARG_NONE, NULL, ARG_RESET,
       N_("Reset device port"), NULL},
      POPT_TABLEEND};

  const struct poptOption captureOptions[] = {
      GPHOTO2_POPT_CALLBACK{"keep", '\0', POPT_ARG_NONE, NULL, ARG_KEEP,
                            N_("Keep images on camera after capturing"), NULL},
      {"keep-raw", '\0', POPT_ARG_NONE, NULL, ARG_KEEP_RAW,
       N_("Keep RAW images on camera after capturing"), NULL},
      {"no-keep", '\0', POPT_ARG_NONE, NULL, ARG_NO_KEEP,
       N_("Remove images from camera after capturing"), NULL},
      {"reset-interval", '\0', POPT_ARG_NONE, NULL, ARG_RESET_INTERVAL,
       N_("Reset capture interval on signal (default=no)"), NULL},
      POPT_TABLEEND};

  const struct poptOption miscOptions[] = {
      GPHOTO2_POPT_CALLBACK{"show-info", '\0', POPT_ARG_STRING, NULL, ARG_SHOW_INFO,
                            N_("Show image information, like width, height, and capture time"), NULL},
      {"summary", '\0', POPT_ARG_NONE, NULL, ARG_SUMMARY,
       N_("Show camera summary"), NULL},
      {"about", '\0', POPT_ARG_NONE, NULL, ARG_ABOUT,
       N_("About the camera driver manual"), NULL},
      {"storage-info", '\0', POPT_ARG_NONE, NULL, ARG_STORAGE_INFO,
       N_("Show storage information"), NULL},
      {"server", '\0', POPT_ARG_NONE, NULL, ARG_SERVER,
       N_("gPhoto webapi server"), NULL},
      {"server-url", '\0', POPT_ARG_STRING, NULL, ARG_SERVER_URL,
       N_("Server URL - e.g http://0.0.0.0:8866"), NULL},
      {"auth-enabled", '\0', POPT_ARG_NONE, NULL, ARG_AUTH_ENABLED,
       N_("api authentication enabled"), NULL},
      {"auth-disabled", '\0', POPT_ARG_NONE, NULL, ARG_AUTH_DISABLED,
       N_("api authentication disabled"), NULL},
      {"auth-user", '\0', POPT_ARG_STRING, NULL, ARG_AUTH_USER,
       N_("api user"), NULL},
      {"auth-password", '\0', POPT_ARG_STRING, NULL, ARG_AUTH_PASSWORD,
       N_("api password"), NULL},
      {"html-root", '\0', POPT_ARG_STRING, NULL, ARG_HTML_ROOT,
       N_("root directory for HTML files"), NULL},
      POPT_TABLEEND};

  const struct poptOption options[] = {
      GPHOTO2_POPT_CALLBACK{NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&generalOptions, 0,
                            N_("Common options"), NULL},
      {NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&miscOptions, 0,
       N_("Miscellaneous options (unsorted)"), NULL},
      {NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&infoOptions, 0,
       N_("Get information on software and host system (not from the camera)"), NULL},
      {NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&cameraOptions, 0,
       N_("Specify the camera to use"), NULL},
      {NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&configOptions, 0,
       N_("Camera and software configuration"), NULL},
      {NULL, '\0', POPT_ARG_INCLUDE_TABLE, (void *)&captureOptions, 0,
       N_("Capture an image from or on the camera"), NULL},
      POPT_TABLEEND};

  CameraAbilities a;
  GPPortInfo info;
  GPPortType type;
  int result = GP_OK;
  cb_params.type = CALLBACK_PARAMS_TYPE_NONE;

  /* For translation */
  setlocale(LC_ALL, "");
  bindtextdomain(PACKAGE, LOCALEDIR);
  textdomain(PACKAGE);

  webapi_server_initialize();

  /* These are for people signaling us */
  capture_now = 0;
  signal(SIGUSR1, sig_handler_capture_now);
  end_next = 0;
  signal(SIGUSR2, sig_handler_end_next);

  /* Create/Initialize the global variables before we first use
   * them. And the signal handlers and popt callback functions
   * do use them. */
  gp_params_init(&gp_params, envp);

  /* Figure out the width of the terminal and watch out for changes */
  signal_resize(0);
#ifdef SIGWINCH
  signal(SIGWINCH, signal_resize);
#endif

  /* Prepare processing options. */
  ctx = poptGetContext(PACKAGE, argc, (const char **)argv, options, 0);
  if (argc <= 1)
  {
    poptPrintUsage(ctx, stdout, 0);
    gp_params_exit(&gp_params);
    poptFreeContext(ctx);
    return (0);
  }

  /*
   * Do we need debugging output? While we are at it, scan the
   * options for bad ones.
   */
  poptResetContext(ctx);
  while ((result = poptGetNextOpt(ctx)) >= 0)
    ;
  if (result == POPT_ERROR_BADOPT)
  {
    poptPrintUsage(ctx, stderr, 0);
    gp_params_exit(&gp_params);
    poptFreeContext(ctx);
    return (EXIT_FAILURE);
  }

  if (help_option_given)
  {
    poptPrintHelp(ctx, stdout, 0);
    fprintf(stdout, "\n%s",
            _("EVENT can be either COUNT, SECONDS, MILLISECONDS, or MATCHSTRING.\n"));
    gp_params_exit(&gp_params);
    poptFreeContext(ctx);
    return 0;
  }

  if (usage_option_given)
  {
    poptPrintUsage(ctx, stdout, 0);
    gp_params_exit(&gp_params);
    poptFreeContext(ctx);
    return 0;
  }

  if (debug_option_given)
  {
    CR_MAIN(debug_action(&gp_params, debug_loglevel, debug_logfile_name));
  }

  gp_log(GP_LOG_DEBUG, "main", "invoked with following arguments:");
  for (i = 1; i < argc; i++)
    gp_log(GP_LOG_DEBUG, "main", "  %s", argv[i]);

    /* Initialize. */
#ifdef HAVE_PTHREAD
  gp_camera_set_timeout_funcs(gp_params.camera, start_timeout_func,
                              stop_timeout_func, NULL);
#endif
  cb_params.type = CALLBACK_PARAMS_TYPE_PREINITIALIZE;
  cb_params.p.r = GP_OK;
  poptResetContext(ctx);
  while ((cb_params.p.r >= GP_OK) && (poptGetNextOpt(ctx) >= 0))
    ;

  CR_MAIN(cb_params.p.r);

  cb_params.type = CALLBACK_PARAMS_TYPE_INITIALIZE;
  poptResetContext(ctx);
  while ((cb_params.p.r >= GP_OK) && (poptGetNextOpt(ctx) >= 0))
    ;
  /* Load default values for --filename and --hook-script if not
   * explicitely specified
   */
  if (!gp_params.filename)
  {
    char buf[256];
    if (gp_setting_get("gphoto2", "filename", buf) >= 0)
    {
      set_filename_action(&gp_params, buf);
    }
  }
  if (!gp_params.hook_script)
  {
    char buf[PATH_MAX];
    if (gp_setting_get("gphoto2", "hook-script", buf) >= 0)
    {
      gp_params.hook_script = strdup(buf);
      /* Run init hook */
      if (0 != gp_params_run_hook(&gp_params, "init", NULL))
      {
        fprintf(stdout,
                "Hook script \"%s\" init failed. Aborting.\n",
                gp_params.hook_script);
        exit(3);
      }
    }
  }
  CR_MAIN(cb_params.p.r);

#define CHECK_OPT(o)                 \
  if (!cb_params.p.q.found)          \
  {                                  \
    cb_params.p.q.arg = (o);         \
    poptResetContext(ctx);           \
    while (poptGetNextOpt(ctx) >= 0) \
      ;                              \
  }

  /* If we need a camera, make sure we've got one. */
  CR_MAIN(gp_camera_get_abilities(gp_params.camera, &a));
  CR_MAIN(gp_camera_get_port_info(gp_params.camera, &info));

  /* Determine which command is given on command line */
  cb_params.type = CALLBACK_PARAMS_TYPE_QUERY;
  cb_params.p.q.found = 0;
  CHECK_OPT(ARG_ABILITIES);
  CHECK_OPT(ARG_CONFIG);
  CHECK_OPT(ARG_RESET);
  CHECK_OPT(ARG_SERVER);
  CHECK_OPT(ARG_SERVER_URL);
  CHECK_OPT(ARG_AUTH_ENABLED);
  CHECK_OPT(ARG_AUTH_DISABLED);
  CHECK_OPT(ARG_AUTH_USER);
  CHECK_OPT(ARG_AUTH_PASSWORD);
  CHECK_OPT(ARG_HTML_ROOT);
  CHECK_OPT(ARG_SHOW_INFO);
  CHECK_OPT(ARG_STORAGE_INFO);
  CHECK_OPT(ARG_SUMMARY);
  
  gp_port_info_get_type(info, &type);

  if (cb_params.p.q.found &&
      (!strcmp(a.model, "") || (type == GP_PORT_NONE)))
  {
    int count;
    const char *model = NULL, *path = NULL;
    CameraList *list;
    char buf[1024];
    int use_auto = 1;

    gp_log(GP_LOG_DEBUG, "main", "The user has not specified "
                                 "both a model and a port. Try to figure them out.");

    _get_portinfo_list(&gp_params);
    CR_MAIN(gp_list_new(&list)); /* no freeing below */
    CR_MAIN(gp_abilities_list_detect(gp_params_abilities_list(&gp_params),
                                     gp_params.portinfo_list,
                                     list, gp_params.context));
    CR_MAIN(count = gp_list_count(list));
    if (count == 1)
    {
      /* Exactly one camera detected */
      CR_MAIN(gp_list_get_name(list, 0, &model));
      CR_MAIN(gp_list_get_value(list, 0, &path));
      if (a.model[0] && strcmp(a.model, model))
      {
        CameraAbilities alt;
        int m;

        CR_MAIN(m = gp_abilities_list_lookup_model(
                    gp_params_abilities_list(&gp_params),
                    model));
        CR_MAIN(gp_abilities_list_get_abilities(
            gp_params_abilities_list(&gp_params),
            m, &alt));

        if ((a.port == GP_PORT_USB) && (alt.port == GP_PORT_USB))
        {
          if ((a.usb_vendor == alt.usb_vendor) &&
              (a.usb_product == alt.usb_product))
            use_auto = 0;
        }
      }

      if (use_auto)
      {
        CR_MAIN(action_camera_set_model(&gp_params, model));
      }
      if (type == GP_PORT_USB)
      {
        char *xpath;

        gp_port_info_get_path(info, &xpath);
        if (strcmp(xpath, "usb:") && strcmp(xpath, path))
        {
          fprintf(stderr, _("Port %s not found\n"), xpath);
          CR_MAIN(GP_ERROR_UNKNOWN_PORT);
        }
      }
      CR_MAIN(action_camera_set_port(&gp_params, path));
    }
    else if (!count)
    {
      int ret;
      /*
       * No camera detected. Have a look at the settings.
       * Ignore errors here, it might be a serial one.
       */
      if (gp_setting_get("gphoto2", "model", buf) >= 0)
        action_camera_set_model(&gp_params, buf);
      if (gp_setting_get("gphoto2", "port", buf) >= 0)
        action_camera_set_port(&gp_params, buf);
      ret = gp_camera_init(gp_params.camera, gp_params.context);
      if (ret != GP_OK && server_mode)
      {
        /* the server waits for a camera and connects it when it appears */
        fprintf(stderr, "No camera detected, the server waits for one.\n");
        camera_renew();
      }
      else if (ret != GP_OK)
      {
        if (ret == GP_ERROR_BAD_PARAMETERS)
          ret = -2000;
        CR_MAIN(ret);
      }
    }
    else
    {
      /* If --port override, search the model with the same port. */
      if (type != GP_PORT_NONE)
      {
        int i;
        char *xpath, *xname;

        gp_port_info_get_path(info, &xpath);
        gp_port_info_get_name(info, &xname);
        gp_log(GP_LOG_DEBUG, "gphoto2", "Looking for port ...\n");
        gp_log(GP_LOG_DEBUG, "gphoto2", "info.type = %d\n", type);
        gp_log(GP_LOG_DEBUG, "gphoto2", "info.name = %s\n", xname);
        gp_log(GP_LOG_DEBUG, "gphoto2", "info.path = %s\n", xpath);

        for (i = 0; i < count; i++)
        {
          const char *xport, *xmodel;
          gp_list_get_value(list, i, &xport);
          if (!strcmp(xport, xpath))
          {
            gp_list_get_name(list, i, &xmodel);
            CR_MAIN(action_camera_set_model(&gp_params, xmodel));
            CR_MAIN(action_camera_set_port(&gp_params, xport));
            gp_log(GP_LOG_DEBUG, "gphoto2", "found port, was entry %d\n", i);
            break;
          }
        }
        if (i != count)
          use_auto = 0;
        if ((type == GP_PORT_USB) && (i == count) && (strcmp(xpath, "usb:")))
        {
          fprintf(stderr, _("Port %s not found\n"), xpath);
          CR_MAIN(GP_ERROR_UNKNOWN_PORT);
        }
      }
      /* If --camera override, search the model with the same USB ID. */
      if (use_auto && a.model[0])
      {
        int i;
        const char *xmodel;

        gp_log(GP_LOG_DEBUG, "gphoto2", "Looking for model %s\n", a.model);
        for (i = 0; i < count; i++)
        {
          CameraAbilities alt;
          int m;

          gp_list_get_name(list, i, &xmodel);
          CR_MAIN(m = gp_abilities_list_lookup_model(
                      gp_params_abilities_list(&gp_params), xmodel));
          CR_MAIN(gp_abilities_list_get_abilities(
              gp_params_abilities_list(&gp_params), m, &alt));

          if ((a.port == GP_PORT_USB) && (alt.port == GP_PORT_USB))
          {
            if ((a.usb_vendor == alt.usb_vendor) &&
                (a.usb_product == alt.usb_product))
            {
              use_auto = 0;
              CR_MAIN(gp_list_get_value(list, i, &path));
              CR_MAIN(action_camera_set_port(&gp_params, path));
              break;
            }
          }
        }
      }
      if (use_auto)
      {
        /* More than one camera detected */
        /*FIXME: Let the user choose from the list!*/
        gp_log(GP_LOG_DEBUG, "gphoto2", "Nothing specified, using first entry of autodetect list.\n");
        CR_MAIN(gp_list_get_name(list, 0, &model));
        CR_MAIN(gp_list_get_value(list, 0, &path));
        CR_MAIN(action_camera_set_model(&gp_params, model));
        CR_MAIN(action_camera_set_port(&gp_params, path));
      }
    }
    gp_list_free(list);
  }

  signal(SIGINT, signal_exit);
  signal(SIGTERM, signal_exit);

  /* Run startup hook */
  gp_params_run_hook(&gp_params, "start", NULL);

  /* Go! */
  cb_params.type = CALLBACK_PARAMS_TYPE_RUN;
  poptResetContext(ctx);
  cb_params.p.r = GP_OK;
  while ((cb_params.p.r >= GP_OK) && (poptGetNextOpt(ctx) >= 0))
    ;

  CR_MAIN(cb_params.p.r);

  /* Run stop hook */
  gp_params_run_hook(&gp_params, "stop", NULL);

  /* FIXME: Env var checks (e.g. for Windows, OS/2) should happen before
   *        we load the camlibs */

  gp_params_exit(&gp_params);
  poptFreeContext(ctx);
  return EXIT_SUCCESS;
}
