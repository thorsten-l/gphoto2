/* gphoto2-webapi.h
 *
 * Copyright © 2002 Lutz Müller <lutz@users.sourceforge.net>
 * Copyright © 2022 Thorsten Ludewig <t.ludewig@gmail.com>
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
 * gphoto2-webapi - the gphoto2 command line tool with an embedded REST
 * server (mongoose). This header declares the camera side of the server,
 * implemented in webapi-main.c, files.c, capture.c, shutter.c, jobs.c and
 * sequence.c; the HTTP side (main loop, routing, API calls) is declared
 * in server.h.
 *
 * Overview for developers: DEVELOPMENT_WEBAPI_SERVER.md in the repository
 * root. API reference: README_WEBAPI_SERVER.md.
 *
 * Conventions
 *  - Functions return a gphoto2 result code (GP_OK = 0, negative = error,
 *    see gphoto2-result.h / gphoto2-port-result.h) unless noted.
 *  - Functions that take a struct mg_connection *c write (part of) their
 *    JSON answer as HTTP chunks to c with JSON_PRINTF; the caller sends
 *    the HTTP header before and the closing chunk after.
 *  - Everything runs in the single server thread: no locking.
 */

#ifndef GPHOTO2_WEBAPI_H
#define GPHOTO2_WEBAPI_H

#include <gphoto2/gphoto2-file.h>
#include <gphoto2/gphoto2-camera.h>
#include <gp-params.h>

#include "mongoose.h"

/* write a formatted HTTP chunk (part of a chunked JSON response) */
#define JSON_PRINTF mg_http_printf_chunk

#define MAX_IMAGE_NUMBER                65536

#ifdef WIN32
#include <io.h>
#define VERSION "2"
#endif

/* version reported by /api/version; see CHANGELOG_WEBAPI_SERVER.md */
#define WEBAPI_SERVER_VERSION "1.3.1"

/* ------------------------------------------------------------ helpers */

/* print an error message of the gphoto2 CLI (stderr) */
void cli_error_print(char *format, ...);

/* split "dir/name" relative to folder into a new folder and file name
 * (both malloc'ed, the caller frees them) */
void dissolve_filename ( const char *folder, const char *filename, char **newfolder, char **newfilename );

/* strncpy that converts to lower case and always terminates dst */
size_t strncpy_lower(char *dst, const char *src, size_t count);

/* close gp_params.camera and replace it by a new object without model and
 * port (webapi-main.c) */
int camera_renew(void);

/* ----------------------------------------------------- files (CLI parts) */

/* TRUE if the camera has data of the given type for folder/filename */
int	camera_file_exists (Camera *camera, GPContext *context,
          const char *folder, const char *filename,
          CameraFileType type);

/* download a camera file: webapi TRUE sends the bytes to c (no header),
 * otherwise saves it like the gphoto2 CLI (--filename pattern, hooks) */
int	save_file_to_file (struct mg_connection *c, Camera *camera, GPContext *context, Flags flags,
          const char *folder, const char *filename, CameraFileType type, int webapi);

/* store a downloaded CameraFile under the CLI file name pattern */
int	save_camera_file_to_file (const char *folder, const char *fn, CameraFileType type, CameraFile *file, const char *tmpname);
/* local name of the last file saved by save_camera_file_to_file() */
extern char last_saved_file[1024];

/* file/get and file/download: read "<folder>/<name>" into memory and send
 * the complete HTTP response (header + data). On an error nothing is sent,
 * the caller answers 404. download TRUE: Content-Disposition attachment */
int get_file_http_common (struct mg_connection *c, const char *arg, CameraFileType type, uint8_t download );

/* download a file (name relative to gp_params.folder, or a number range)
 * like the CLI --get-file (used by capture-image-download) */
int	get_file_common (struct mg_connection *c, const char *arg, CameraFileType type );

/* ------------------------------------------------------------ capture */

/* capture-image / capture-image-download: capture synchronously (blocks
 * the server), then report the new files (elements of the "images" JSON
 * array). download: also save them in the server's working directory */
int	capture_generic (struct mg_connection *c, CameraCaptureType type, const char *name, int download);

/* gp_camera_trigger_capture() with a CLI error message (not used by the
 * API, which uses job_start_trigger) */
int	trigger_capture (void);

/* TRUE if the shutter speed is "Bulb" (Canon EOS: only in mode M) */
int	bulb_mode_active (void);

/* ------------------------------------------- manual shutter (Canon EOS) */

/* state of the remote release as set via the API */
#define SHUTTER_STATE_RELEASED 0
#define SHUTTER_STATE_HALF     1
#define SHUTTER_STATE_FULL     2
/* automatic release of a full press without release (seconds) */
#define SHUTTER_MAX_HOLD_DEFAULT 3600

/* press half (AF + metering) and keep it; repeatable (focuses again);
 * GP_ERROR_CAMERA_BUSY while fully pressed */
int	shutter_half_press (void);

/* press fully (with AF) and keep it; released automatically after
 * max_hold_s seconds (<= 0: SHUTTER_MAX_HOLD_DEFAULT) by job_step() */
int	shutter_full_press (long max_hold_s);

/* SHUTTER_STATE_* */
int	shutter_get_state (void);

/* --------------------------------------------------------------- jobs
 *
 * Long running captures run as a "job": a state machine that job_step()
 * advances from the server main loop (at most JOB_STEP_MS per step), so
 * the server answers other requests meanwhile. The job's chunked JSON
 * response is written to the client connection while it runs and is
 * finished by the job (c->data[0] == 'J' marks it). Only one job at a
 * time. c == NULL: job without client (automatic release, sequences);
 * its output is dropped.
 */

/* TRUE while a job runs (other captures are refused with 409) */
int	job_active (void);

/* trigger-capture: trigger, then collect the new files (timeout_ms max.) */
void	job_start_trigger (struct mg_connection *c, long timeout_ms);

/* shutter/release: release; after a full press collect the new files */
void	job_start_release (struct mg_connection *c);

/* capture-bulb: bulb exposure of 'seconds' measured from the opening of
 * the shutter; the caller checks bulb_mode_active() */
void	job_start_bulb (struct mg_connection *c, int seconds);

/* one step of the running job, automatic release of a forgotten full
 * press, next image of a sequence - called after every mg_mgr_poll() */
void	job_step (void);

/* server stops: abort a sequence, end the job, release the shutter */
void	job_shutdown (void);

/* ---------------------------------------------------------- sequences
 *
 * Image sequences (/api/sequence/...): count images, each a trigger job or
 * a bulb job, with interval_ms pause between the end of one image and the
 * start of the next. Driven by job_step(); independent of any client.
 */

/* TRUE while a sequence runs (also during its pauses) */
int	seq_active (void);

/* start a sequence; GP_ERROR_CAMERA_BUSY if a job, sequence or full
 * press is active. bulb_seconds > 0: bulb exposures (caller checks
 * bulb_mode_active()). burst: trigger every interval_ms (start to start)
 * without waiting for the files; download: save them in the background */
int	seq_start (int count, long interval_ms, int bulb_seconds, int burst, int download);

/* TRUE while a burst sequence runs (it waits for camera events itself) */
int	seq_is_burst (void);

/* stop: at once during a pause, after the current image otherwise */
void	seq_stop (void);

/* ms until the next image of the sequence, -1 if none is pending */
long	seq_next_ms (void);

/* write the status JSON object of the current / last sequence as chunks */
void	seq_print_status (struct mg_connection *c);

/* ------------------------------------------------------------------
 * Shared between the modules of the camera side (not called by the API
 * handlers). All of it runs in the single server thread.
 */

/* webapi-main.c: CLI options --frames, --interval, --bulb (capture_generic) */
extern int glob_frames;
extern int glob_interval;
extern int glob_bulblength;

/* capture.c */

/* a capture is complete after this long without a new file (RAW + JPEG
 * arrive as two files) */
#define TRIGGER_IDLE_MS 1000

/* ms from now until target (negative: target is in the past) */
long	timediff_now (struct timeval *target);
/* ms since start */
long	ms_since (const struct timeval *start);
/* tv += ms */
void	timeval_add_ms (struct timeval *tv, long ms);
/* drop camera events left over from earlier actions */
void	drain_stale_events (void);
/* report one new file as element of the "images" array (filenumber 0 =
 * first element); download: also save it in the working directory */
int	save_captured_file (struct mg_connection *c, CameraFilePath *path, int download, int filenumber);

/* shutter.c: state of the remote release (written by the release job) */
extern struct timeval shutter_pressed_at;
extern int shutter_state;           /* SHUTTER_STATE_* */
extern long shutter_max_hold_ms;    /* automatic release of a full press */
/* set "eosremoterelease" (e.g. "Press Full AF", "Release") */
int	set_remote_release (const char *value);
/* TRUE if set_remote_release() used the "bulb" toggle (no "eosremoterelease") */
extern int remote_release_bulb_toggle;

/* jobs.c: start / end a job (kind JOB_* in jobs.c) */
void	job_begin (struct mg_connection *c, int kind);
void	job_finish (void);

/* sequence.c: called by the jobs */
int	seq_in_shot (void);       /* TRUE while a job of the sequence runs */
void	seq_shot_done (int result, const char *files, long exposure_ms);
void	seq_end (const char *reason);
void	seq_step (void);          /* next image after the pause */

#endif /* !defined(GPHOTO2_WEBAPI_H) */
