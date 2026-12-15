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
 * jobs.c - long running captures as jobs of the server main loop
 *
 * trigger-capture, capture-bulb and shutter/release (after a full press)
 * run as a state machine that job_step() advances from the main loop in
 * steps of at most JOB_STEP_MS, so the server answers other requests
 * meanwhile. The chunked JSON response stays open (c->data[0] == 'J')
 * until the job is finished. See DEVELOPMENT_WEBAPI_SERVER.md.
 */

#include "webapi-common.h"

/*
 * Jobs: long running camera actions (trigger-capture, shutter/release,
 * capture-bulb) run step by step in the server main loop (job_step), so the
 * server answers other requests meanwhile (shutter/state, config, file, ...).
 * The HTTP response is a chunked JSON response: the header and the start
 * are sent at once, the files while they arrive, the rest at the end.
 * Only one job at a time (job_active()); if the client closes the
 * connection, the job still runs to the end (e.g. to release the shutter)
 * and its output goes to job_sink.
 */
#define JOB_NONE    0
#define JOB_TRIGGER 1
#define JOB_RELEASE 2
#define JOB_BULB    3

#define JOB_PHASE_BULB_OPEN   0 /* pressed, waiting for the shutter to open */
#define JOB_PHASE_BULB_EXPOSE 1 /* shutter open */
#define JOB_PHASE_COLLECT     2 /* waiting for the new files */

/* max. time a job step waits for camera events (= max. delay of requests) */
#define JOB_STEP_MS 50

/* max. time between "press" and the opening of the shutter (autofocus) */
#define BULB_OPEN_TIMEOUT_MS 15000
/* fallback, if the camera does not report the last counter in time */
#define BULB_RELEASE_SLACK_MS 250
/* the last part of an exposure blocks the server: a request handled then
 * would delay the release and lengthen the exposure */
#define BULB_EXCLUSIVE_MS 1500

static const char *job_http_header = "HTTP/1.1 200 OK\r\n"
                                     "Access-Control-Allow-Origin: *\r\n"
                                     "Content-Type: application/json\r\n"
                                     "Transfer-Encoding: chunked\r\n\r\n";

static struct
{
  int kind, phase, result, filenumber;
  unsigned long conn_id;              /* 0: no client (auto release) */
  struct timeval started;             /* bulb: time of the press command */
  struct timeval deadline, idle_deadline;
  int seconds;                        /* bulb */
  long open_ms, exposure_ms;          /* bulb, -1 = unknown */
  int released_from;                  /* release */
  long held_ms;                       /* release */
  int seq;                            /* shot of a sequence */
  char files[1024];                   /* JSON strings of the new files */
} job;

static struct mg_connection job_sink; /* output of a job without client */
static struct mg_mgr *job_mgr = NULL;


/* remember a new file of the job (for sequences) */
static void
job_note_file(const CameraFilePath *path)
{
  size_t len = strlen(job.files);
  snprintf(job.files + len, sizeof(job.files) - len, "%s\"%s%s%s\"",
           len > 0 ? "," : "", path->folder,
           strcmp(path->folder, "/") == 0 ? "" : "/", path->name);
}

int job_active(void)
{
  return job.kind != JOB_NONE;
}

static struct mg_connection *
job_conn(void)
{
  struct mg_connection *c;

  if (job.conn_id != 0 && job_mgr != NULL)
    for (c = job_mgr->conns; c != NULL; c = c->next)
      if (c->id == job.conn_id && !c->is_closing)
        return c;
  return &job_sink;
}

void
job_begin(struct mg_connection *c, int kind)
{
  memset(&job, 0, sizeof(job));
  job.kind = kind;
  job.result = GP_OK;
  job.open_ms = job.exposure_ms = job.held_ms = -1;
  job.seq = seq_in_shot();
  gettimeofday(&job.started, NULL);

  if (c != NULL)
  {
    job_mgr = c->mgr;
    job.conn_id = c->id;
    c->data[0] = 'J'; /* response in progress, see fn() in router.c */
  }
  c = job_conn();
  mg_printf(c, "%s", job_http_header);
  JSON_PRINTF(c, "{ \"images\":[");
}

void
job_finish(void)
{
  static const char *names[] = {"released", "half", "full"};
  struct mg_connection *c = job_conn();

  switch (job.kind)
  {
  case JOB_RELEASE:
    JSON_PRINTF(c, "],\"released_from\":\"%s\",\"held_ms\":%ld,\"return_code\":%d}\n",
                names[job.released_from], job.held_ms, job.result);
    break;
  case JOB_BULB:
    JSON_PRINTF(c, "],\"seconds\":%d,\"shutter_open_delay_ms\":%ld,\"exposure_ms\":%ld",
                job.seconds, job.open_ms, job.exposure_ms);
    if (job.result == GP_ERROR_TIMEOUT && job.open_ms < 0)
      JSON_PRINTF(c, ",\"error_message\":\"shutter did not open - autofocus failed?\"");
    JSON_PRINTF(c, ",\"return_code\":%d}\n", job.result);
    break;
  default:
    JSON_PRINTF(c, "],\"return_code\":%d}\n", job.result);
    break;
  }
  JSON_PRINTF(c, ""); /* last chunk: response done (clears c->pfn_data) */

  c->data[0] = 0;
  if (c == &job_sink)
    mg_iobuf_free(&job_sink.send);
  job.kind = JOB_NONE;

  if (job.seq)
  {
    job.seq = 0;
    seq_shot_done(job.result, job.files, job.exposure_ms);
  }
}

static void
job_collect(long timeout_ms)
{
  job.phase = JOB_PHASE_COLLECT;
  gettimeofday(&job.deadline, NULL);
  timeval_add_ms(&job.deadline, timeout_ms);
}

/* trigger-capture: trigger, then report the new files */
void job_start_trigger(struct mg_connection *c, long timeout_ms)
{
  job_begin(c, JOB_TRIGGER);
  drain_stale_events();
  job.result = gp_camera_trigger_capture(gp_params.camera, gp_params.context);
  if (job.result != GP_OK)
    job_finish();
  else
    job_collect(timeout_ms);
}

/* shutter/release: after a full press report the new files.
 * c == NULL: automatic release (no client) */
void job_start_release(struct mg_connection *c)
{
  int state = shutter_state;
  long held_ms = (state == SHUTTER_STATE_FULL) ? ms_since(&shutter_pressed_at) : -1;

  shutter_state = SHUTTER_STATE_RELEASED;
  job_begin(c, JOB_RELEASE);
  job.released_from = state;
  job.held_ms = held_ms;

  job.result = set_remote_release("Release");
  if (job.result != GP_OK || state != SHUTTER_STATE_FULL)
    job_finish(); /* only focused (or nothing pressed): no image */
  else
    job_collect(30000L);
}

/*
 * capture-bulb: long exposure for Canon EOS bodies without the BulbStart
 * command (e.g. EOS 550D): press the remote release (with AF), keep it
 * pressed and release it after 'seconds'.
 *
 * The shutter opens only after the camera has focused, so the exposure time
 * is measured from the opening of the shutter, not from the press command:
 * while the shutter is open the camera sends "BulbExposureTime <n>" events,
 * n = full seconds since the opening ("0" = shutter opened). Each event
 * gives open <= now - n (events may arrive late, so use the earliest).
 *
 * The camera writes its last counter value as EXIF ExposureTime, so release
 * as soon as the counter reaches 'seconds' (about 20-40 ms after the exact
 * time); fall back to open + seconds + BULB_RELEASE_SLACK_MS.
 *
 * Then collect the files; with long exposure noise reduction the camera
 * needs about as long again before it writes them.
 * The caller has to make sure bulb_mode_active() is TRUE.
 */
void job_start_bulb(struct mg_connection *c, int seconds)
{
  job_begin(c, JOB_BULB);
  job.seconds = seconds;
  job.phase = JOB_PHASE_BULB_OPEN;
  drain_stale_events();

  job.result = set_remote_release("Press Full AF");
  gettimeofday(&job.started, NULL);
  if (job.result != GP_OK)
    job_finish();
  else if (remote_release_bulb_toggle)
  {
    /* "bulb" toggle: the shutter opens at once, no exposure counter */
    job.open_ms = 0;
    job.phase = JOB_PHASE_BULB_EXPOSE;
  }
}

static void
job_bulb_release(void)
{
  int release_result = set_remote_release("Release");
  /* the shutter closes while the command is processed: take the time after it */
  long released_ms = ms_since(&job.started);

  printf("bulb: %d s requested, shutter open %ld ms after press, released after %ld ms\n",
         job.seconds, job.open_ms, released_ms - job.open_ms);
  fflush(stdout);

  if (job.open_ms >= 0)
    job.exposure_ms = released_ms - job.open_ms;
  if (job.result == GP_OK)
    job.result = release_result;

  if (job.result != GP_OK)
    job_finish();
  else
    job_collect((job.seconds < 30 ? 30 : job.seconds) * 1000L + 10000L);
}

/* handle one event during the exposure; TRUE: counter reached 'seconds' */
static int
job_bulb_event(CameraEventType evtype, void *data)
{
  int counter_done = FALSE;

  if (evtype == GP_EVENT_UNKNOWN && data != NULL)
  {
    unsigned int n;
    if (sscanf((const char *)data, "BulbExposureTime %u", &n) == 1)
    {
      long estimate = ms_since(&job.started) - n * 1000L;
      if (estimate < 0)
        estimate = 0;
      if (job.open_ms < 0 || estimate < job.open_ms)
        job.open_ms = estimate;
      job.phase = JOB_PHASE_BULB_EXPOSE;
      counter_done = (n >= (unsigned int)job.seconds);
    }
  }
  else if (evtype == GP_EVENT_FILE_ADDED)
  {
    int r = save_captured_file(job_conn(), (CameraFilePath *)data, 0, job.filenumber++);
    if (r == GP_OK)
      job_note_file((CameraFilePath *)data);
    else if (job.result == GP_OK)
      job.result = r;
  }
  free(data);
  return counter_done;
}

static void
job_step_bulb(void)
{
  for (;;)
  {
    CameraEventType evtype = GP_EVENT_UNKNOWN;
    void *data = NULL;
    long now_ms = ms_since(&job.started);
    long waittime;
    int exclusive = FALSE;

    if (job.phase == JOB_PHASE_BULB_OPEN)
    {
      if (now_ms >= BULB_OPEN_TIMEOUT_MS)
      {
        job.result = GP_ERROR_TIMEOUT; /* shutter did not open (no focus?) */
        job_bulb_release();
        return;
      }
      waittime = JOB_STEP_MS;
    }
    else
    {
      waittime = job.open_ms + job.seconds * 1000L - now_ms;
      if (!remote_release_bulb_toggle)
        waittime += BULB_RELEASE_SLACK_MS;
      if (waittime <= 0)
      {
        job_bulb_release();
        return;
      }
      exclusive = (waittime <= BULB_EXCLUSIVE_MS);
      if (waittime > JOB_STEP_MS)
        waittime = JOB_STEP_MS;
    }

    if (gp_camera_wait_for_event(gp_params.camera, waittime, &evtype, &data, gp_params.context) != GP_OK)
    {
      job.result = GP_ERROR;
      job_bulb_release();
      return;
    }

    if (job_bulb_event(evtype, data) || job.result != GP_OK)
    {
      job_bulb_release();
      return;
    }

    /* outside the last part give the main loop a chance to handle requests */
    if (!exclusive)
      return;
  }
}

static void
job_step_collect(void)
{
  CameraEventType evtype = GP_EVENT_UNKNOWN;
  void *data = NULL;
  long waittime = timediff_now(&job.deadline);
  int r;

  if (job.filenumber > 0)
  {
    long idle = timediff_now(&job.idle_deadline);
    if (idle < waittime)
      waittime = idle;
  }
  if (waittime <= 0)
  {
    job_finish();
    return;
  }
  if (waittime > JOB_STEP_MS)
    waittime = JOB_STEP_MS;

  r = gp_camera_wait_for_event(gp_params.camera, waittime, &evtype, &data, gp_params.context);
  if (r != GP_OK)
  {
    job.result = r;
    job_finish();
    return;
  }

  if (evtype == GP_EVENT_FILE_ADDED)
  {
    r = save_captured_file(job_conn(), (CameraFilePath *)data, 0, job.filenumber++);
    if (r == GP_OK)
      job_note_file((CameraFilePath *)data);
    free(data);
    if (r != GP_OK)
    {
      job.result = r;
      job_finish();
      return;
    }
    gettimeofday(&job.idle_deadline, NULL);
    timeval_add_ms(&job.idle_deadline, TRIGGER_IDLE_MS);
  }
  else if (evtype != GP_EVENT_TIMEOUT && evtype != GP_EVENT_CAPTURE_COMPLETE)
  {
    free(data);
  }
}

/* called from the server main loop: one step of the running job (at most
 * JOB_STEP_MS, except the last part of a bulb exposure), automatic release
 * of a forgotten full press */

void job_step(void)
{
  if (job.kind == JOB_NONE)
  {
    seq_step();
    if (job.kind != JOB_NONE)
      return;
    if (shutter_state == SHUTTER_STATE_FULL && ms_since(&shutter_pressed_at) > shutter_max_hold_ms)
    {
      printf("shutter: automatic release after %ld s (full press without release)\n",
             shutter_max_hold_ms / 1000);
      fflush(stdout);
      job_start_release(NULL);
    }
    return;
  }

  if (job.kind == JOB_BULB && job.phase != JOB_PHASE_COLLECT)
    job_step_bulb();
  else
    job_step_collect();
}

/* server stops: end a running job and release the shutter */

void job_shutdown(void)
{
  if (seq_active())
    seq_end("aborted");

  if (job.kind == JOB_BULB && job.phase != JOB_PHASE_COLLECT)
  {
    job_bulb_release();
  }
  else if (job.kind == JOB_NONE && shutter_state != SHUTTER_STATE_RELEASED)
  {
    printf("shutter: released (server stops)\n");
    set_remote_release("Release");
    shutter_state = SHUTTER_STATE_RELEASED;
  }
  if (job.kind != JOB_NONE)
  {
    if (job.result == GP_OK)
      job.result = GP_ERROR_CANCEL;
    job_finish();
  }
}
