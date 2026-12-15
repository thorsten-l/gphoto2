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
 * sequence.c - server side image sequences (/api/sequence/...)
 *
 * 'count' images with a pause between the end of one image and the start
 * of the next; every image is a job without client (trigger or bulb).
 * Burst mode: trigger every 'interval' without waiting for the files, the
 * files are collected (and downloaded) in the background.
 * Driven by job_step(), independent of any browser.
 */

#include "webapi-common.h"

/*
 * Sequences (/api/sequence/...): 'count' images with a pause of 'interval'
 * between the end of one image and the start of the next. Each image is a
 * job (trigger-capture, or a bulb exposure of 'bulb_seconds'), started by
 * seq_step() from the main loop without a client; the camera settings
 * (Tv, Av, ISO, ...) are set by the client before the start.
 * The state and the files of all images are kept for /api/sequence/status
 * until the next start. A stop request ends a pause at once, a running
 * image is finished first.
 *
 * Burst (?burst=1): no jobs. seq_step() takes an image every 'interval'
 * (start to start, 0 = as fast as the camera takes them) without waiting
 * for its files. Between the images it reads the camera events: new files
 * go into a queue and, with ?download=1, are saved in the working
 * directory of the server one per step, only while no image is due (a
 * long download delays the next image). After the last image (or a stop)
 * the sequence collects the remaining files and ends when the queue is
 * empty and no file arrived for BURST_IDLE_MS. The files are not assigned
 * to the images: they are listed in "files".
 *
 * Canon EOS: gp_camera_trigger_capture() discards all camera events not
 * yet read, also the "file added" of the previous image (with capture
 * target "Internal RAM" the camera then waits forever for the download of
 * that file and stays busy). So a burst uses the remote release instead
 * ("eosremoterelease", which keeps the events): "Press Full MF" and
 * "Release" at once - the camera takes the image without autofocus (focus
 * before the burst, e.g. with a half press). Releasing a "Press Full AF"
 * before the autofocus is done loses the image, and the camera does not
 * reliably report when it is done. A busy camera refuses the press
 * (GP_ERROR_CAMERA_BUSY): retried after BURST_BUSY_RETRY_MS. Other cameras
 * use gp_camera_trigger_capture(). Some of them answer OK without taking an
 * image while they are busy, and their trigger discards file events not
 * read yet (Panasonic DC-GH5), so the next image is triggered only after
 * all files of the previous one were reported: the number of files per
 * image (e.g. 2 for RAW + JPEG) is learned from the first image (no new
 * file for TRIGGER_IDLE_MS). At the latest after BURST_FILE_WAIT_MS.
 */
#define SEQ_IDLE    0
#define SEQ_WAIT    1 /* pause before the next image */
#define SEQ_SHOT    2 /* a job is running */
#define SEQ_COLLECT 3 /* burst: collect / download the remaining files */

/* the camera may still be busy writing the last image (PTP DeviceBusy) */
#define SEQ_BUSY_RETRY_MS 500
#define SEQ_BUSY_RETRIES 30
/* max. time to wait for the files of a triggered image (Tv up to 30 s) */
#define SEQ_TRIGGER_TIMEOUT_MS 60000L

/* burst */
#define BURST_STEP_MS 50          /* max. wait for a camera event per step */
#define BURST_BUSY_RETRY_MS 100   /* camera busy (buffer full): retry */
#define BURST_BUSY_MAX_MS 30000L  /* give up an image after this long busy */
#define BURST_FILE_WAIT_MS 60000L /* not EOS: max. wait for a file of the previous image */
#define BURST_IDLE_MS 3000L       /* end: no new file for this long */
#define BURST_COLLECT_MAX_MS 300000L /* end at the latest after the last trigger */
#define BURST_QUEUE_MAX 512

struct jbuf
{
  char *b;
  size_t len, size;
};

static struct
{
  int state, count, done, bulb_seconds, retries, stop_requested, result;
  int burst, download, nfiles, q_head, q_len, dropped;
  int eos;           /* burst with the Canon EOS remote release */
  int awaiting_file;  /* not EOS: files of the last image still missing */
  int files_per_image, files_since_trigger; /* not EOS (0: not learned yet) */
  struct timeval last_file;
  long interval_ms;
  struct timeval started, shot_started, next_at, ended, last_activity, collect_started;
  const char *end_reason;  /* NULL while running or before the first start */
  const char *burst_end;   /* burst: reason after the collect phase */
  struct jbuf shots;       /* JSON array elements */
  struct jbuf files;       /* burst: JSON array elements */
  CameraFilePath queue[BURST_QUEUE_MAX]; /* burst: files to download */
} seq;

int seq_active(void)
{
  return seq.state != SEQ_IDLE;
}

int
seq_in_shot(void)
{
  return seq.state == SEQ_SHOT;
}

int
seq_is_burst(void)
{
  return seq_active() && seq.burst;
}

static void
jb_append(struct jbuf *j, const char *fmt, ...)
{
  va_list ap;
  int n;

  for (;;)
  {
    size_t room = j->size - j->len;
    va_start(ap, fmt);
    n = vsnprintf(j->b ? j->b + j->len : NULL, j->b ? room : 0, fmt, ap);
    va_end(ap);
    if (n < 0)
      return;
    if (j->b != NULL && (size_t)n < room)
    {
      j->len += n;
      return;
    }
    {
      size_t size = j->size + n + 4096;
      char *b = realloc(j->b, size);
      if (b == NULL)
        return;
      j->b = b;
      j->size = size;
    }
  }
}

void
seq_end(const char *reason)
{
  seq.state = SEQ_IDLE;
  seq.end_reason = reason;
  gettimeofday(&seq.ended, NULL);
  if (seq.burst)
    printf("sequence: burst %s after %d / %d images, %d files\n", reason, seq.done, seq.count, seq.nfiles);
  else
    printf("sequence: %s after %d / %d images\n", reason, seq.done, seq.count);
  fflush(stdout);
}

int seq_start(int count, long interval_ms, int bulb_seconds, int burst, int download)
{
  if (seq_active() || job_active() || shutter_state == SHUTTER_STATE_FULL)
    return GP_ERROR_CAMERA_BUSY;

  free(seq.shots.b);
  free(seq.files.b);
  memset(&seq, 0, sizeof(seq));
  seq.count = count;
  seq.interval_ms = interval_ms;
  seq.bulb_seconds = bulb_seconds;
  seq.burst = burst;
  seq.download = burst && download;
  seq.result = GP_OK;
  gettimeofday(&seq.started, NULL);
  seq.next_at = seq.started; /* first image at once */
  seq.last_activity = seq.started;
  seq.state = SEQ_WAIT;

  if (shutter_state == SHUTTER_STATE_HALF)
  {
    set_remote_release("Release Half");
    shutter_state = SHUTTER_STATE_RELEASED;
  }
  if (burst)
  {
    CameraWidget *widget = NULL;
    drain_stale_events();
    if (gp_camera_get_single_config(gp_params.camera, "eosremoterelease", &widget, gp_params.context) == GP_OK)
    {
      seq.eos = TRUE;
      gp_widget_free(widget);
    }
  }

  if (burst)
    printf("sequence: burst, %d images every %ld ms%s%s\n", count, interval_ms,
           seq.download ? ", download" : "", seq.eos ? ", EOS remote release" : "");
  else
    printf("sequence: %d images, pause %ld ms, %s\n", count, interval_ms,
           bulb_seconds > 0 ? "bulb" : "trigger");
  fflush(stdout);
  return GP_OK;
}

/* burst: no more triggers, collect the remaining files */
static void
burst_collect(const char *reason)
{
  seq.state = SEQ_COLLECT;
  seq.burst_end = reason;
  gettimeofday(&seq.collect_started, NULL);
  seq.last_activity = seq.collect_started;
}

void seq_stop(void)
{
  if (seq.burst)
  {
    seq.stop_requested = TRUE;
    if (seq.state == SEQ_WAIT)
      burst_collect("aborted");
  }
  else if (seq.state == SEQ_WAIT)
    seq_end("aborted");
  else if (seq.state == SEQ_SHOT)
    seq.stop_requested = TRUE;
}

/* called by job_finish() for the job of an image */
void
seq_shot_done(int result, const char *files, long exposure_ms)
{
  if (result == GP_ERROR_CAMERA_BUSY && files[0] == 0 &&
      seq.retries < SEQ_BUSY_RETRIES && !seq.stop_requested)
  {
    /* camera still busy with the last image: try again soon */
    seq.retries++;
    seq.state = SEQ_WAIT;
    gettimeofday(&seq.next_at, NULL);
    timeval_add_ms(&seq.next_at, SEQ_BUSY_RETRY_MS);
    return;
  }

  seq.retries = 0;
  seq.done++;
  jb_append(&seq.shots, "%s{\"index\":%d,\"started_ms\":%ld,\"duration_ms\":%ld,\"files\":[%s]",
            seq.done > 1 ? "," : "", seq.done,
            -timediff_now(&seq.started) - ms_since(&seq.shot_started),
            ms_since(&seq.shot_started), files);
  if (exposure_ms >= 0)
    jb_append(&seq.shots, ",\"exposure_ms\":%ld", exposure_ms);
  jb_append(&seq.shots, ",\"return_code\":%d}", result);

  if (result != GP_OK)
  {
    seq.result = result;
    seq_end("error");
  }
  else if (seq.done >= seq.count)
    seq_end("done");
  else if (seq.stop_requested)
    seq_end("aborted");
  else
  {
    seq.state = SEQ_WAIT;
    gettimeofday(&seq.next_at, NULL);
    timeval_add_ms(&seq.next_at, seq.interval_ms);
  }
}

/* burst: list one file in "files" */
static void
burst_note_file(const CameraFilePath *path, int downloaded, const char *local, int result)
{
  jb_append(&seq.files, "%s{\"path\":\"%s%s%s\",\"downloaded\":%s",
            seq.nfiles > 0 ? "," : "", path->folder,
            strcmp(path->folder, "/") == 0 ? "" : "/", path->name,
            downloaded ? "true" : "false");
  if (local != NULL)
    jb_append(&seq.files, ",\"local_file\":\"%s\"", local);
  jb_append(&seq.files, ",\"return_code\":%d}", result);
  seq.nfiles++;
}

/* burst: save the oldest queued file in the working directory */
static void
burst_download_one(void)
{
  CameraFilePath *path = &seq.queue[seq.q_head];
  int r;

  r = save_file_to_file(NULL, gp_params.camera, gp_params.context, gp_params.flags,
                        path->folder, path->name, GP_FILE_TYPE_NORMAL, FALSE);
  if (r == GP_OK && !(gp_params.flags & FLAGS_KEEP))
    r = delete_file_action(&gp_params, path->folder, path->name);
  if (r != GP_OK)
  {
    printf("sequence: download of %s/%s failed (%d)\n", path->folder, path->name, r);
    fflush(stdout);
  }
  burst_note_file(path, r == GP_OK, r == GP_OK ? last_saved_file : NULL, r);
  seq.q_head = (seq.q_head + 1) % BURST_QUEUE_MAX;
  seq.q_len--;
  gettimeofday(&seq.last_activity, NULL);
}

/* burst: one image is done (taken, or failed with result) */
static void
burst_shot_done(int result, long trigger_ms)
{
  seq.done++;
  jb_append(&seq.shots, "%s{\"index\":%d,\"started_ms\":%ld,\"trigger_ms\":%ld,\"busy_retries\":%d,\"return_code\":%d}",
            seq.done > 1 ? "," : "", seq.done,
            -timediff_now(&seq.started) - ms_since(&seq.shot_started),
            trigger_ms, seq.retries, result);
  seq.retries = 0;
  gettimeofday(&seq.last_activity, NULL);

  if (result != GP_OK)
  {
    seq.result = result;
    burst_collect("error");
  }
  else if (seq.done >= seq.count)
    burst_collect("done");
  else if (seq.stop_requested)
    burst_collect("aborted");
  else
  {
    /* start to start */
    seq.next_at = seq.shot_started;
    timeval_add_ms(&seq.next_at, seq.interval_ms);
  }
}

/* burst: take the next image */
static void
burst_trigger(void)
{
  struct timeval t0;
  long trigger_ms;
  int r;

  if (seq.retries == 0)
    gettimeofday(&seq.shot_started, NULL);

  if (seq.eos)
  {
    /* a busy camera refuses the press (GP_ERROR_CAMERA_BUSY) */
    gettimeofday(&t0, NULL);
    r = set_remote_release("Press Full MF");
    if (r == GP_OK)
    {
      set_remote_release("Release");
      burst_shot_done(GP_OK, ms_since(&t0));
      return;
    }
  }
  else
  {
    if (seq.awaiting_file && seq.files_per_image == 0 && seq.files_since_trigger > 0 &&
        ms_since(&seq.last_file) >= TRIGGER_IDLE_MS)
    {
      /* first image complete: learn the number of files per image */
      seq.files_per_image = seq.files_since_trigger;
      seq.awaiting_file = FALSE;
    }
    if (seq.awaiting_file && ms_since(&seq.last_activity) < BURST_FILE_WAIT_MS)
    {
      /* the camera has not reported all files of the previous image yet */
      gettimeofday(&seq.next_at, NULL);
      timeval_add_ms(&seq.next_at, BURST_STEP_MS);
      return;
    }
    gettimeofday(&t0, NULL);
    r = gp_camera_trigger_capture(gp_params.camera, gp_params.context);
    trigger_ms = ms_since(&t0);
    if (r == GP_OK)
    {
      seq.awaiting_file = TRUE;
      seq.files_since_trigger = 0;
      burst_shot_done(GP_OK, trigger_ms);
      return;
    }
  }

  if (r == GP_ERROR_CAMERA_BUSY && ms_since(&seq.shot_started) < BURST_BUSY_MAX_MS)
  {
    /* buffer full / still writing: try again */
    seq.retries++;
    gettimeofday(&seq.next_at, NULL);
    timeval_add_ms(&seq.next_at, BURST_BUSY_RETRY_MS);
    return;
  }
  burst_shot_done(r, -1);
}

/* burst: handle one camera event (new files) */
static void
burst_event(CameraEventType evtype, void *data)
{
  CameraFilePath *path = (CameraFilePath *)data;

  if (evtype != GP_EVENT_FILE_ADDED || path == NULL)
    return;
  gettimeofday(&seq.last_activity, NULL);
  seq.last_file = seq.last_activity;
  seq.files_since_trigger++;
  if (seq.files_per_image > 0 && seq.files_since_trigger >= seq.files_per_image)
    seq.awaiting_file = FALSE;
  if (!seq.download)
    burst_note_file(path, FALSE, NULL, GP_OK);
  else if (seq.q_len < BURST_QUEUE_MAX)
  {
    seq.queue[(seq.q_head + seq.q_len) % BURST_QUEUE_MAX] = *path;
    seq.q_len++;
  }
  else
  {
    seq.dropped++;
    burst_note_file(path, FALSE, NULL, GP_ERROR_NO_MEMORY);
  }
}

static void
burst_step(void)
{
  CameraEventType evtype = GP_EVENT_UNKNOWN;
  void *data = NULL;
  long wait = BURST_STEP_MS;
  int r;

  if (seq.state == SEQ_WAIT)
  {
    long due = timediff_now(&seq.next_at);
    if (due <= 0)
    {
      burst_trigger();
      return; /* give the main loop a chance */
    }
    if (due < wait)
      wait = due;
  }

  /* one download per step, only while no image is due */
  if (seq.q_len > 0)
  {
    burst_download_one();
    return;
  }

  if (seq.state == SEQ_COLLECT &&
      (ms_since(&seq.last_activity) >= BURST_IDLE_MS ||
       ms_since(&seq.collect_started) >= BURST_COLLECT_MAX_MS))
  {
    seq_end(seq.burst_end);
    return;
  }

  r = gp_camera_wait_for_event(gp_params.camera, wait, &evtype, &data, gp_params.context);
  if (r != GP_OK)
  {
    seq.result = r;
    seq_end("error");
    return;
  }
  burst_event(evtype, data);
  if (evtype != GP_EVENT_TIMEOUT && evtype != GP_EVENT_CAPTURE_COMPLETE)
    free(data);
}

void
seq_step(void)
{
  if (seq.burst && (seq.state == SEQ_WAIT || seq.state == SEQ_COLLECT))
  {
    burst_step();
    return;
  }

  if (seq.state != SEQ_WAIT || timediff_now(&seq.next_at) > 0)
    return;

  if (seq.retries == 0)
    gettimeofday(&seq.shot_started, NULL);
  seq.state = SEQ_SHOT; /* job_begin() marks the job as image of the sequence */
  if (seq.bulb_seconds > 0)
    job_start_bulb(NULL, seq.bulb_seconds);
  else
    job_start_trigger(NULL, SEQ_TRIGGER_TIMEOUT_MS);
}

/* ms until the next image, -1 if none is pending */
long seq_next_ms(void)
{
  long ms;

  if (seq.state != SEQ_WAIT)
    return -1;
  ms = timediff_now(&seq.next_at);
  return ms > 0 ? ms : 0;
}

void seq_print_status(struct mg_connection *c)
{
  static const char *phases[] = {"idle", "wait", "shot", "collect"};
  long elapsed = seq.started.tv_sec == 0 ? 0
                 : (seq_active() ? ms_since(&seq.started)
                                 : (seq.ended.tv_sec - seq.started.tv_sec) * 1000L +
                                       (seq.ended.tv_usec - seq.started.tv_usec) / 1000L);

  JSON_PRINTF(c, "{\"running\":%s,\"phase\":\"%s\",", seq_active() ? "true" : "false", phases[seq.state]);
  if (seq.end_reason != NULL)
    JSON_PRINTF(c, "\"end\":\"%s\",", seq.end_reason);
  else
    JSON_PRINTF(c, "\"end\":null,");
  JSON_PRINTF(c, "\"count\":%d,\"done\":%d,\"interval_ms\":%ld,\"bulb_seconds\":%d,"
                 "\"burst\":%s,\"download\":%s,"
                 "\"stop_requested\":%s,\"elapsed_ms\":%ld,\"next_image_in_ms\":%ld,\"shots\":[",
              seq.count, seq.done, seq.interval_ms, seq.bulb_seconds,
              seq.burst ? "true" : "false", seq.download ? "true" : "false",
              seq.stop_requested ? "true" : "false", elapsed, seq_next_ms());
  if (seq.shots.len > 0)
    mg_http_write_chunk(c, seq.shots.b, seq.shots.len);
  JSON_PRINTF(c, "]");
  if (seq.burst)
  {
    char *cwd = getcwd(NULL, 0);
    JSON_PRINTF(c, ",\"files\":[");
    if (seq.files.len > 0)
      mg_http_write_chunk(c, seq.files.b, seq.files.len);
    JSON_PRINTF(c, "],\"file_count\":%d,\"pending_downloads\":%d,\"dropped\":%d",
                seq.nfiles + seq.q_len, seq.q_len, seq.dropped);
    if (seq.download && cwd != NULL)
      JSON_PRINTF(c, ",\"local_folder\":\"%s\"", cwd);
    free(cwd);
  }
  JSON_PRINTF(c, ",\"return_code\":%d}\n", seq.result);
}
