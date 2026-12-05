// SPDX-License-Identifier: GPL-3.0-only
//
// Moonlight-compatible streaming smoke test client built on moonlight-common-c.
//
// moonlight-common-c does not speak HTTP; the /launch request is made by
// pair.py, which prints the RTSP session URL and the rikey/rikeyid that this
// program needs.  This program performs the RTSP handshake, starts the video,
// audio, control and input streams, dumps the H.264 stream to a file, counts
// frames / IDRs / Opus packets, sends a few controller events and requests an
// IDR frame, then stops.
//
// Usage:
//   stream_test --addr <console-ip> --rtsp-url rtsp://<console-ip>:48010 \
//       --rikey <32 hex> --rikeyid <int> --appversion 7.1.431.-1 \
//       --gfe 3.23.0.74 --codec-mode 1 --out out/moonlight-test.h264 \
//       [--duration 20] [--bitrate 6000] [--audio-out file.s16] [--no-encryption]
//       [--timing-log file.csv] [--ui-ticks N [--tick-interval-ms 1500] [--tick-hold-ms 120]
//       [--tick-kind dpad|ps|back] [--tick-seq right,cross,...] [--tick-start S]] [--tick-plan] [--no-script] [--hevc] [--hevc10]
//       [--surround 51|71]
//       [--touch-motion] [--kbm-seq step,step,... [--tick-start S] [--tick-interval-ms N] [--tick-hold-ms N]]
//       [--packet-size N] [--rfi]
//
// --touch-motion announces a controller with touchpad and sensors and, from 3 s on, moves two fingers without a click and
// sends a few seconds of motion. Whatever is in front on the console receives this as input.
// --timing-log writes one CSV line per video frame / audio packet / input press on a common monotonic microsecond
// clock, --ui-ticks presses D-pad RIGHT/LEFT (or the PS button, or Select) N times after the startup input, --no-script skips
// the scripted startup input (see tools/moonlight/av_sync.py, README).
// --tick-seq runs steps in turn, each a tick: buttons joined by '+' with an optional :<ms> hold (up+triangle:2500),
// wait:<ms>, keep:<buttons> (held under the later steps) and drop:<buttons>; names in step_names[], sticks lx+ .. ry-
// (full deflection, + is right and up), l2 and r2 (full trigger). Without --ui-ticks each step runs once.
// --tick-plan prints the parsed steps with their times and exits without connecting.
// --kbm-seq sends keyboard and mouse events, one step per tick interval from --tick-start on: key:VK (press, hold, release),
// down:VK, up:VK (VK in hex, Windows virtual-key codes), move:DX:DY (in ten reports), click:N (Sunshine's button number),
// mdown:N and mup:N (a mouse button held, as down: holds a key: for a client that ends while something is held),
// scroll:N and hscroll:N (120 per notch), text:CHARS (as an on-screen keyboard sends it), abs:X:Y (of 1920x1080).
// --rfi says the decoder can go on from a frame that follows a reference frame invalidation, as Moonlight does for most
// HEVC decoders: where the host announces that too, a loss is named by its frame numbers instead of asking for an IDR.
// The summary counts how the stream went on after each loss (rfi_*), and tools/moonlight/rfi_verify.py checks from the
// dump and the timing log that every frame the client kept had its reference.

#include <getopt.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <opus_multistream.h>

#include "Limelight.h"

static FILE *g_out = NULL;
static FILE *g_audio_out = NULL;

static uint64_t g_t0_ms;

static uint64_t now_ms(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t) ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

// ---------------------------------------------------------------- timing log (--timing-log)
//
// One CSV line per received video frame, per received audio packet and per UI tick press, all on the
// same CLOCK_MONOTONIC microsecond axis (arrival time of the callback in this process):
//   H,<t0_us>                                     first line: client time zero (all other times are absolute)
//   V,<frame_number>,<idr 0|1>,<arrival_us>,<presentationTimeUs>,<bytes>
//   A,<packet_index>,<arrival_us>,<rms 0..1>,<peak 0..1>
//   P,<tick_index>,<action>,<sent_us>             action: right|left|ps or a --tick-seq step (press or keep sent),
//                                                 release_* (release or drop sent); a wait: sends nothing and has no line
static FILE *g_timing = NULL;
static pthread_mutex_t g_timing_lock = PTHREAD_MUTEX_INITIALIZER;

static uint64_t now_us(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t) ts.tv_sec * 1000000 + (uint64_t) ts.tv_nsec / 1000;
}

static void timing_line(const char *fmt, ...) {
  if (!g_timing) return;
  va_list ap;
  va_start(ap, fmt);
  pthread_mutex_lock(&g_timing_lock);
  vfprintf(g_timing, fmt, ap);
  pthread_mutex_unlock(&g_timing_lock);
  va_end(ap);
}

static void tlog(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);
  printf("[%7.3f] ", (now_ms() - g_t0_ms) / 1000.0);
  vprintf(fmt, ap);
  va_end(ap);
  fflush(stdout);
}

// ---------------------------------------------------------------- video

static struct {
  uint64_t frames, idrs, bytes, before_first_idr, gaps, missing;
  int last_frame_number;
  int have_last;
  uint64_t first_ms, last_ms;
  uint64_t first_pts, last_pts;
  uint32_t first_rtp, last_rtp;
  uint64_t max_gap_ms;
  int setup_format, setup_w, setup_h, setup_fps;
  int sps_seen, pps_seen;
  uint64_t sec_frames, sec_bytes;
} V;

static int vsetup(int videoFormat, int width, int height, int redrawRate, void *ctx, int drFlags) {
  (void) ctx;
  (void) drFlags;
  V.setup_format = videoFormat;
  V.setup_w = width;
  V.setup_h = height;
  V.setup_fps = redrawRate;
  tlog("video setup: format=0x%x %dx%d @%d\n", videoFormat, width, height, redrawRate);
  return 0;
}
static void vstart(void) { tlog("video start\n"); }
static void vstop(void) { tlog("video stop\n"); }
static void vcleanup(void) { tlog("video cleanup\n"); }

static int vsubmit(PDECODE_UNIT du) {
  uint64_t t_us = g_timing ? now_us() : 0;
  uint64_t t = now_ms();
  if (V.frames == 0) {
    V.first_ms = t;
    V.first_pts = du->presentationTimeUs;
    V.first_rtp = du->rtpTimestamp;
  } else if (t - V.last_ms > V.max_gap_ms) {
    V.max_gap_ms = t - V.last_ms;
  }
  V.last_ms = t;
  V.last_pts = du->presentationTimeUs;
  V.last_rtp = du->rtpTimestamp;

  if (V.have_last && du->frameNumber != V.last_frame_number + 1) {
    V.gaps++;
    V.missing += (uint64_t) (du->frameNumber - V.last_frame_number - 1);
  }
  V.last_frame_number = du->frameNumber;
  V.have_last = 1;

  int is_idr = du->frameType == FRAME_TYPE_IDR;
  if (is_idr) {
    V.idrs++;
  } else if (V.idrs == 0) {
    V.before_first_idr++;
  }
  size_t total = 0;
  for (PLENTRY e = du->bufferList; e; e = e->next) {
    if (e->bufferType == BUFFER_TYPE_SPS) V.sps_seen++;
    if (e->bufferType == BUFFER_TYPE_PPS) V.pps_seen++;
    if (g_out) fwrite(e->data, 1, (size_t) e->length, g_out);
    total += (size_t) e->length;
  }
  timing_line("V,%d,%d,%llu,%llu,%zu\n", du->frameNumber, is_idr ? 1 : 0, (unsigned long long) t_us,
              (unsigned long long) du->presentationTimeUs, total);
  V.frames++;
  V.bytes += total;
  V.sec_frames++;
  V.sec_bytes += total;
  if (is_idr) {
    tlog("IDR frame #%d (%zu bytes, hostLatency=%.1fms)\n", du->frameNumber, total,
         du->frameHostProcessingLatency / 10.0);
  }
  return DR_OK;
}

// ---------------------------------------------------------------- audio

static struct {
  uint64_t packets, bytes, decoded_samples, decode_errors;
  double sumsq;
  double channel_sumsq[AUDIO_CONFIGURATION_MAX_CHANNEL_COUNT];
  double peak;
  OpusMSDecoder *dec;
  int channels, spf, rate;
  uint64_t sec_packets;
} A;

static int ainit(int audioConfiguration, const POPUS_MULTISTREAM_CONFIGURATION oc, void *ctx, int arFlags) {
  (void) ctx;
  (void) arFlags;
  int err = 0;
  A.channels = oc->channelCount;
  A.spf = oc->samplesPerFrame;
  A.rate = oc->sampleRate;
  tlog("audio init: config=0x%x rate=%d channels=%d streams=%d coupled=%d samplesPerFrame=%d\n",
       audioConfiguration, oc->sampleRate, oc->channelCount, oc->streams, oc->coupledStreams,
       oc->samplesPerFrame);
  A.dec = opus_multistream_decoder_create(oc->sampleRate, oc->channelCount, oc->streams, oc->coupledStreams,
                                          oc->mapping, &err);
  if (!A.dec) {
    tlog("opus_multistream_decoder_create failed: %s\n", opus_strerror(err));
    return -1;
  }
  return 0;
}
static void astart(void) { tlog("audio start\n"); }
static void astop(void) { tlog("audio stop\n"); }
static void acleanup(void) {
  tlog("audio cleanup\n");
  if (A.dec) opus_multistream_decoder_destroy(A.dec);
  A.dec = NULL;
}
static void adecode(char *data, int len) {
  uint64_t t_us = g_timing ? now_us() : 0;
  A.packets++;
  A.sec_packets++;
  A.bytes += (uint64_t) len;
  if (!A.dec) return;
  int16_t pcm[AUDIO_CONFIGURATION_MAX_CHANNEL_COUNT * 960];
  int n = opus_multistream_decode(A.dec, (const unsigned char *) data, len, pcm, 960, 0);
  if (n < 0) {
    A.decode_errors++;
    return;
  }
  size_t cnt = (size_t) n * (size_t) A.channels;
  double psumsq = 0, ppeak = 0;
  for (size_t i = 0; i < cnt; i++) {
    double s = pcm[i] / 32768.0;
    A.sumsq += s * s;
    A.channel_sumsq[i % (size_t) A.channels] += s * s;
    psumsq += s * s;
    if (fabs(s) > A.peak) A.peak = fabs(s);
    if (fabs(s) > ppeak) ppeak = fabs(s);
  }
  if (cnt) {
    timing_line("A,%llu,%llu,%.6f,%.6f\n", (unsigned long long) (A.packets - 1), (unsigned long long) t_us,
                sqrt(psumsq / (double) cnt), ppeak);
  }
  A.decoded_samples += cnt;
  if (g_audio_out) fwrite(pcm, sizeof(int16_t), cnt, g_audio_out);
}

// ---------------------------------------------------------------- connection

static int g_failed_stage = -1;
static int g_failed_code = 0;
static int g_terminated = 0;
static int g_term_code = 0;

static void cl_stage_start(int s) { tlog("stage starting: %s\n", LiGetStageName(s)); }
static void cl_stage_done(int s) { tlog("stage complete: %s\n", LiGetStageName(s)); }
static void cl_stage_failed(int s, int code) {
  g_failed_stage = s;
  g_failed_code = code;
  tlog("STAGE FAILED: %s (stage %d) errorCode=%d (0x%x)\n", LiGetStageName(s), s, code, (unsigned) code);
}
static void cl_started(void) { tlog("connection started\n"); }
static void cl_terminated(int code) {
  g_terminated = 1;
  g_term_code = code;
  tlog("CONNECTION TERMINATED errorCode=%d (0x%x)\n", code, (unsigned) code);
}
// What moonlight-common-c said about going on after a loss, counted from its log lines (VideoDepacketizer.c).
static struct {
  int went_on_p, went_on_idr;  // "Next post-invalidation frame is: N (P-frame)" or "(I-frame)"
  int idr_waits;  // "Waiting for IDR frame": complete frames dropped while only an IDR helps
  int rfi_waits;  // "Waiting for RFI frame": complete frames dropped until the marked one
  int drop_limit;  // "Reached consecutive drop limit": 120 frames dropped, the client asked for an IDR itself
} R;
static void cl_log(const char *fmt, ...) {
  char line[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(line, sizeof line, fmt, ap);
  va_end(ap);
  if (strstr(line, "Next post-invalidation frame")) {
    if (strstr(line, "(P-frame)")) R.went_on_p++;
    else R.went_on_idr++;
  } else if (strstr(line, "Waiting for IDR frame")) {
    R.idr_waits++;
  } else if (strstr(line, "Waiting for RFI frame")) {
    R.rfi_waits++;
  } else if (strstr(line, "Reached consecutive drop limit")) {
    R.drop_limit++;
  }
  printf("[%7.3f]   lc: %s", (now_ms() - g_t0_ms) / 1000.0, line);
  fflush(stdout);
}
static void cl_rumble(unsigned short n, unsigned short lo, unsigned short hi) {
  tlog("rumble pad=%u low=%u high=%u\n", n, lo, hi);
}
static void cl_status(int st) { tlog("connection status: %s\n", st == CONN_STATUS_OKAY ? "OKAY" : "POOR"); }
static void cl_hdr(bool on) {
  tlog("hdr mode: %d\n", (int) on);
  SS_HDR_METADATA m;
  if (on && LiGetHdrMetadata(&m))
    tlog("hdr metadata: primaries %u,%u %u,%u %u,%u white %u,%u lum %u/%u cll %u fall %u fullframe %u\n",
         m.displayPrimaries[0].x, m.displayPrimaries[0].y, m.displayPrimaries[1].x, m.displayPrimaries[1].y,
         m.displayPrimaries[2].x, m.displayPrimaries[2].y, m.whitePoint.x, m.whitePoint.y, m.maxDisplayLuminance,
         m.minDisplayLuminance, m.maxContentLightLevel, m.maxFrameAverageLightLevel, m.maxFullFrameLuminance);
}
static void cl_rumble_trig(uint16_t n, uint16_t l, uint16_t r) { tlog("rumble triggers pad=%u l=%u r=%u\n", n, l, r); }
static void cl_motion(uint16_t n, uint8_t type, uint16_t hz) { tlog("motion state pad=%u type=%u hz=%u\n", n, type, hz); }
static void cl_led(uint16_t n, uint8_t r, uint8_t g, uint8_t b) { tlog("led pad=%u rgb=%u,%u,%u\n", n, r, g, b); }
static void cl_adaptive(uint16_t n, uint8_t flags, uint8_t tl, uint8_t tr, uint8_t *l, uint8_t *r) {
  char left[21], right[21];
  for (int i = 0; i < 10; i++) {
    snprintf(left + 2 * i, 3, "%02x", l[i]);
    snprintf(right + 2 * i, 3, "%02x", r[i]);
  }
  tlog("adaptive triggers pad=%u flags=0x%x types=%u/%u left=%s right=%s\n", n, flags, tl, tr, left, right);
}

// ---------------------------------------------------------------- helpers

static int hex2bin(const char *hex, uint8_t *out, size_t n) {
  if (strlen(hex) != n * 2) return -1;
  for (size_t i = 0; i < n; i++) {
    unsigned v;
    if (sscanf(hex + 2 * i, "%2x", &v) != 1) return -1;
    out[i] = (uint8_t) v;
  }
  return 0;
}

static void sleep_ms(int ms) { usleep((useconds_t) ms * 1000); }

// One --kbm-seq step. Shift, Ctrl and Alt held by down: go along as modifiers, as Moonlight sends them.
static char kbm_modifiers;

static char modifier_of(int vk) {
  switch (vk) {
    case 0x10: case 0xA0: case 0xA1: return MODIFIER_SHIFT;
    case 0x11: case 0xA2: case 0xA3: return MODIFIER_CTRL;
    case 0x12: case 0xA4: case 0xA5: return MODIFIER_ALT;
    default: return 0;
  }
}

static void kbm_key(int vk, char action) {
  if (action == KEY_ACTION_DOWN) kbm_modifiers |= modifier_of(vk);
  else kbm_modifiers &= (char) ~modifier_of(vk);
  int r = LiSendKeyboardEvent((short) (0x8000 | vk), action, kbm_modifiers);
  tlog("input: key 0x%02x %s -> %d\n", vk, action == KEY_ACTION_DOWN ? "down" : "up", r);
}

static int kbm_step(const char *step, int hold_ms) {
  int a = 0, b = 0;
  if (sscanf(step, "key:%x", &a) == 1) {
    kbm_key(a, KEY_ACTION_DOWN);
    sleep_ms(hold_ms);
    kbm_key(a, KEY_ACTION_UP);
  } else if (sscanf(step, "down:%x", &a) == 1) {
    kbm_key(a, KEY_ACTION_DOWN);
  } else if (sscanf(step, "up:%x", &a) == 1) {
    kbm_key(a, KEY_ACTION_UP);
  } else if (sscanf(step, "move:%d:%d", &a, &b) == 2) {
    int r = 0;
    for (int i = 0; i < 10; i++) {
      r |= LiSendMouseMoveEvent((short) ((a * (i + 1)) / 10 - (a * i) / 10), (short) ((b * (i + 1)) / 10 - (b * i) / 10));
      sleep_ms(8);
    }
    tlog("input: mouse move %d,%d -> %d\n", a, b, r);
  } else if (sscanf(step, "click:%d", &a) == 1) {
    int r = LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, a);
    sleep_ms(hold_ms);
    r |= LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, a);
    tlog("input: mouse button %d click -> %d\n", a, r);
  } else if (sscanf(step, "mdown:%d", &a) == 1) {
    tlog("input: mouse button %d down -> %d\n", a, LiSendMouseButtonEvent(BUTTON_ACTION_PRESS, a));
  } else if (sscanf(step, "mup:%d", &a) == 1) {
    tlog("input: mouse button %d up -> %d\n", a, LiSendMouseButtonEvent(BUTTON_ACTION_RELEASE, a));
  } else if (sscanf(step, "scroll:%d", &a) == 1) {
    tlog("input: scroll %d -> %d\n", a, LiSendHighResScrollEvent((short) a));
  } else if (sscanf(step, "hscroll:%d", &a) == 1) {
    tlog("input: hscroll %d -> %d\n", a, LiSendHighResHScrollEvent((short) a));
  } else if (!strncmp(step, "text:", 5)) {
    tlog("input: text \"%s\" -> %d\n", step + 5, LiSendUtf8TextEvent(step + 5, (unsigned) strlen(step + 5)));
  } else if (sscanf(step, "abs:%d:%d", &a, &b) == 2) {
    tlog("input: mouse position %d,%d -> %d\n", a, b, LiSendMousePositionEvent((short) a, (short) b, 1920, 1080));
  } else {
    return -1;
  }
  return 0;
}

// The pads present, sent with every controller event: Sunshine drops a pad that is missing from it.
static short pad_mask = 0x1;

// ---------------------------------------------------------------- --tick-seq steps
//
// A step is buttons joined by '+' with an optional ":<ms>" hold (up+triangle:2500), wait:<ms> (nothing new is sent for
// that long), keep:<buttons> (held from now on, under every later step, until drop:<buttons>). Sticks and triggers are
// names too: lx+ is the left stick fully right, ly+ fully up (Moonlight's +Y is up), l2/r2 the full trigger.
enum { STEP_PRESS, STEP_WAIT, STEP_KEEP, STEP_DROP };
enum { AX_LT, AX_RT, AX_LX, AX_LY, AX_RX, AX_RY, AX_N };

// What a pad sends: the buttons, and a value for each analog axis whose bit is in mask (the others are 0).
typedef struct {
  int buttons, mask;
  int axis[AX_N];
} pad_input;

typedef struct {
  int kind, hold_ms;  // hold_ms: a press's own hold (0: --tick-hold-ms), a wait's length
  pad_input in;
  const char *name;  // the step as written, for the logs
} tick_step;

static const struct { const char *name; int flag, axis, value; } step_names[] = {
  {"right", RIGHT_FLAG, -1, 0}, {"left", LEFT_FLAG, -1, 0}, {"up", UP_FLAG, -1, 0}, {"down", DOWN_FLAG, -1, 0},
  {"cross", A_FLAG, -1, 0}, {"circle", B_FLAG, -1, 0}, {"square", X_FLAG, -1, 0}, {"triangle", Y_FLAG, -1, 0},
  {"l1", LB_FLAG, -1, 0}, {"r1", RB_FLAG, -1, 0}, {"l3", LS_CLK_FLAG, -1, 0}, {"r3", RS_CLK_FLAG, -1, 0},
  {"options", PLAY_FLAG, -1, 0}, {"create", BACK_FLAG, -1, 0}, {"ps", SPECIAL_FLAG, -1, 0},
  {"touchpad", TOUCHPAD_FLAG, -1, 0}, {"l2", 0, AX_LT, 255}, {"r2", 0, AX_RT, 255},
  {"lx+", 0, AX_LX, 32767}, {"lx-", 0, AX_LX, -32768}, {"ly+", 0, AX_LY, 32767}, {"ly-", 0, AX_LY, -32768},
  {"rx+", 0, AX_RX, 32767}, {"rx-", 0, AX_RX, -32768}, {"ry+", 0, AX_RY, 32767}, {"ry-", 0, AX_RY, -32768}};

// A whole decimal number in 1..600000 (ten minutes), nothing after it.
static int parse_ms(const char *s) {
  char *end;
  long v = strtol(s, &end, 10);
  return *s >= '0' && *s <= '9' && !*end && v >= 1 && v <= 600000 ? (int) v : -1;
}

// Buttons joined by '+'. A name ends at a '+' or the end, longest name first, so lx+ and up+lx+ and lx++up all work.
static int parse_chord(const char *s, pad_input *in) {
  memset(in, 0, sizeof *in);
  if (!*s) return -1;
  while (*s) {
    size_t best = 0, best_len = 0;
    for (size_t i = 0; i < sizeof step_names / sizeof step_names[0]; i++) {
      size_t n = strlen(step_names[i].name);
      if (n > best_len && !strncmp(s, step_names[i].name, n) && (s[n] == '+' || !s[n])) best = i, best_len = n;
    }
    if (!best_len) return -1;
    if (step_names[best].axis < 0) {
      in->buttons |= step_names[best].flag;
    } else {
      in->mask |= 1 << step_names[best].axis;
      in->axis[step_names[best].axis] = step_names[best].value;
    }
    s += best_len;
    if (*s == '+' && !*++s) return -1;  // a '+' with nothing after it
  }
  return 0;
}

// Parses one step in place (t stays the step's name). 0 on success.
static int parse_step(char *t, tick_step *st) {
  memset(st, 0, sizeof *st);
  st->name = t;
  if (!strncmp(t, "wait:", 5)) {
    st->kind = STEP_WAIT;
    st->hold_ms = parse_ms(t + 5);
    return st->hold_ms > 0 ? 0 : -1;
  }
  const char *chord = t;
  if (!strncmp(t, "keep:", 5) || !strncmp(t, "drop:", 5)) {
    st->kind = t[0] == 'k' ? STEP_KEEP : STEP_DROP;
    chord = t + 5;
    if (strchr(chord, ':')) return -1;  // kept until dropped: no hold of its own
    return parse_chord(chord, &st->in);
  }
  st->kind = STEP_PRESS;
  char buf[96];
  const char *colon = strchr(t, ':');
  if (colon) {
    if ((size_t) (colon - t) >= sizeof buf) return -1;
    memcpy(buf, t, (size_t) (colon - t));
    buf[colon - t] = 0;
    chord = buf;
    if ((st->hold_ms = parse_ms(colon + 1)) < 0) return -1;
  }
  return parse_chord(chord, &st->in);
}

// What the pad sends: the kept input with a step's input on top (a step's axis wins over a kept one).
static pad_input combine(const pad_input *kept, const pad_input *step) {
  pad_input out = *kept;
  out.buttons |= step->buttons;
  for (int a = 0; a < AX_N; a++) {
    if (step->mask & (1 << a)) out.axis[a] = step->axis[a];
  }
  out.mask |= step->mask;
  return out;
}

static void keep_or_drop(pad_input *kept, const tick_step *st) {
  if (st->kind == STEP_KEEP) {
    *kept = combine(kept, &st->in);
    return;
  }
  kept->buttons &= ~st->in.buttons;
  kept->mask &= ~st->in.mask;
  for (int a = 0; a < AX_N; a++) {
    if (st->in.mask & (1 << a)) kept->axis[a] = 0;
  }
}

static int send_pad(int pad, const pad_input *in) {
  return LiSendMultiControllerEvent((short) pad, pad_mask, in->buttons, (unsigned char) in->axis[AX_LT],
                                    (unsigned char) in->axis[AX_RT], (short) in->axis[AX_LX], (short) in->axis[AX_LY],
                                    (short) in->axis[AX_RX], (short) in->axis[AX_RY]);
}

static void describe(const pad_input *in, char *out, size_t size) {
  snprintf(out, size, "buttons=0x%x lt=%d rt=%d lx=%d ly=%d rx=%d ry=%d", (unsigned) in->buttons, in->axis[AX_LT],
           in->axis[AX_RT], in->axis[AX_LX], in->axis[AX_LY], in->axis[AX_RX], in->axis[AX_RY]);
}

// The gap from a press step's release to the next step: the press-to-press interval of a step held --tick-hold-ms.
static int step_gap_ms(int interval_ms, int hold_ms) { return interval_ms > hold_ms ? interval_ms - hold_ms : 1; }

// --tick-plan: the ticks as they will run, in ms after --tick-start, without connecting.
static void print_plan(const tick_step *steps, int n, int ticks, int interval_ms, int hold_ms, double start_s) {
  pad_input kept;
  memset(&kept, 0, sizeof kept);
  long t = 0;
  char what[160];
  printf("tick plan: %d ticks from %.1f s, %d steps, gap after a press step %d ms\n", ticks, start_s, n,
         step_gap_ms(interval_ms, hold_ms));
  for (int i = 0; i < ticks; i++) {
    const tick_step *st = &steps[i % n];
    if (st->kind == STEP_WAIT) {
      printf("%8ld ms  tick %d  %s: nothing new for %d ms\n", t, i, st->name, st->hold_ms);
      t += st->hold_ms;
    } else if (st->kind == STEP_PRESS) {
      const int hold = st->hold_ms ? st->hold_ms : hold_ms;
      pad_input in = combine(&kept, &st->in);
      describe(&in, what, sizeof what);
      printf("%8ld ms  tick %d  %s press: %s\n", t, i, st->name, what);
      t += hold;
      describe(&kept, what, sizeof what);
      printf("%8ld ms  tick %d  %s release: %s\n", t, i, st->name, what);
      t += step_gap_ms(interval_ms, hold_ms);
    } else {
      keep_or_drop(&kept, st);
      describe(&kept, what, sizeof what);
      printf("%8ld ms  tick %d  %s: %s\n", t, i, st->name, what);
    }
  }
}

static void pad_event(int buttons, int lt, int rt, int lx, int ly, int rx, int ry, const char *what) {
  int r = LiSendMultiControllerEvent(0, pad_mask, buttons, (unsigned char) lt, (unsigned char) rt, (short) lx,
                                     (short) ly, (short) rx, (short) ry);
  tlog("input: %s -> %d\n", what, r);
}

// t: seconds since the script began. A refused event says what the host announced (LI_ERR_UNSUPPORTED without the flag).
static void touch_motion_script(double t) {
  static const struct { double at; uint8_t event; uint32_t pointer; float x, y; const char *what; } touches[] = {
    {0.0, LI_TOUCH_EVENT_DOWN, 1, 0.50f, 0.50f, "finger 1 down at centre"},
    {0.5, LI_TOUCH_EVENT_MOVE, 1, 0.25f, 0.75f, "finger 1 to 1/4,3/4"},
    {1.0, LI_TOUCH_EVENT_DOWN, 2, 0.75f, 0.25f, "finger 2 down at 3/4,1/4"},
    {1.5, LI_TOUCH_EVENT_UP, 1, 0.25f, 0.75f, "finger 1 up"},
    {2.0, LI_TOUCH_EVENT_UP, 2, 0.75f, 0.25f, "finger 2 up"},
  };
  static size_t next_touch;
  static int motion_samples;
  while (next_touch < sizeof touches / sizeof touches[0] && t >= touches[next_touch].at) {
    const int r = LiSendControllerTouchEvent(0, touches[next_touch].event, touches[next_touch].pointer, touches[next_touch].x,
                                             touches[next_touch].y, 1.0f);
    tlog("input: touch %s -> %d\n", touches[next_touch].what, r);
    next_touch++;
  }
  // 100 Hz for 3 s, then at rest: gravity along y, and turning at 10, 20 and 30 deg/s, or 0.175, 0.349 and 0.524 rad/s.
  while (motion_samples <= 300 && t >= motion_samples / 100.0) {
    const float turning = motion_samples < 300 ? 1.0f : 0.0f;
    const int ra = LiSendControllerMotionEvent(0, LI_MOTION_TYPE_ACCEL, 0.0f, 9.80665f, 0.0f);
    const int rg = LiSendControllerMotionEvent(0, LI_MOTION_TYPE_GYRO, 10 * turning, 20 * turning, 30 * turning);
    if (motion_samples == 0 || motion_samples == 300) tlog("input: motion sample %d -> accel %d gyro %d\n", motion_samples, ra, rg);
    motion_samples++;
  }
}

int main(int argc, char **argv) {
  const char *addr = NULL, *rtsp = NULL, *rikey = NULL, *appver = "7.1.431.-1", *gfe = "3.23.0.74";
  const char *outp = "moonlight-test.h264", *aout = NULL;
  long rikeyid = 0;
  int codec_mode = SCM_H264, duration = 20, bitrate = 6000, no_enc = 0, w = 1920, h = 1080, fps = 60;
  int idr_at = -1;
  int ui_ticks = 0, tick_interval_ms = 1500, tick_hold_ms = 120, no_script = 0;
  double tick_start = -1;
  const char *tick_kind = "dpad", *timing_path = NULL;
  char *tick_seq = NULL;
  int hevc = 0, hevc10 = 0, touch_motion = 0;
  char *kbm_seq = NULL;
  int pads = 1;  // --pads N: controllers 0..N-1 arrive, one a second, as with several gamepads on one client; 0: none,
                 // a client without a controller (its keys and mouse then make the host's keyboard pad)
  int surround = 0;  // --surround 51|71: ask for 5.1 or 7.1 sound instead of stereo
  int tick_pad = 0;  // --tick-pad N: the UI ticks come from controller N (with --pads above N)
  int packet_size = 1024;  // --packet-size N: video packet payload; Moonlight asks 1392 on a LAN, 1024 over the internet
  int rfi = 0;  // --rfi: the decoder goes on from a frame after a reference frame invalidation
  int tick_plan = 0;  // --tick-plan: print the parsed --tick-seq with its times and exit

  static const struct option opts[] = {
    {"addr", 1, 0, 'a'},     {"rtsp-url", 1, 0, 'r'},   {"rikey", 1, 0, 'k'},    {"rikeyid", 1, 0, 'i'},
    {"appversion", 1, 0, 'v'}, {"gfe", 1, 0, 'g'},      {"codec-mode", 1, 0, 'c'}, {"out", 1, 0, 'o'},
    {"audio-out", 1, 0, 'A'}, {"duration", 1, 0, 'd'},  {"bitrate", 1, 0, 'b'},  {"no-encryption", 0, 0, 'n'},
    {"width", 1, 0, 'W'},    {"height", 1, 0, 'H'},     {"fps", 1, 0, 'f'},      {"idr-at", 1, 0, 'I'},
    {"ui-ticks", 1, 0, 'U'}, {"tick-interval-ms", 1, 0, 'T'}, {"tick-start", 1, 0, 'S'}, {"tick-kind", 1, 0, 'K'},
    {"timing-log", 1, 0, 'L'}, {"no-script", 0, 0, 'N'}, {"tick-hold-ms", 1, 0, 'M'}, {"tick-seq", 1, 0, 'Q'},
    {"hevc", 0, 0, 'E'},     {"hevc10", 0, 0, 'X'},     {"touch-motion", 0, 0, 'Y'}, {"kbm-seq", 1, 0, 'Z'},
    {"pads", 1, 0, 'P'}, {"tick-pad", 1, 0, 'J'}, {"surround", 1, 0, 'R'}, {"packet-size", 1, 0, 'G'},
    {"rfi", 0, 0, 'F'}, {"tick-plan", 0, 0, 'D'},
    {0, 0, 0, 0}};
  int c;
  while ((c = getopt_long(argc, argv, "", opts, NULL)) != -1) {
    switch (c) {
      case 'a': addr = optarg; break;
      case 'r': rtsp = optarg; break;
      case 'k': rikey = optarg; break;
      case 'i': rikeyid = strtol(optarg, NULL, 10); break;
      case 'v': appver = optarg; break;
      case 'g': gfe = optarg; break;
      case 'c': codec_mode = (int) strtol(optarg, NULL, 0); break;
      case 'o': outp = optarg; break;
      case 'A': aout = optarg; break;
      case 'd': duration = atoi(optarg); break;
      case 'b': bitrate = atoi(optarg); break;
      case 'n': no_enc = 1; break;
      case 'W': w = atoi(optarg); break;
      case 'H': h = atoi(optarg); break;
      case 'f': fps = atoi(optarg); break;
      case 'I': idr_at = atoi(optarg); break;
      case 'U': ui_ticks = atoi(optarg); break;
      case 'T': tick_interval_ms = atoi(optarg); break;
      case 'S': tick_start = atof(optarg); break;
      case 'K': tick_kind = optarg; break;
      case 'L': timing_path = optarg; break;
      case 'N': no_script = 1; break;
      case 'M': tick_hold_ms = atoi(optarg); break;
      case 'Q': tick_seq = optarg; break;
      case 'E': hevc = 1; break;
      case 'X': hevc = hevc10 = 1; break;
      case 'Y': touch_motion = 1; break;
      case 'Z': kbm_seq = optarg; break;
      case 'P': pads = atoi(optarg); break;
      case 'J': tick_pad = atoi(optarg); break;
      case 'R': surround = atoi(optarg); break;
      case 'G': packet_size = atoi(optarg); break;
      case 'F': rfi = 1; break;
      case 'D': tick_plan = 1; break;
      default: return 2;
    }
  }
  if (packet_size < 256 || packet_size > 1500) {
    fprintf(stderr, "--packet-size must be 256..1500\n");
    return 2;
  }
  if (pads < 0 || pads > 16) {
    fprintf(stderr, "--pads must be 0..16\n");
    return 2;
  }
  // --tick-seq runs its steps in turn instead of --tick-kind's presses; without --ui-ticks, each step once.
  tick_step seq[64];
  int seq_n = 0;
  if (tick_seq) {
    // Split by hand: strtok would pass over an empty step ("up,,triangle", "up,"), which parse_step refuses.
    for (char *t = tick_seq, *next; t; t = next) {
      next = strchr(t, ',');
      if (next) *next++ = 0;
      if (seq_n == (int) (sizeof seq / sizeof seq[0])) {
        fprintf(stderr, "--tick-seq: more than %d steps\n", seq_n);
        return 2;
      }
      if (parse_step(t, &seq[seq_n])) {
        fprintf(stderr, "--tick-seq: bad step \"%s\" (buttons joined by +, optional :<ms> hold, wait:<ms>, "
                        "keep:<buttons>, drop:<buttons>)\n", t);
        return 2;
      }
      seq_n++;
    }
    if (!seq_n) {
      fprintf(stderr, "--tick-seq: no steps\n");
      return 2;
    }
    if (ui_ticks <= 0) ui_ticks = seq_n;
  }
  if (tick_hold_ms < 1 || tick_interval_ms < 1) {
    fprintf(stderr, "--tick-hold-ms and --tick-interval-ms must be at least 1\n");
    return 2;
  }
  if (tick_plan) {
    if (!seq_n) {
      fprintf(stderr, "--tick-plan needs --tick-seq\n");
      return 2;
    }
    print_plan(seq, seq_n, ui_ticks, tick_interval_ms, tick_hold_ms, tick_start < 0 ? (no_script ? 5.0 : 9.0) : tick_start);
    return 0;
  }
  if (!addr || !rtsp || !rikey) {
    fprintf(stderr, "usage: %s --addr A --rtsp-url URL --rikey HEX32 --rikeyid N [options]\n", argv[0]);
    return 2;
  }
  if (idr_at < 0) idr_at = duration / 2;
  int tick_ps = !strcmp(tick_kind, "ps");
  int tick_back = !strcmp(tick_kind, "back");
  if (!tick_ps && !tick_back && strcmp(tick_kind, "dpad")) {
    fprintf(stderr, "--tick-kind must be dpad, ps or back\n");
    return 2;
  }
  const char *kbm_steps[64];
  int kbm_n = 0;
  if (kbm_seq) {
    for (char *t = strtok(kbm_seq, ","); t && kbm_n < 64; t = strtok(NULL, ",")) kbm_steps[kbm_n++] = t;
  }
  // The UI ticks start after the scripted startup input (which ends at 7.0 s) unless --tick-start says otherwise.
  if (tick_start < 0) tick_start = no_script ? 5.0 : 9.0;
  if (timing_path) {
    g_timing = fopen(timing_path, "w");
    if (!g_timing) {
      perror(timing_path);
      return 2;
    }
  }
  g_t0_ms = now_ms();

  STREAM_CONFIGURATION sc;
  LiInitializeStreamConfiguration(&sc);
  sc.width = w;
  sc.height = h;
  sc.fps = fps;
  sc.bitrate = bitrate;
  sc.packetSize = packet_size;
  sc.streamingRemotely = STREAM_CFG_LOCAL;
  sc.audioConfiguration = surround == 71 ? AUDIO_CONFIGURATION_71_SURROUND
                           : surround == 51 ? AUDIO_CONFIGURATION_51_SURROUND
                                            : AUDIO_CONFIGURATION_STEREO;
  sc.supportedVideoFormats = hevc ? VIDEO_FORMAT_H264 | VIDEO_FORMAT_H265 : VIDEO_FORMAT_H264;
  if (hevc10) sc.supportedVideoFormats |= VIDEO_FORMAT_H265_MAIN10;
  sc.clientRefreshRateX100 = fps * 100;
  sc.colorSpace = COLORSPACE_REC_709;
  sc.colorRange = COLOR_RANGE_LIMITED;
  sc.encryptionFlags = no_enc ? ENCFLG_NONE : ENCFLG_ALL;
  if (hex2bin(rikey, (uint8_t *) sc.remoteInputAesKey, 16)) {
    fprintf(stderr, "rikey must be 32 hex chars\n");
    return 2;
  }
  // The IV is the big-endian rikeyid in the first four bytes (see nvhttp.cpp make_launch_session).
  uint32_t idbe = (uint32_t) rikeyid;
  sc.remoteInputAesIv[0] = (char) (idbe >> 24);
  sc.remoteInputAesIv[1] = (char) (idbe >> 16);
  sc.remoteInputAesIv[2] = (char) (idbe >> 8);
  sc.remoteInputAesIv[3] = (char) idbe;

  SERVER_INFORMATION si;
  LiInitializeServerInformation(&si);
  si.address = addr;
  si.serverInfoAppVersion = appver;
  si.serverInfoGfeVersion = gfe;
  si.rtspSessionUrl = rtsp;
  si.serverCodecModeSupport = codec_mode;

  CONNECTION_LISTENER_CALLBACKS cl;
  LiInitializeConnectionCallbacks(&cl);
  cl.stageStarting = cl_stage_start;
  cl.stageComplete = cl_stage_done;
  cl.stageFailed = cl_stage_failed;
  cl.connectionStarted = cl_started;
  cl.connectionTerminated = cl_terminated;
  cl.logMessage = cl_log;
  cl.rumble = cl_rumble;
  cl.connectionStatusUpdate = cl_status;
  cl.setHdrMode = cl_hdr;
  cl.rumbleTriggers = cl_rumble_trig;
  cl.setMotionEventState = cl_motion;
  cl.setControllerLED = cl_led;
  cl.setAdaptiveTriggers = cl_adaptive;

  DECODER_RENDERER_CALLBACKS dr;
  LiInitializeVideoCallbacks(&dr);
  dr.setup = vsetup;
  dr.start = vstart;
  dr.stop = vstop;
  dr.cleanup = vcleanup;
  dr.submitDecodeUnit = vsubmit;
  dr.capabilities = rfi ? CAPABILITY_REFERENCE_FRAME_INVALIDATION_AVC | CAPABILITY_REFERENCE_FRAME_INVALIDATION_HEVC : 0;

  AUDIO_RENDERER_CALLBACKS ar;
  LiInitializeAudioCallbacks(&ar);
  ar.init = ainit;
  ar.start = astart;
  ar.stop = astop;
  ar.cleanup = acleanup;
  ar.decodeAndPlaySample = adecode;
  ar.capabilities = CAPABILITY_SUPPORTS_ARBITRARY_AUDIO_DURATION;

  if (g_timing) timing_line("H,%llu\n", (unsigned long long) now_us());
  g_out = fopen(outp, "wb");
  if (!g_out) {
    perror(outp);
    return 2;
  }
  if (aout) g_audio_out = fopen(aout, "wb");

  tlog("connecting: addr=%s rtsp=%s %dx%d@%d %dkbps enc=0x%x codecMode=0x%x appversion=%s gfe=%s\n", addr, rtsp, w,
       h, fps, bitrate, (unsigned) sc.encryptionFlags, codec_mode, appver, gfe);
  uint64_t t_start = now_ms();
  int rc = LiStartConnection(&si, &sc, &cl, &dr, &ar, NULL, 0, NULL, 0);
  uint64_t t_connected = now_ms();
  tlog("LiStartConnection returned %d after %.2fs\n", rc, (t_connected - t_start) / 1000.0);

  int exit_code = 0;
  if (rc != 0) {
    tlog("RESULT: connection FAILED at stage \"%s\" (stage %d), errorCode=%d\n",
         g_failed_stage >= 0 ? LiGetStageName(g_failed_stage) : "?", g_failed_stage, g_failed_code);
    exit_code = 3;
  } else {
    uint32_t ff = LiGetHostFeatureFlags();
    tlog("host feature flags: 0x%x\n", ff);
    uint64_t run_start = now_ms();
    int sent_arrival = 0, step = 0, sent_idr = 0, sent_pads = 1;
    // UI ticks (--ui-ticks): phase 0 = press due, 1 = release due.  D-pad RIGHT/LEFT alternate so the highlight
    // stays on screen; the PS button toggles the control centre.
    int tick_n = 0, tick_phase = 0, kbm_i = 0;
    uint64_t tick_next_ms = 0, kbm_next_ms = 0;
    const char *tick_names[2] = {"right", "left"};
    pad_input kept;  // --tick-seq: what keep: holds until drop:
    memset(&kept, 0, sizeof kept);
    int last_sec = -1;
    while (!g_terminated) {
      double el = (now_ms() - run_start) / 1000.0;
      if (el >= duration) break;
      int sec = (int) el;
      if (sec != last_sec) {
        last_sec = sec;
        uint32_t rtt = 0, var = 0;
        LiGetEstimatedRttInfo(&rtt, &var);
        tlog("t=%2ds video: %llu frames (+%llu, %llu B/s) idr=%llu | audio: %llu pkts (+%llu) | rtt=%ums\n", sec,
             (unsigned long long) V.frames, (unsigned long long) V.sec_frames, (unsigned long long) V.sec_bytes,
             (unsigned long long) V.idrs, (unsigned long long) A.packets, (unsigned long long) A.sec_packets, rtt);
        V.sec_frames = V.sec_bytes = 0;
        A.sec_packets = 0;
      }
      // scripted input
      const uint16_t caps = LI_CCAP_ANALOG_TRIGGERS | LI_CCAP_RUMBLE | (touch_motion ? LI_CCAP_TOUCHPAD | LI_CCAP_ACCEL | LI_CCAP_GYRO : 0);
      if (pads == 0) sent_arrival = 1, step = 8;  // no controller: no arrival and no scripted presses
      if (no_script && !sent_arrival && el >= 2.0) {
        // --no-script: only attach the virtual pad, press nothing, then wait for the UI ticks.
        int r = LiSendControllerArrivalEvent(0, 0x1, LI_CTYPE_PS, 0x3FFFF | 0, caps);
        tlog("input: controller arrival (pad 0, PS) -> %d\n", r);
        sent_arrival = 1;
        step = 8;
      }
      if (!sent_arrival && el >= 2.0) {
        int r = LiSendControllerArrivalEvent(0, 0x1, LI_CTYPE_PS, 0x3FFFF | 0, caps);
        tlog("input: controller arrival (pad 0, PS) -> %d\n", r);
        sent_arrival = 1;
      }
      // Further controllers, one a second after the first; the mask names every pad present.
      if (sent_arrival && sent_pads < pads && el >= 2.0 + sent_pads) {
        const short mask = (short) ((1 << (sent_pads + 1)) - 1);
        int r = LiSendControllerArrivalEvent((uint8_t) sent_pads, mask, LI_CTYPE_PS, 0x3FFFF, caps);
        tlog("input: controller arrival (pad %d, PS, mask 0x%x) -> %d\n", sent_pads, (unsigned) mask, r);
        sent_pads++;
        pad_mask = mask;
      }
      if (touch_motion && el >= 3.0) touch_motion_script(el - 3.0);
      if (step == 0 && el >= 3.0) { pad_event(0, 0, 0, 0, 0, 0, 0, "neutral state"); step++; }
      if (step == 1 && el >= 4.0) { pad_event(A_FLAG, 0, 0, 0, 0, 0, 0, "A press"); step++; }
      if (step == 2 && el >= 4.3) { pad_event(0, 0, 0, 0, 0, 0, 0, "A release"); step++; }
      if (step == 3 && el >= 5.0) { pad_event(0, 0, 0, 20000, 0, 0, 0, "left stick x=+20000"); step++; }
      if (step == 4 && el >= 5.5) { pad_event(0, 0, 0, -20000, 12000, 0, 0, "left stick x=-20000 y=+12000"); step++; }
      if (step == 5 && el >= 6.0) { pad_event(0, 0, 0, 0, 0, 0, 0, "left stick centre"); step++; }
      if (step == 6 && el >= 6.5) { pad_event(DOWN_FLAG, 0, 200, 0, 0, 0, 0, "dpad down + R2=200"); step++; }
      if (step == 7 && el >= 7.0) { pad_event(0, 0, 0, 0, 0, 0, 0, "release all"); step++; }
      if (ui_ticks > 0 && tick_n < ui_ticks && el >= tick_start && (tick_phase || step >= 8 || no_script)) {
        uint64_t nowm = now_ms();
        if (seq_n && (tick_next_ms == 0 || nowm >= tick_next_ms)) {
          // --tick-seq: a press step sends the kept input with its own on top and, after its hold, the kept input
          // alone; the next step follows step_gap_ms() later. A wait sends nothing for its length; keep and drop
          // send the new kept input and the next step follows at once.
          const tick_step *st = &seq[tick_n % seq_n];
          uint64_t ts = now_us();
          if (st->kind == STEP_WAIT) {
            tlog("input: tick %d/%d %s\n", tick_n + 1, ui_ticks, st->name);
            tick_n++;
            tick_next_ms = nowm + (uint64_t) st->hold_ms;
          } else if (st->kind != STEP_PRESS) {
            keep_or_drop(&kept, st);
            int r = send_pad(tick_pad, &kept);
            // A drop is a release for the timing log (av_sync.py counts every other P line as a press).
            timing_line("P,%d,%s%s,%llu\n", tick_n, st->kind == STEP_DROP ? "release_" : "", st->name,
                        (unsigned long long) ts);
            tlog("input: tick %d/%d %s -> %d\n", tick_n + 1, ui_ticks, st->name, r);
            tick_n++;
            tick_next_ms = nowm;
          } else if (tick_phase == 0) {
            pad_input in = combine(&kept, &st->in);
            int r = send_pad(tick_pad, &in);
            timing_line("P,%d,%s,%llu\n", tick_n, st->name, (unsigned long long) ts);
            tlog("input: tick %d/%d %s press -> %d\n", tick_n + 1, ui_ticks, st->name, r);
            tick_phase = 1;
            tick_next_ms = nowm + (uint64_t) (st->hold_ms ? st->hold_ms : tick_hold_ms);
          } else {
            int r = send_pad(tick_pad, &kept);
            timing_line("P,%d,release_%s,%llu\n", tick_n, st->name, (unsigned long long) ts);
            tlog("input: tick %d/%d %s release -> %d\n", tick_n + 1, ui_ticks, st->name, r);
            tick_phase = 0;
            tick_n++;
            tick_next_ms = nowm + (uint64_t) step_gap_ms(tick_interval_ms, tick_hold_ms);
          }
        } else if (tick_next_ms == 0 || nowm >= tick_next_ms) {
          if (tick_phase == 0) {
            const char *nm = tick_ps ? "ps" : tick_back ? "back" : tick_names[tick_n & 1];
            int flag = tick_ps ? SPECIAL_FLAG : tick_back ? BACK_FLAG : ((tick_n & 1) ? LEFT_FLAG : RIGHT_FLAG);
            uint64_t ts = now_us();
            int r = LiSendMultiControllerEvent((short) tick_pad, pad_mask, flag, 0, 0, 0, 0, 0, 0);
            timing_line("P,%d,%s,%llu\n", tick_n, nm, (unsigned long long) ts);
            tlog("input: tick %d/%d %s press -> %d\n", tick_n + 1, ui_ticks, nm, r);
            tick_phase = 1;
            tick_next_ms = nowm + (uint64_t) tick_hold_ms;
          } else {
            const char *nm = tick_ps ? "ps" : tick_back ? "back" : tick_names[tick_n & 1];
            uint64_t ts = now_us();
            int r = LiSendMultiControllerEvent((short) tick_pad, pad_mask, 0, 0, 0, 0, 0, 0, 0);
            timing_line("P,%d,release_%s,%llu\n", tick_n, nm, (unsigned long long) ts);
            (void) r;
            tick_phase = 0;
            tick_n++;
            tick_next_ms = nowm + (uint64_t) (tick_interval_ms > tick_hold_ms ? tick_interval_ms - tick_hold_ms : 1);
          }
        }
      }
      if (kbm_i < kbm_n && el >= tick_start && now_ms() >= kbm_next_ms) {
        if (kbm_step(kbm_steps[kbm_i], tick_hold_ms)) tlog("input: unknown --kbm-seq step %s\n", kbm_steps[kbm_i]);
        kbm_i++;
        kbm_next_ms = now_ms() + (uint64_t) tick_interval_ms;
      }
      if (!sent_idr && el >= idr_at) {
        tlog("requesting IDR frame (LiRequestIdrFrame); IDRs so far: %llu\n", (unsigned long long) V.idrs);
        LiRequestIdrFrame();
        sent_idr = 1;
      }
      sleep_ms(ui_ticks > 0 || kbm_n ? 2 : 20);
    }
    uint64_t run_end = now_ms();
    tlog("stopping connection (terminated=%d code=%d)\n", g_terminated, g_term_code);
    LiStopConnection();
    tlog("LiStopConnection returned\n");

    double dur = (V.last_ms - V.first_ms) / 1000.0;
    const RTP_VIDEO_STATS *vs = LiGetRTPVideoStats();
    const RTP_AUDIO_STATS *as = LiGetRTPAudioStats();
    printf("\n==== SUMMARY ====\n");
    printf("connect_time_s        %.2f\n", (t_connected - t_start) / 1000.0);
    printf("run_time_s            %.2f\n", (run_end - run_start) / 1000.0);
    printf("video_format          0x%x %dx%d @%d\n", V.setup_format, V.setup_w, V.setup_h, V.setup_fps);
    printf("video_frames          %llu\n", (unsigned long long) V.frames);
    printf("video_idr_frames      %llu\n", (unsigned long long) V.idrs);
    printf("video_frames_pre_idr  %llu\n", (unsigned long long) V.before_first_idr);
    printf("video_bytes           %llu\n", (unsigned long long) V.bytes);
    printf("video_span_s          %.2f (first to last frame, wall clock)\n", dur);
    printf("video_fps_avg         %.2f\n", dur > 0 ? (V.frames - 1) / dur : 0.0);
    printf("video_bitrate_kbps    %.0f\n", dur > 0 ? V.bytes * 8.0 / dur / 1000.0 : 0.0);
    printf("video_frame_gaps      %llu (missing frame numbers: %llu)\n", (unsigned long long) V.gaps,
           (unsigned long long) V.missing);
    printf("video_max_gap_ms      %llu\n", (unsigned long long) V.max_gap_ms);
    printf("video_pts_span_s      %.3f (presentationTimeUs)\n", (V.last_pts - V.first_pts) / 1e6);
    printf("video_rtp_span_s      %.3f (90 kHz)\n", (uint32_t) (V.last_rtp - V.first_rtp) / 90000.0);
    printf("video_sps_pps         %d/%d\n", V.sps_seen, V.pps_seen);
    printf("rfi                   %s: went on from a marked P frame %d times, from an IDR %d; complete frames dropped "
           "waiting for the marked frame %d, for an IDR %d; drop limit reached %d\n",
           rfi ? "on" : "off", R.went_on_p, R.went_on_idr, R.rfi_waits, R.idr_waits, R.drop_limit);
    printf("rtp_video             packets=%u fec=%u recovered=%u fec_failed=%u oos=%u invalid=%u\n",
           vs->packetCountVideo, vs->packetCountFec, vs->packetCountFecRecovered, vs->packetCountFecFailed,
           vs->packetCountOOS, vs->packetCountInvalid);
    printf("audio_packets         %llu (%llu bytes, avg %.1f B)\n", (unsigned long long) A.packets,
           (unsigned long long) A.bytes, A.packets ? (double) A.bytes / (double) A.packets : 0.0);
    printf("audio_decode_errors   %llu\n", (unsigned long long) A.decode_errors);
    if (A.decoded_samples) {
      printf("audio_rms             %.5f (%.1f dBFS), peak %.5f\n", sqrt(A.sumsq / (double) A.decoded_samples),
             20.0 * log10(sqrt(A.sumsq / (double) A.decoded_samples) + 1e-12), A.peak);
      printf("audio_channel_rms    ");
      for (int ch = 0; ch < A.channels; ch++)
        printf(" %.5f", sqrt(A.channel_sumsq[ch] * A.channels / (double) A.decoded_samples));
      printf("\n");
    }
    printf("rtp_audio             packets=%u fec=%u recovered=%u fec_failed=%u oos=%u invalid=%u\n",
           as->packetCountAudio, as->packetCountFec, as->packetCountFecRecovered, as->packetCountFecFailed,
           as->packetCountOOS, as->packetCountInvalid);
    printf("terminated_by_host    %d (code %d)\n", g_terminated, g_term_code);
    printf("output_file           %s\n", outp);
    if (V.frames == 0) exit_code = 4;
    else if (g_terminated && g_term_code != 0) exit_code = 5;
  }
  if (g_out) fclose(g_out);
  if (g_audio_out) fclose(g_audio_out);
  if (g_timing) fclose(g_timing);
  return exit_code;
}
