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
 */
#define SEQ_IDLE 0
#define SEQ_WAIT 1 /* pause before the next image */
#define SEQ_SHOT 2 /* a job is running */

/* the camera may still be busy writing the last image (PTP DeviceBusy) */
#define SEQ_BUSY_RETRY_MS 500
#define SEQ_BUSY_RETRIES 30
/* max. time to wait for the files of a triggered image (Tv up to 30 s) */
#define SEQ_TRIGGER_TIMEOUT_MS 60000L

static struct
{
  int state, count, done, bulb_seconds, retries, stop_requested, result;
  long interval_ms;
  struct timeval started, shot_started, next_at, ended;
  const char *end_reason; /* NULL while running or before the first start */
  char *shots;            /* JSON array elements */
  size_t shots_len, shots_size;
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

static void
seq_append(const char *fmt, ...)
{
  va_list ap;
  int n;

  for (;;)
  {
    size_t room = seq.shots_size - seq.shots_len;
    va_start(ap, fmt);
    n = vsnprintf(seq.shots ? seq.shots + seq.shots_len : NULL, seq.shots ? room : 0, fmt, ap);
    va_end(ap);
    if (n < 0)
      return;
    if (seq.shots != NULL && (size_t)n < room)
    {
      seq.shots_len += n;
      return;
    }
    {
      size_t size = seq.shots_size + n + 4096;
      char *b = realloc(seq.shots, size);
      if (b == NULL)
        return;
      seq.shots = b;
      seq.shots_size = size;
    }
  }
}

void
seq_end(const char *reason)
{
  seq.state = SEQ_IDLE;
  seq.end_reason = reason;
  gettimeofday(&seq.ended, NULL);
  printf("sequence: %s after %d / %d images\n", reason, seq.done, seq.count);
  fflush(stdout);
}

int seq_start(int count, long interval_ms, int bulb_seconds)
{
  if (seq_active() || job_active() || shutter_state == SHUTTER_STATE_FULL)
    return GP_ERROR_CAMERA_BUSY;

  free(seq.shots);
  memset(&seq, 0, sizeof(seq));
  seq.count = count;
  seq.interval_ms = interval_ms;
  seq.bulb_seconds = bulb_seconds;
  seq.result = GP_OK;
  gettimeofday(&seq.started, NULL);
  seq.next_at = seq.started; /* first image at once */
  seq.state = SEQ_WAIT;

  if (shutter_state == SHUTTER_STATE_HALF)
  {
    set_remote_release("Release Half");
    shutter_state = SHUTTER_STATE_RELEASED;
  }

  printf("sequence: %d images, pause %ld ms, %s\n", count, interval_ms,
         bulb_seconds > 0 ? "bulb" : "trigger");
  fflush(stdout);
  return GP_OK;
}

void seq_stop(void)
{
  if (seq.state == SEQ_WAIT)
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
  seq_append("%s{\"index\":%d,\"started_ms\":%ld,\"duration_ms\":%ld,\"files\":[%s]",
             seq.done > 1 ? "," : "", seq.done,
             -timediff_now(&seq.started) - ms_since(&seq.shot_started),
             ms_since(&seq.shot_started), files);
  if (exposure_ms >= 0)
    seq_append(",\"exposure_ms\":%ld", exposure_ms);
  seq_append(",\"return_code\":%d}", result);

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

void
seq_step(void)
{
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
  static const char *phases[] = {"idle", "wait", "shot"};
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
                 "\"stop_requested\":%s,\"elapsed_ms\":%ld,\"next_image_in_ms\":%ld,\"shots\":[",
              seq.count, seq.done, seq.interval_ms, seq.bulb_seconds,
              seq.stop_requested ? "true" : "false", elapsed, seq_next_ms());
  if (seq.shots_len > 0)
    mg_http_write_chunk(c, seq.shots, seq.shots_len);
  JSON_PRINTF(c, "],\"return_code\":%d}\n", seq.result);
}
