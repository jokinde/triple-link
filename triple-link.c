/* SPDX-License-Identifier: AGPL-3.0-or-later
 * TRIPLE LINK 0.1.0 - conductor for three M-VAVE FM-1 units.
 *
 * A VIBE FM firmware (plain C, one file): three 16-step sequencer tracks
 * send MIDI out on the channel pairs 5/6, 7/8 and 11/12 (notes + CC7/CC10
 * on the first channel of each pair), sample-exact from vibe_on_audio.
 * The clock follows the host transport (DAW position, external MIDI clock
 * or an Ableton Link session - all arrive as vibe_transport()); with no
 * host clock it runs on its own tempo and sends MIDI clock + START/STOP
 * so the FM-1 units behind it follow. PLAY / STOP / TEMPO ask a Link
 * session to follow (SDK 31) when the user presses them.
 *
 * A small internal voice pool sounds every step (and the keys) so the
 * firmware plays on its own in the Playground / plugin without hardware;
 * the FM engine replaces it in a later block.
 *
 * Two flows (VIBE_PARALLEL_AUDIO): vibe_on_audio owns the sequencer, the
 * voices and every MIDI send. The control flow (events + draw) edits
 * patterns through a double buffer with an acknowledge counter, asks for
 * play/stop through request counters, and previews key notes through a
 * single-writer ring. Parameters are host-managed (vibe_params).
 *
 * Copyright (C) 2026 Jokin Delgado. Built with the VIBE FM SDK (Apache-2.0).
 */
#include "vibe.h"
#include "vibe_dsp.h"
#include "vibe_gfx.h"

VIBE_PARALLEL_AUDIO

#define NTRACK 3
#define NSTEPS 16
#define NVOICE 8

/* ---------- parameters (ids are permanent: DAW automation hangs on them) ---------- */
enum {
  P_TEMPO, P_ROOT, P_GATE, P_SWING,
  P_CH1, P_CH2, P_CH3,
  P_DEN1, P_DEN2, P_DEN3,
  P_MIX1_LEVEL, P_MIX1_PAN, P_MIX1_MUTE,
  P_MIX2_LEVEL, P_MIX2_PAN, P_MIX2_MUTE,
  P_MIX3_LEVEL, P_MIX3_PAN, P_MIX3_MUTE,
  P_MIX_SELECT, P_COUNT
};
static const char *const CH_CHOICES[3] = { "5/6", "7/8", "11/12" };
static const vibe_param PARAMS[P_COUNT] = {
  { "tempo",       "Tempo",       40, 240, 120, "BPM", 0, 0 },
  { "root",        "Root",        36,  60,  48, "",   25, 0 },
  { "gate",        "Gate",       0.1f, 1, 0.5f, "",    0, 0 },
  { "swing",       "Swing",        0,   1,   0, "",    0, 0 },
  { "ch_a",        "FM-1 A chan",  0,   2,   0, "",    3, CH_CHOICES },
  { "ch_b",        "FM-1 B chan",  0,   2,   1, "",    3, CH_CHOICES },
  { "ch_c",        "FM-1 C chan",  0,   2,   2, "",    3, CH_CHOICES },
  { "den_a",       "FM-1 A density", 0, 1,   1, "",    0, 0 },
  { "den_b",       "FM-1 B density", 0, 1,   1, "",    0, 0 },
  { "den_c",       "FM-1 C density", 0, 1,   1, "",    0, 0 },
  { "mix_1_level", "FM-1 A level", 0,   1, 0.8f, "",   0, 0 },
  { "mix_1_pan",   "FM-1 A pan",  -1,   1, -0.3f, "",  0, 0 },
  { "mix_1_mute",  "FM-1 A mute",  0,   1,   0, "",    2, 0 },
  { "mix_2_level", "FM-1 B level", 0,   1, 0.8f, "",   0, 0 },
  { "mix_2_pan",   "FM-1 B pan",  -1,   1,   0, "",    0, 0 },
  { "mix_2_mute",  "FM-1 B mute",  0,   1,   0, "",    2, 0 },
  { "mix_3_level", "FM-1 C level", 0,   1, 0.8f, "",   0, 0 },
  { "mix_3_pan",   "FM-1 C pan",  -1,   1, 0.3f, "",   0, 0 },
  { "mix_3_mute",  "FM-1 C mute",  0,   1,   0, "",    2, 0 },
  { "mix_select",  "Track",        1,   3,   1, "",    3, 0 }
};
static const char *const GROUPS[P_COUNT] = {
  "GLOBAL", "GLOBAL", "GLOBAL", "GLOBAL",
  "TRACKS", "TRACKS", "TRACKS",
  "TRACKS", "TRACKS", "TRACKS",
  "MIXER", "MIXER", "MIXER", "MIXER", "MIXER", "MIXER", "MIXER", "MIXER", "MIXER",
  "MIXER"
};

/* ---------- musical data ---------- */
static const int CH_BASE[3] = { 5, 7, 11 };            /* first channel of each pair (1-based) */
static const int SCALE[7] = { 0, 2, 3, 5, 7, 8, 10 };  /* natural minor */
static const int OCT_OFF[NTRACK] = { -12, 0, 12 };
static const int DEG[NTRACK][NSTEPS] = {
  { 0, 0, 3, 0,  0, 0, 5, 3,  0, 0, 3, 0,  7, 5, 3, 2 },
  { 0, 2, 4, 7,  9, 7, 4, 2,  0, 2, 4, 7, 11, 9, 7, 4 },
  { 7, 0, 0, 0,  0, 0, 0, 9,  0, 0, 11, 0, 0, 0, 7, 0 }
};
static const uint16_t PAT_DEF[NTRACK] = {
  (uint16_t)((1u << 0) | (1u << 3) | (1u << 6) | (1u << 8) | (1u << 11) | (1u << 14)),
  (uint16_t)0xFFFFu,
  (uint16_t)((1u << 0) | (1u << 7) | (1u << 10))
};
static const uint32_t TRKCOL[NTRACK] = { 0xFF8A1F, 0x35C4FF, 0x9DFF57 };
static const char *const NOTE_NAMES[12] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };

/* ---------- shared state (see the two-flows rules in the header comment) ---------- */
static float sr_g;                                   /* set in init, read everywhere */
static uint16_t pat[2][NTRACK];                      /* pattern double buffer (bit = step on) */
static volatile int pat_front;                       /* control writes (after VIBE_RELEASE) */
static volatile int pat_ack;                         /* audio writes: the front it is using */
static volatile int play_req;                        /* control writes: request counter */
static volatile int play_req_val;                    /* control writes: 1 = play, 0 = stop */
static uint8_t q_note[16];                           /* preview-note ring: control -> audio */
static float q_vel[16];
static volatile int q_head;                          /* control writes */
static volatile int q_tail;                          /* audio writes */
static volatile int cur_step = -1;                   /* audio writes, draw reads */
static volatile int cur_bar;                         /* audio writes */
static volatile int cur_playing;                     /* audio writes */
static volatile float cur_bpm = 120;                 /* audio writes */
static volatile int cur_host;                        /* audio writes: 1 = host transport leads */

/* ---------- control-flow state ---------- */
static int page;                                     /* 0 SEQ, 1 SOUND */
static int help;
static float root_f = 48;                            /* encoder accumulator for ROOT */
static int pend_t[8], pend_s[8], pend_n;             /* queued pattern toggles */
static float snd_val[12];                            /* SOUND page FOCUS mirrors */
static vibe_device_info dev;
static uint16_t stage_fb[960 * 540];
static const char *const HELP[] = {
  "PLAY / STOP", "start / stop - asks a Link session too",
  "PADS", "toggle steps of the selected FM-1",
  "ENC 1-4", "tempo / root / density / gate",
  "A / B", "select FM-1 A, B or C",
  "F1-F3", "mute FM-1 A, B, C",
  "KEYS", "set the root note (sounds a preview)",
  "K1 / K6", "SOUND page / SEQ page",
  "DATA+ENTER", "focus: reach every control on screen",
  "HOME", "this overview"
};

/* ---------- audio-flow state ---------- */
typedef struct { float phase, inc, amp, coef, gl, gr; int on; } voice;
static voice V[NVOICE];
static int voice_next;
static uint64_t sample_pos;
static int own_playing, play_req_seen;
static int prev_playing, cc123_pending;
static long long last_k;                             /* host mode: last 16th processed */
static long long own_k;                              /* own mode: next 16th to fire */
static double next_step_sample;                      /* own mode: absolute sample of next boundary */
static int act_note[NTRACK];
static double act_off[NTRACK];
static int sent_cc7[NTRACK], sent_cc10[NTRACK];

static int sel_track(void) {
  int s = (int)(vibe_param_get(P_MIX_SELECT) + 0.5f) - 1;
  return s < 0 ? 0 : (s > 2 ? 2 : s);
}
static int track_param(int t, int kind) {            /* kind: 0 level, 1 pan, 2 mute */
  return P_MIX1_LEVEL + t * 3 + kind;
}
static int chan_idx(int pair) {
  if (pair < 0) pair = 0; if (pair > 2) pair = 2;
  return CH_BASE[pair] - 1;                          /* 0-based MIDI channel */
}
static int degree_semi(int deg) { return SCALE[deg % 7] + 12 * (deg / 7); }

/* ---------- voices (internal preview sound; audio flow only) ---------- */
static void voice_trigger(int note, float vel01, float pan, int track) {
  voice *v = &V[voice_next]; voice_next = (voice_next + 1) % NVOICE;
  static const float DECAY[NTRACK] = { 0.35f, 0.18f, 0.5f };
  v->phase = 0;
  v->inc = vd_mtof((float)note) / sr_g;
  v->amp = vel01 * 0.5f;
  v->coef = vd_coef(track < 0 ? 0.3f : DECAY[track], sr_g);
  v->gl = pan <= 0 ? 1.0f : 1.0f - pan;
  v->gr = pan >= 0 ? 1.0f : 1.0f + pan;
  v->on = 1;
}

/* ---------- sequencer (audio flow only) ---------- */
static void note_off_at(int t, int frame, const int *ch) {
  if (act_note[t] < 0) return;
  vibe_midi_send_at((uint8_t)(0x80 | ch[t]), (uint8_t)act_note[t], 0, frame);
  act_note[t] = -1;
}
static void fire_step(long long k, int frame, const uint16_t *pat_cur,
                      const int *ch, const float *lvl, const float *pan,
                      const float *den, const int *mute, int root, float gate, double step_len) {
  if (k < 0) return;
  int step = (int)(k % NSTEPS);
  long long bar = k / NSTEPS;
  cur_step = step; cur_bar = (int)bar;
  for (int t = 0; t < NTRACK; t++) {
    if (mute[t]) continue;
    if (!((pat_cur[t] >> step) & 1u)) continue;
    int h = (t * 31 + step * 17 + (int)(bar & 15) * 13) & 15;      /* deterministic density gate */
    if ((float)h >= den[t] * 16.0f) continue;
    if (lvl[t] < 0.02f) continue;
    int note = root + degree_semi(DEG[t][step]) + OCT_OFF[t];
    if (note < 0 || note > 127) continue;
    int cc7 = (int)(lvl[t] * 127.0f + 0.5f);
    int cc10 = (int)((pan[t] + 1.0f) * 63.5f + 0.5f);
    if (cc7 != sent_cc7[t]) { vibe_midi_send_at((uint8_t)(0xB0 | ch[t]), 7, (uint8_t)cc7, frame); sent_cc7[t] = cc7; }
    if (cc10 != sent_cc10[t]) { vibe_midi_send_at((uint8_t)(0xB0 | ch[t]), 10, (uint8_t)cc10, frame); sent_cc10[t] = cc10; }
    int accent = (step % 4 == 0) ? 110 : ((step % 2 == 0) ? 88 : 76);
    int vel = (int)((float)accent * lvl[t] + 0.5f);
    if (vel < 1) vel = 1; if (vel > 127) vel = 127;
    if (act_note[t] >= 0) note_off_at(t, frame, ch);                /* retrigger: off before on */
    vibe_midi_send_at((uint8_t)(0x90 | ch[t]), (uint8_t)note, (uint8_t)vel, frame);
    act_note[t] = note;
    act_off[t] = (double)sample_pos + (double)frame + (double)gate * step_len;
    voice_trigger(note, (float)vel / 127.0f * lvl[t], pan[t], t);
  }
}

void vibe_on_audio(const float *in, float *out_l, float *out_r, int frames) {
  (void)in;
  float tempo = vibe_param_get(P_TEMPO);
  int root = (int)(vibe_param_get(P_ROOT) + 0.5f);
  float gate = vibe_param_get(P_GATE);
  float swing = vibe_param_get(P_SWING);
  int ch[NTRACK], mute[NTRACK];
  float lvl[NTRACK], pan[NTRACK], den[NTRACK];
  for (int t = 0; t < NTRACK; t++) {
    ch[t] = chan_idx((int)(vibe_param_get(P_CH1 + t) + 0.5f));
    den[t] = vibe_param_get(P_DEN1 + t);
    lvl[t] = vibe_param_get(track_param(t, 0));
    pan[t] = vibe_param_get(track_param(t, 1));
    mute[t] = vibe_param_get(track_param(t, 2)) > 0.5f;
  }
  int pf = pat_front; VIBE_ACQUIRE(); pat_ack = pf;
  uint16_t pat_cur[NTRACK];
  for (int t = 0; t < NTRACK; t++) pat_cur[t] = pat[pf][t];

  if (play_req != play_req_seen) {                                   /* control asked play/stop */
    play_req_seen = play_req;
    own_playing = play_req_val;
    if (own_playing) { own_k = 0; next_step_sample = (double)sample_pos; }
  }
  const vibe_transport_info *tr = vibe_transport();
  int host_leads = tr->has && tr->playing && tr->bpm > 1.0f;
  int playing_now = host_leads || (!tr->has && own_playing);
  float bpm = host_leads ? tr->bpm : tempo;
  double spb = (double)sr_g * 60.0 / (double)bpm;                    /* samples per quarter note */
  double step_len = spb * 0.25;
  if (playing_now && !prev_playing) {                                /* rising edge: (re)sync */
    if (host_leads) last_k = (long long)(tr->beat * 4.0 + 1e-6) - 1;
    else { own_k = 0; next_step_sample = (double)sample_pos; }
  }
  if (!playing_now && prev_playing) {                                /* falling edge: silence the FM-1s */
    for (int t = 0; t < NTRACK; t++) act_off[t] = (double)sample_pos;
    cc123_pending = 1; cur_step = -1;
  }
  prev_playing = playing_now; cur_playing = playing_now;
  cur_bpm = bpm; cur_host = tr->has ? 1 : 0;
  for (int t = 0; t < NTRACK; t++) if (mute[t] && act_note[t] >= 0) act_off[t] = (double)sample_pos;

  while (q_tail != q_head) {                                         /* key previews from the control flow */
    VIBE_ACQUIRE();
    int i = q_tail & 15;
    voice_trigger(q_note[i], q_vel[i], 0.0f, -1);
    q_tail++;
  }

  for (int f = 0; f < frames; f++) {
    double now = (double)sample_pos + (double)f;
    for (int t = 0; t < NTRACK; t++)
      if (act_note[t] >= 0 && act_off[t] <= now) note_off_at(t, f, ch);
    if (f == 0 && cc123_pending) {
      for (int t = 0; t < NTRACK; t++) vibe_midi_send_at((uint8_t)(0xB0 | ch[t]), 123, 0, 0);
      cc123_pending = 0;
    }
    if (host_leads) {
      if ((double)last_k > tr->beat * 4.0 + 1.0)                     /* host looped / located back: resync */
        last_k = (long long)(tr->beat * 4.0 + 1e-6) - 1;
      for (;;) {
        long long k = last_k + 1;
        double bk = (double)k * 0.25 + ((k & 1) ? (double)swing * 0.125 : 0.0);
        double fk = (bk - tr->beat) * spb;
        if (fk >= (double)frames) break;
        if (fk < -4.0 * spb) { last_k = (long long)(tr->beat * 4.0 + 1e-6) - 1; continue; }  /* located far ahead */
        if (fk < (double)f) {                                        /* boundary just behind us (transport start): play it now, up to one step late */
          if (fk > -step_len) fire_step(k, f, pat_cur, ch, lvl, pan, den, mute, root, gate, step_len);
          last_k = k; continue;
        }
        if (fk < (double)(f + 1)) { fire_step(k, f, pat_cur, ch, lvl, pan, den, mute, root, gate, step_len); last_k = k; continue; }
        break;                                                       /* boundary is a later frame */
      }
    } else if (playing_now) {
      while (next_step_sample < now + 1.0) {
        fire_step(own_k, f, pat_cur, ch, lvl, pan, den, mute, root, gate, step_len);
        double factor = (own_k & 1) ? (1.0 - (double)swing * 0.5) : (1.0 + (double)swing * 0.5);
        next_step_sample += step_len * factor;
        own_k++;
      }
    }
    float sl = 0, srr = 0;
    for (int i = 0; i < NVOICE; i++) {
      voice *v = &V[i];
      if (!v->on) continue;
      float s = vd_sin(v->phase) * v->amp;
      sl += s * v->gl; srr += s * v->gr;
      v->phase += v->inc; if (v->phase >= 1.0f) v->phase -= 1.0f;
      v->amp *= v->coef;
      if (v->amp < 0.0001f) v->on = 0;
    }
    out_l[f] = vd_tanh(sl * 0.9f) * 0.85f;
    out_r[f] = vd_tanh(srr * 0.9f) * 0.85f;
  }
  sample_pos += (uint64_t)frames;
}

/* ---------- control flow: init + events ---------- */
static void queue_toggle(int t, int s) {
  if (pend_n < 8) { pend_t[pend_n] = t; pend_s[pend_n] = s; pend_n++; }
}
static void ask_play(int playing) {
  if (vibe_transport()->has) vibe_transport_ask_play(playing);       /* Link session (SDK 31) */
  vibe_transport_out(playing);                                       /* MIDI START/STOP to the FM-1s */
  play_req_val = playing; play_req++;
}
static void toggle_mute(int t) {
  vibe_param_set(track_param(t, 2), vibe_param_get(track_param(t, 2)) > 0.5f ? 0.0f : 1.0f);
}

void vibe_on_init(float sample_rate) {
  sr_g = sample_rate;
  vibe_notes(VIBE_NOTES);
  vibe_params(PARAMS, P_COUNT);
  vibe_param_groups(GROUPS);
  vibe_clock_out(1);
  vibe_tempo_set(120);
  vibe_device(&dev);
  for (int t = 0; t < NTRACK; t++) { pat[0][t] = PAT_DEF[t]; pat[1][t] = PAT_DEF[t]; act_note[t] = -1; sent_cc7[t] = -1; sent_cc10[t] = -1; }
  pat_front = 0; pat_ack = 0;
  vibe_label(VB_F1, "MUTE A"); vibe_label(VB_F2, "MUTE B"); vibe_label(VB_F3, "MUTE C");
  vibe_label(VB_K1, "SOUND"); vibe_label(VB_K6, "SEQ");
  vf_clicks(1);
  vibe_stage(stage_fb, 960, 540, 0x0B0F14, 0);
  vibe_log("TRIPLE LINK 0.1.0");
}

void vibe_on_event(const vibe_event *e) {
  int fid, r = vf_event(e, &fid);
  if (r == VF_PRESS) {
    if (fid == 1) ask_play(cur_playing ? 0 : 1);
    else if (fid >= 200 && fid < 200 + NTRACK) toggle_mute(fid - 200);
    return;
  }
  if (r == VF_CHANGED && fid >= 100 && fid < 112) {
    static const int SND_PARAM[12] = { P_CH1, P_DEN1, P_MIX1_LEVEL, P_MIX1_PAN,
                                       P_CH2, P_DEN2, P_MIX2_LEVEL, P_MIX2_PAN,
                                       P_CH3, P_DEN3, P_MIX3_LEVEL, P_MIX3_PAN };
    vibe_param_set(SND_PARAM[fid - 100], snd_val[fid - 100]);
    return;
  }
  if (r != VF_NO) return;

  if (e->type == VIBE_EV_BUTTON && e->down) {
    if (e->id == VB_HOME) help = !help;
    else if (e->id == VB_RETURN) { if (help) help = 0; else page = 0; }
    else if (e->id == VB_PLAY) ask_play(1);
    else if (e->id == VB_STOP) ask_play(0);
    else if (e->id == VB_K1) page = 1;
    else if (e->id == VB_K6) page = 0;
    else if (e->id >= VB_F1 && e->id <= VB_F3) toggle_mute(e->id - VB_F1);
  }
  if (e->type == VIBE_EV_PAD && e->down && e->id < NSTEPS) queue_toggle(sel_track(), e->id);
  if (e->type == VIBE_EV_ENCODER) {
    int sel = sel_track();
    if (e->id == VE_1) {
      float nt = vd_clamp(vibe_param_get(P_TEMPO) + e->value, 40, 240);
      vibe_param_set(P_TEMPO, nt); vibe_tempo_set(nt);
      if (vibe_transport()->has) vibe_transport_ask_tempo(nt);       /* user turned TEMPO: lead Link */
    } else if (e->id == VE_2) {
      root_f = vd_clamp(root_f + e->value, 36, 60);
      vibe_param_set(P_ROOT, (float)(int)(root_f + 0.5f));
    } else if (e->id == VE_3) {
      vibe_param_set(P_DEN1 + sel, vd_clamp(vibe_param_get(P_DEN1 + sel) + e->value * 0.05f, 0, 1));
    } else if (e->id == VE_4) {
      vibe_param_set(P_GATE, vd_clamp(vibe_param_get(P_GATE) + e->value * 0.05f, 0.1f, 1));
    } else if (e->id == VE_A) {
      vibe_param_set(P_MIX_SELECT, (float)((sel + NTRACK - 1) % NTRACK + 1));
    } else if (e->id == VE_B) {
      vibe_param_set(P_MIX_SELECT, (float)((sel + 1) % NTRACK + 1));
    }
  }
  if (e->type == VIBE_EV_NOTE && e->down) {
    root_f = vd_clamp((float)e->id, 36, 60);
    vibe_param_set(P_ROOT, root_f);
    int i = q_head & 15; q_note[i] = e->id; q_vel[i] = e->value; VIBE_RELEASE(); q_head++;
  }
  if (e->type == VIBE_EV_PARAM) {
    if (e->id == P_TEMPO) vibe_tempo_set(vibe_param_get(P_TEMPO));
    if (e->id == P_ROOT) root_f = vibe_param_get(P_ROOT);
  }
  if (e->type == VIBE_EV_TOUCH && e->id == VIBE_TOUCH_DOWN && !help) {
    int x = VIBE_TOUCH_X(e), y = VIBE_TOUCH_Y(e);
    if (y >= 40 && y < 68) { if (x >= 10 && x < 120) page = 0; else if (x >= 126 && x < 236) page = 1; }
    else if (page == 0 && x >= 70 && y >= 80) {
      int t = (y - 80) / 54, s = (x - 70) / 25;
      if (t >= 0 && t < NTRACK && (y - 80) % 54 < 46 && s >= 0 && s < NSTEPS) {
        vibe_param_set(P_MIX_SELECT, (float)(t + 1));
        queue_toggle(t, s);
      }
    }
  }
}

/* ---------- drawing ---------- */
#define COL_BG 0x0B0F14
#define COL_PANEL 0x1A2129
#define COL_CELL 0x232C36
#define COL_TXT 0xE8EEF2
#define COL_DIM 0x8A97A3
#define COL_ACC 0xFF8A1F
static const char *const TRKNAME[NTRACK] = { "FM-1 A", "FM-1 B", "FM-1 C" };

static void buf_cat(char *dst, const char *src) {
  if (dst == src) return;                            /* aliased append would self-copy forever */
  int n = 0; while (dst[n]) n++;
  int i = 0; while (src[i]) dst[n++] = src[i++];
  dst[n] = 0;
}
static void draw_header(void) {
  char buf[32], num[12];
  vg_text("TRIPLE LINK", 10, 8, VG_BOLD, COL_ACC, VG_LEFT);
  buf[0] = 0; buf_cat(buf, cur_host ? "HOST" : "OWN");
  buf_cat(buf, cur_playing ? " PLAY " : " STOP ");
  buf_cat(buf, vg_itoa(cur_bar + 1, num));
  buf_cat(buf, "."); buf_cat(buf, vg_itoa((cur_step < 0 ? 0 : cur_step / 4) + 1, num));
  vg_text(buf, 232, 10, VG_MED, COL_TXT, VG_CENTER);
  buf[0] = 0; buf_cat(buf, vg_itoa((int)(cur_bpm + 0.5f), num)); buf_cat(buf, " BPM");
  vg_text(buf, 372, 4, VG_BIG, COL_TXT, VG_RIGHT);
  vg_round(380, 6, 90, 28, 5, cur_playing ? 0x3FAE5A : COL_PANEL);
  vg_text(cur_playing ? "STOP" : "PLAY", 425, 11, VG_MED, cur_playing ? 0x000000 : COL_TXT, VG_CENTER);
}
static void draw_tabs(void) {
  vg_round(10, 41, 110, 26, 5, page == 0 ? COL_ACC : COL_PANEL);
  vg_text("SEQ", 65, 46, VG_MED, page == 0 ? 0x000000 : COL_DIM, VG_CENTER);
  vg_round(126, 41, 110, 26, 5, page == 1 ? COL_ACC : COL_PANEL);
  vg_text("SOUND", 181, 46, VG_MED, page == 1 ? 0x000000 : COL_DIM, VG_CENTER);
}
static void draw_lane(int t, int y, int cell_x, int pitch, int cell_w, int cell_h, int font) {
  char buf[16];
  int muted = vibe_param_get(track_param(t, 2)) > 0.5f;
  vg_text(TRKNAME[t], 10, y + 2, font, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
  int pair = (int)(vibe_param_get(P_CH1 + t) + 0.5f); if (pair < 0) pair = 0; if (pair > 2) pair = 2;
  buf[0] = 0; buf_cat(buf, "CH "); buf_cat(buf, CH_CHOICES[pair]);
  vg_text(buf, 10, y + cell_h - 16, VG_SMALL, COL_DIM, VG_LEFT);
  for (int s = 0; s < NSTEPS; s++) {
    int x = cell_x + s * pitch;
    int on = (pat[pat_front][t] >> s) & 1u;
    uint32_t c = on ? (muted ? vg_mix(TRKCOL[t], COL_BG, 0.65f) : TRKCOL[t])
                    : (s % 4 == 0 ? 0x2B3644 : COL_CELL);
    vg_round(x, y, cell_w, cell_h, 4, c);
    if (cur_playing && s == cur_step) vg_frame(x - 1, y - 1, cell_w + 2, cell_h + 2, 2, 0xFFFFFF);
  }
}
static void draw_seq_page(void) {
  int sel = sel_track();
  for (int t = 0; t < NTRACK; t++) {
    int y = 80 + t * 54;
    draw_lane(t, y, 70, 25, 23, 46, VG_BOLD);
    if (t == sel) vg_frame(66, y - 3, 408, 52, 2, COL_TXT);
  }
  static const char *const LBL[4] = { "TEMPO", "ROOT", "GATE", "DENS" };
  char buf[16];
  float vals[4];
  vals[0] = vibe_param_get(P_TEMPO);
  vals[1] = vibe_param_get(P_ROOT);
  vals[2] = vibe_param_get(P_GATE);
  vals[3] = vibe_param_get(P_DEN1 + sel);
  for (int i = 0; i < 4; i++) {
    int x = 10 + i * 115;
    vg_text(LBL[i], x + 57, 238, VG_SMALL, COL_DIM, VG_CENTER);
    if (i == 0) vg_text(vg_itoa((int)(vals[0] + 0.5f), buf), x + 57, 252, VG_BIG, COL_TXT, VG_CENTER);
    else if (i == 1) {
      int n = (int)(vals[1] + 0.5f);
      char num[12];
      buf[0] = 0; buf_cat(buf, NOTE_NAMES[n % 12]); buf_cat(buf, vg_itoa(n / 12 - 1, num));
      vg_text(buf, x + 57, 252, VG_BIG, COL_TXT, VG_CENTER);
    } else {
      char num[12];
      buf[0] = 0; buf_cat(buf, vg_itoa((int)(vals[i] * 100.0f + 0.5f), num)); buf_cat(buf, "%");
      vg_text(buf, x + 57, 252, VG_BIG, COL_TXT, VG_CENTER);
    }
  }
  vibe_led_ring(VE_1, (vals[0] - 40.0f) / 200.0f, 0);
  vibe_led_ring(VE_2, (vals[1] - 36.0f) / 24.0f, 0);
  vibe_led_ring(VE_3, vals[3], 0);
  vibe_led_ring(VE_4, (vals[2] - 0.1f) / 0.9f, 0);
  vf_begin();
  vf_button(1, 380, 6, 90, 28);
  vf_encoder(VE_1, 10, 242, 115, 36);
  vf_encoder(VE_2, 125, 242, 115, 36);
  vf_encoder(VE_3, 240, 242, 115, 36);
  vf_encoder(VE_4, 355, 242, 115, 36);
  vf_end(COL_ACC);
}
static void draw_sound_page(void) {
  static const char *const LBL[4] = { "CHAN", "DENS", "LEVEL", "PAN" };
  static const int SND_PARAM[12] = { P_CH1, P_DEN1, P_MIX1_LEVEL, P_MIX1_PAN,
                                     P_CH2, P_DEN2, P_MIX2_LEVEL, P_MIX2_PAN,
                                     P_CH3, P_DEN3, P_MIX3_LEVEL, P_MIX3_PAN };
  static const float SND_MIN[4] = { 0, 0, 0, -1 }, SND_MAX[4] = { 2, 1, 1, 1 }, SND_STEP[4] = { 1, 0.05f, 0.05f, 0.05f };
  char buf[16];
  vf_begin();
  for (int t = 0; t < NTRACK; t++) {
    int y = 80 + t * 62;
    int muted = vibe_param_get(track_param(t, 2)) > 0.5f;
    vg_text(TRKNAME[t], 10, y + 2, VG_BOLD, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
    vg_round(10, y + 22, 76, 26, 5, muted ? 0x7A2E2E : COL_PANEL);
    vg_text(muted ? "MUTED" : "MUTE", 48, y + 27, VG_SMALL, COL_TXT, VG_CENTER);
    vf_button(200 + t, 10, y + 22, 76, 26);
    for (int j = 0; j < 4; j++) {
      int idx = t * 4 + j;
      int x = 120 + j * 90;
      if (!(vf_editing() && vf_focus() == 100 + idx)) snd_val[idx] = vibe_param_get(SND_PARAM[idx]);
      vg_text(LBL[j], x + 41, y, VG_SMALL, COL_DIM, VG_CENTER);
      if (j == 0) {
        int pair = (int)(snd_val[idx] + 0.5f); if (pair < 0) pair = 0; if (pair > 2) pair = 2;
        vg_text(CH_CHOICES[pair], x + 41, y + 16, VG_BIG, COL_TXT, VG_CENTER);
      } else if (j == 3) {
        vg_text(vg_itoa((int)(snd_val[idx] * 50.0f), buf), x + 41, y + 16, VG_BIG, COL_TXT, VG_CENTER);
      } else {
        char num[12];
        buf[0] = 0; buf_cat(buf, vg_itoa((int)(snd_val[idx] * 100.0f + 0.5f), num)); buf_cat(buf, "%");
        vg_text(buf, x + 41, y + 16, VG_BIG, COL_TXT, VG_CENTER);
      }
      vf_value(100 + idx, x, y + 12, 82, 34, &snd_val[idx], SND_MIN[j], SND_MAX[j], SND_STEP[j]);
    }
  }
  vf_end(COL_ACC);
}

void vibe_on_draw(uint16_t *fb) {
  (void)fb;
  if (pend_n && pat_ack == pat_front) {                              /* apply queued pattern edits */
    int back = 1 - pat_front;
    for (int t = 0; t < NTRACK; t++) pat[back][t] = pat[pat_front][t];
    for (int i = 0; i < pend_n; i++) pat[back][pend_t[i]] ^= (uint16_t)(1u << pend_s[i]);
    VIBE_RELEASE(); pat_front = back; pend_n = 0;
  }
  vg_clear(COL_BG);
  if (help) { vg_controls("TRIPLE LINK", HELP, (int)(sizeof HELP / sizeof HELP[0] / 2)); return; }
  draw_header();
  draw_tabs();
  if (page == 0) draw_seq_page(); else draw_sound_page();
  int sel = sel_track();
  for (int i = 0; i < NSTEPS; i++) {
    int on = (pat[pat_front][sel] >> i) & 1u;
    vibe_led_pad(i, on ? TRKCOL[sel] : 0x1C242E, (cur_playing && i == cur_step) ? 1.0f : (on ? 0.85f : 0.25f));
  }
  for (int t = 0; t < NTRACK; t++)
    vibe_led_button(VB_F1 + t, TRKCOL[t], vibe_param_get(track_param(t, 2)) > 0.5f ? 0.15f : 0.9f);
  vibe_led_button(VB_PLAY, 0x57FF8A, cur_playing ? 1.0f : 0.15f);
  vibe_led_button(VB_STOP, 0xFF5757, cur_playing ? 0.15f : 0.8f);
}

void vibe_on_stage(uint16_t *fb, int w, int h) {
  (void)fb; (void)h;
  char buf[24], num[12];
  vg_clear(COL_BG);
  vg_text("TRIPLE LINK", 24, 14, VG_BIG | VG_X2, COL_ACC, VG_LEFT);
  buf[0] = 0; buf_cat(buf, vg_itoa((int)(cur_bpm + 0.5f), num)); buf_cat(buf, " BPM");
  buf_cat(buf, cur_playing ? "  PLAY" : "  STOP");
  vg_text(buf, w - 24, 14, VG_BIG | VG_X2, COL_TXT, VG_RIGHT);
  for (int t = 0; t < NTRACK; t++) {
    int y = 116 + t * 128;
    int muted = vibe_param_get(track_param(t, 2)) > 0.5f;
    vg_text(TRKNAME[t], 16, y + 30, VG_MED | VG_X2, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
    for (int s = 0; s < NSTEPS; s++) {
      int x = 96 + s * 54;
      int on = (pat[pat_front][t] >> s) & 1u;
      uint32_t c = on ? (muted ? vg_mix(TRKCOL[t], COL_BG, 0.65f) : TRKCOL[t]) : (s % 4 == 0 ? 0x2B3644 : COL_CELL);
      vg_round(x, y, 50, 92, 6, c);
      if (cur_playing && s == cur_step) vg_frame(x - 2, y - 2, 54, 96, 3, 0xFFFFFF);
    }
  }
  vg_text("The stage is a view - display and controls do everything", 24, 508, VG_SMALL | VG_X2, COL_DIM, VG_LEFT);
}
