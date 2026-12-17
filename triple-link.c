/* SPDX-License-Identifier: AGPL-3.0-or-later
 * TRIPLE LINK 0.3.1 - conductor for three M-VAVE FM-1 units.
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
 * Block 2: patterns and settings persist (vibe_store_* from the control
 * flow only, plus VIBE_EV_SAVE when the host keeps its state), the DAW
 * Editor gets one card per group with the selected pattern as a drawable
 * curve, the mixer is complete (level/pan/mute/solo/arm, SDK 11), the
 * default patterns are musical (bass groove / arpeggio / sparse melody)
 * and F4 or the extra pads of a bigger grid mutate a pattern live.
 * Solo: while any track is soloed only soloed tracks sound. Arm: an
 * armed track plays every active step (its density gate is bypassed)
 * with an accent boost - the "this FM-1 is live" switch.
 *
 * Block 3 (the "extra VIBE"): on an 8x8 pad grid (Launchpad-style,
 * SDK 20) the pads become the whole instrument - rows 0-5 are the
 * three patterns (two rows of 8 steps per FM-1), row 6 is transport /
 * mutate / mute / reset, row 7 selects tracks and toggles solo, arm
 * and save; every pad LED mirrors steps, playhead and control state.
 * On the base 16 pads nothing changes. The stage (960x540) is a live
 * view with channel and M/S/A badges, bar.beat and the Link state,
 * and a tap on a lane toggles that step. LINK LEAD (on by default)
 * decides whether PLAY / STOP / TEMPO also lead a Link session -
 * asks only ever leave from a user action, never on their own.
 * STRUM (off by default): an onset on IN 1 plays the next note of a
 * minor arpeggio on the selected FM-1 - strum a guitar, the FM-1
 * answers.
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
  P_MIX1_LEVEL, P_MIX1_PAN, P_MIX1_MUTE, P_MIX1_SOLO, P_MIX1_ARM,
  P_MIX2_LEVEL, P_MIX2_PAN, P_MIX2_MUTE, P_MIX2_SOLO, P_MIX2_ARM,
  P_MIX3_LEVEL, P_MIX3_PAN, P_MIX3_MUTE, P_MIX3_SOLO, P_MIX3_ARM,
  P_MIX_SELECT, P_LINK_LEAD, P_STRUM, P_PREVIEW, P_COUNT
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
  { "mix_1_solo",  "FM-1 A solo",  0,   1,   0, "",    2, 0 },
  { "mix_1_arm",   "FM-1 A arm",   0,   1,   0, "",    2, 0 },
  { "mix_2_level", "FM-1 B level", 0,   1, 0.8f, "",   0, 0 },
  { "mix_2_pan",   "FM-1 B pan",  -1,   1,   0, "",    0, 0 },
  { "mix_2_mute",  "FM-1 B mute",  0,   1,   0, "",    2, 0 },
  { "mix_2_solo",  "FM-1 B solo",  0,   1,   0, "",    2, 0 },
  { "mix_2_arm",   "FM-1 B arm",   0,   1,   0, "",    2, 0 },
  { "mix_3_level", "FM-1 C level", 0,   1, 0.8f, "",   0, 0 },
  { "mix_3_pan",   "FM-1 C pan",  -1,   1, 0.3f, "",   0, 0 },
  { "mix_3_mute",  "FM-1 C mute",  0,   1,   0, "",    2, 0 },
  { "mix_3_solo",  "FM-1 C solo",  0,   1,   0, "",    2, 0 },
  { "mix_3_arm",   "FM-1 C arm",   0,   1,   0, "",    2, 0 },
  { "mix_select",  "Track",        1,   3,   1, "",    3, 0 },
  { "link_lead",   "Link lead",    0,   1,   1, "",    2, 0 },
  { "strum",       "Strum in",     0,   1,   0, "",    2, 0 },
  { "preview",     "Preview sound", 0,  1,   1, "",    2, 0 }
};
static const char *const GROUPS[P_COUNT] = {
  "GLOBAL", "GLOBAL", "GLOBAL", "GLOBAL",
  "TRACKS", "TRACKS", "TRACKS",
  "TRACKS", "TRACKS", "TRACKS",
  "MIXER", "MIXER", "MIXER", "MIXER", "MIXER",
  "MIXER", "MIXER", "MIXER", "MIXER", "MIXER",
  "MIXER", "MIXER", "MIXER", "MIXER", "MIXER",
  "MIXER", "GLOBAL", "GLOBAL", "GLOBAL"
};

/* ---------- musical data ---------- */
static const int CH_BASE[3] = { 5, 7, 11 };            /* first channel of each pair (1-based) */
static const int SCALE[7] = { 0, 2, 3, 5, 7, 8, 10 };  /* natural minor */
static const int OCT_OFF[NTRACK] = { -12, 0, 12 };
/* Default patterns (natural minor degrees; see README "Patrones por defecto"):
 * A = bass groove (root-heavy, syncopated), B = minor arpeggio in 16ths
 * with two breaths, C = sparse melody a twelfth above the root. */
static const int DEG[NTRACK][NSTEPS] = {
  { 0, 0, 0, 0,  0, 0, 3, 0,  0, 0, 4, 0,  0, 0, 2, 0 },
  { 0, 2, 4, 7,  9, 7, 4, 2,  0, 2, 4, 7, 11, 9, 7, 4 },
  { 7, 0, 0, 0,  0, 0, 0, 9,  0, 0, 11, 0,  0, 0, 9, 0 }
};
static const uint16_t PAT_DEF[NTRACK] = {
  (uint16_t)((1u << 0) | (1u << 3) | (1u << 6) | (1u << 8) | (1u << 10) | (1u << 14)),
  (uint16_t)(0xFFFFu & ~((1u << 5) | (1u << 13))),
  (uint16_t)((1u << 0) | (1u << 7) | (1u << 10) | (1u << 14))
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
static int pend_t[32], pend_s[32], pend_v[32], pend_n;  /* queued pattern edits (v: -1 toggle, 0/1 set) */
static int store_dirty;                              /* control flow: state changed since last save */
static int draw_count;                               /* control flow: throttles the autosave */
static int reset_pending;                            /* control flow: restore PAT_DEF at the next draw */
static float snd_val[12];                            /* SOUND page FOCUS mirrors */
static vibe_device_info dev;
static uint16_t stage_fb[960 * 540];
static const char *const HELP[] = {
  "PLAY / STOP", "start / stop - asks a Link session too",
  "PADS", "toggle steps of the selected FM-1",
  "PADS 8X8", "rows: 3 patterns / transport+mutate+mute / select+solo+arm+save",
  "LINK LEAD", "GLOBAL: PLAY/STOP/TEMPO lead a Link session (your presses only)",
  "STRUM IN", "GLOBAL: an onset on IN 1 plays the next arp note",
  "PREVIEW", "GLOBAL: internal preview voices on/off (off = FM-1 only, stage button too)",
  "ENC 1-4", "tempo / root / density / gate",
  "A / B", "select FM-1 A, B or C",
  "F1-F3", "mute FM-1 A, B, C",
  "F4 / F5 / F6", "mutate selected / reset patterns / save now",
  "SOUND M S A", "mute / solo / arm per FM-1 (arm: full density + accent)",
  "PADS 17+", "on other bigger grids: mutate FM-1 A, B, C in turn",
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
/* strum (audio flow): an onset on IN 1 plays the next arpeggio note */
static const int STRUM_DEG[8] = { 0, 2, 4, 7, 9, 11, 14, 16 };
static float strum_env;
static int strum_idx, strum_note = -1, strum_ch;
static double strum_off_at, strum_refr_until;

static int sel_track(void) {
  int s = (int)(vibe_param_get(P_MIX_SELECT) + 0.5f) - 1;
  return s < 0 ? 0 : (s > 2 ? 2 : s);
}
static int grid8(void) {                             /* SDK 20: an 8x8 pad grid (Launchpad-style) */
  return dev.pad_cols == 8 && dev.pad_rows == 8 && dev.pads >= 64;
}
static int link_lead(void) { return vibe_param_get(P_LINK_LEAD) > 0.5f; }
static int preview_on(void) { return vibe_param_get(P_PREVIEW) > 0.5f; }
static int track_param(int t, int kind) {            /* kind: 0 level, 1 pan, 2 mute, 3 solo, 4 arm */
  return P_MIX1_LEVEL + t * 5 + kind;
}
static int track_audible(int t, const int *mute, const int *solo, int solo_any) {
  return !mute[t] && (!solo_any || solo[t]);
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
                      const float *den, const int *mute, const int *solo, const int *arm,
                      int root, float gate, double step_len) {
  if (k < 0) return;
  int step = (int)(k % NSTEPS);
  long long bar = k / NSTEPS;
  cur_step = step; cur_bar = (int)bar;
  int solo_any = solo[0] || solo[1] || solo[2];
  for (int t = 0; t < NTRACK; t++) {
    if (!track_audible(t, mute, solo, solo_any)) continue;
    if (!((pat_cur[t] >> step) & 1u)) continue;
    int h = (t * 31 + step * 17 + (int)(bar & 15) * 13) & 15;      /* deterministic density gate */
    if (!arm[t] && (float)h >= den[t] * 16.0f) continue;           /* armed: every active step sounds */
    if (lvl[t] < 0.02f) continue;
    int note = root + degree_semi(DEG[t][step]) + OCT_OFF[t];
    if (note < 0 || note > 127) continue;
    int cc7 = (int)(lvl[t] * 127.0f + 0.5f);
    int cc10 = (int)((pan[t] + 1.0f) * 63.5f + 0.5f);
    if (cc7 != sent_cc7[t]) { vibe_midi_send_at((uint8_t)(0xB0 | ch[t]), 7, (uint8_t)cc7, frame); sent_cc7[t] = cc7; }
    if (cc10 != sent_cc10[t]) { vibe_midi_send_at((uint8_t)(0xB0 | ch[t]), 10, (uint8_t)cc10, frame); sent_cc10[t] = cc10; }
    int accent = (step % 4 == 0) ? 110 : ((step % 2 == 0) ? 88 : 76);
    if (arm[t]) accent += 18;                                      /* armed: accent boost */
    int vel = (int)((float)accent * lvl[t] + 0.5f);
    if (vel < 1) vel = 1; if (vel > 127) vel = 127;
    if (act_note[t] >= 0) note_off_at(t, frame, ch);                /* retrigger: off before on */
    vibe_midi_send_at((uint8_t)(0x90 | ch[t]), (uint8_t)note, (uint8_t)vel, frame);
    act_note[t] = note;
    act_off[t] = (double)sample_pos + (double)frame + (double)gate * step_len;
    if (preview_on()) voice_trigger(note, (float)vel / 127.0f * lvl[t], pan[t], t);
  }
}

void vibe_on_audio(const float *in, float *out_l, float *out_r, int frames) {
  float tempo = vibe_param_get(P_TEMPO);
  int root = (int)(vibe_param_get(P_ROOT) + 0.5f);
  float gate = vibe_param_get(P_GATE);
  float swing = vibe_param_get(P_SWING);
  int ch[NTRACK], mute[NTRACK], solo[NTRACK], arm[NTRACK];
  float lvl[NTRACK], pan[NTRACK], den[NTRACK];
  for (int t = 0; t < NTRACK; t++) {
    ch[t] = chan_idx((int)(vibe_param_get(P_CH1 + t) + 0.5f));
    den[t] = vibe_param_get(P_DEN1 + t);
    lvl[t] = vibe_param_get(track_param(t, 0));
    pan[t] = vibe_param_get(track_param(t, 1));
    mute[t] = vibe_param_get(track_param(t, 2)) > 0.5f;
    solo[t] = vibe_param_get(track_param(t, 3)) > 0.5f;
    arm[t] = vibe_param_get(track_param(t, 4)) > 0.5f;
  }
  int solo_any = solo[0] || solo[1] || solo[2];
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
  for (int t = 0; t < NTRACK; t++) if (!track_audible(t, mute, solo, solo_any) && act_note[t] >= 0) act_off[t] = (double)sample_pos;

  while (q_tail != q_head) {                                         /* key previews from the control flow */
    VIBE_ACQUIRE();
    int i = q_tail & 15;
    if (preview_on()) voice_trigger(q_note[i], q_vel[i], 0.0f, -1);
    q_tail++;
  }

  for (int f = 0; f < frames; f++) {
    double now = (double)sample_pos + (double)f;
    for (int t = 0; t < NTRACK; t++)
      if (act_note[t] >= 0 && act_off[t] <= now) note_off_at(t, f, ch);
    if (strum_note >= 0 && strum_off_at <= now) {                    /* strum note off */
      vibe_midi_send_at((uint8_t)(0x80 | strum_ch), (uint8_t)strum_note, 0, f);
      strum_note = -1;
    }
    if (in && vibe_param_get(P_STRUM) > 0.5f) {                      /* strum: onset on IN 1 -> next arp note */
      float a = in[f] < 0 ? -in[f] : in[f];
      float prev = strum_env;
      strum_env += (a - strum_env) * (a > strum_env ? 0.35f : 0.002f);
      if (prev < 0.22f && strum_env >= 0.22f && now >= strum_refr_until) {
        strum_refr_until = now + 0.09 * (double)sr_g;
        int sel = sel_track();
        if (track_audible(sel, mute, solo, solo_any) && lvl[sel] >= 0.02f) {
          int note = root + degree_semi(STRUM_DEG[strum_idx & 7]) + OCT_OFF[sel];
          strum_idx++;
          if (note >= 0 && note <= 127) {
            int vel = 64 + (int)(strum_env * 90.0f); if (vel > 127) vel = 127;
            if (strum_note >= 0) vibe_midi_send_at((uint8_t)(0x80 | strum_ch), (uint8_t)strum_note, 0, f);
            vibe_midi_send_at((uint8_t)(0x90 | ch[sel]), (uint8_t)note, (uint8_t)vel, f);
            strum_note = note; strum_ch = ch[sel];
            strum_off_at = now + 0.18 * (double)sr_g;
            if (preview_on()) voice_trigger(note, (float)vel / 127.0f * lvl[sel], pan[sel], sel);
          }
        }
      }
    }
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
          if (fk > -step_len) fire_step(k, f, pat_cur, ch, lvl, pan, den, mute, solo, arm, root, gate, step_len);
          last_k = k; continue;
        }
        if (fk < (double)(f + 1)) { fire_step(k, f, pat_cur, ch, lvl, pan, den, mute, solo, arm, root, gate, step_len); last_k = k; continue; }
        break;                                                       /* boundary is a later frame */
      }
    } else if (playing_now) {
      while (next_step_sample < now + 1.0) {
        fire_step(own_k, f, pat_cur, ch, lvl, pan, den, mute, solo, arm, root, gate, step_len);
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
static void queue_edit(int t, int s, int v) {        /* v: -1 toggle, 0/1 set */
  if (pend_n < 32) { pend_t[pend_n] = t; pend_s[pend_n] = s; pend_v[pend_n] = v; pend_n++; }
}
static void queue_toggle(int t, int s) { queue_edit(t, s, -1); }

/* ---------- persistence (control flow only, never from audio) ---------- */
#define STORE_NAME "triple-link.dat"
static uint8_t store_buf[128];
static void put_u16(int off, uint16_t v) { store_buf[off] = (uint8_t)(v & 0xFF); store_buf[off + 1] = (uint8_t)(v >> 8); }
static void put_f32(int off, float v) { union { float f; uint8_t b[4]; } u; u.f = v; for (int i = 0; i < 4; i++) store_buf[off + i] = u.b[i]; }
static uint16_t get_u16(int off) { return (uint16_t)(store_buf[off] | (store_buf[off + 1] << 8)); }
static float get_f32(int off) { union { float f; uint8_t b[4]; } u; for (int i = 0; i < 4; i++) u.b[i] = store_buf[off + i]; return u.f; }
/* layout: "TLK1" ver | pat[3] u16 | tempo root gate swing f32 | den[3] lvl[3] pan[3] f32 | ch[3] | mute/solo/arm[9] | select | v2: link_lead strum */
static void save_state(void) {
  store_buf[0] = 'T'; store_buf[1] = 'L'; store_buf[2] = 'K'; store_buf[3] = '1'; store_buf[4] = 3;
  for (int t = 0; t < NTRACK; t++) put_u16(6 + t * 2, pat[pat_front][t]);
  put_f32(12, vibe_param_get(P_TEMPO)); put_f32(16, vibe_param_get(P_ROOT));
  put_f32(20, vibe_param_get(P_GATE)); put_f32(24, vibe_param_get(P_SWING));
  for (int t = 0; t < NTRACK; t++) {
    put_f32(28 + t * 4, vibe_param_get(P_DEN1 + t));
    put_f32(40 + t * 4, vibe_param_get(track_param(t, 0)));
    put_f32(52 + t * 4, vibe_param_get(track_param(t, 1)));
    store_buf[64 + t] = (uint8_t)(int)(vibe_param_get(P_CH1 + t) + 0.5f);
    store_buf[67 + t * 3 + 0] = vibe_param_get(track_param(t, 2)) > 0.5f ? 1 : 0;
    store_buf[67 + t * 3 + 1] = vibe_param_get(track_param(t, 3)) > 0.5f ? 1 : 0;
    store_buf[67 + t * 3 + 2] = vibe_param_get(track_param(t, 4)) > 0.5f ? 1 : 0;
  }
  store_buf[76] = (uint8_t)(int)(vibe_param_get(P_MIX_SELECT) + 0.5f);
  store_buf[77] = link_lead() ? 1 : 0;
  store_buf[78] = vibe_param_get(P_STRUM) > 0.5f ? 1 : 0;
  store_buf[79] = vibe_param_get(P_PREVIEW) > 0.5f ? 1 : 0;
  vibe_store_write(STORE_NAME, store_buf, 80);
  store_dirty = 0;
}
static int load_state(void) {
  int n = vibe_store_read(STORE_NAME, store_buf, (int)sizeof store_buf);
  if (n < 77 || store_buf[0] != 'T' || store_buf[1] != 'L' || store_buf[2] != 'K' || store_buf[3] != '1') return 0;
  for (int t = 0; t < NTRACK; t++) { pat[0][t] = get_u16(6 + t * 2); pat[1][t] = pat[0][t]; }
  vibe_param_set(P_TEMPO, get_f32(12)); vibe_param_set(P_ROOT, get_f32(16));
  vibe_param_set(P_GATE, get_f32(20)); vibe_param_set(P_SWING, get_f32(24));
  for (int t = 0; t < NTRACK; t++) {
    vibe_param_set(P_DEN1 + t, get_f32(28 + t * 4));
    vibe_param_set(track_param(t, 0), get_f32(40 + t * 4));
    vibe_param_set(track_param(t, 1), get_f32(52 + t * 4));
    vibe_param_set(P_CH1 + t, (float)store_buf[64 + t]);
    vibe_param_set(track_param(t, 2), store_buf[67 + t * 3 + 0] ? 1.0f : 0.0f);
    vibe_param_set(track_param(t, 3), store_buf[67 + t * 3 + 1] ? 1.0f : 0.0f);
    vibe_param_set(track_param(t, 4), store_buf[67 + t * 3 + 2] ? 1.0f : 0.0f);
  }
  vibe_param_set(P_MIX_SELECT, (float)store_buf[76]);
  if (store_buf[4] >= 2 && n >= 79) {                /* v2 fields; a v1 file keeps the defaults */
    vibe_param_set(P_LINK_LEAD, store_buf[77] ? 1.0f : 0.0f);
    vibe_param_set(P_STRUM, store_buf[78] ? 1.0f : 0.0f);
    if (store_buf[4] >= 3 && n >= 80) vibe_param_set(P_PREVIEW, store_buf[79] ? 1.0f : 0.0f);
  }
  return 1;
}

/* ---------- mutations (control flow) ---------- */
static void mutate_track(int t) {
  for (int i = 0; i < 3; i++) queue_toggle(t, (int)((vd_rand() >> 8) % NSTEPS));
  if ((vd_rand() & 3) == 0) {                        /* one time in four: rotate the pattern by one step */
    uint16_t cur = pat[pat_front][t];
    for (int s = 0; s < NSTEPS; s++) queue_edit(t, s, (int)((cur >> ((s + NSTEPS - 1) % NSTEPS)) & 1u));
  }
}

/* ---------- the DAW Editor (SDK 9/15, declarative) ---------- */
static const vibe_card CARDS[] = {
  { "GLOBAL", 7, "tempo, root, gate, swing, Link lead, strum in, preview" },
  { "TRACKS", 8, "channel pair + density per FM-1 - the curve is the selected pattern, draw it" },
  { "MIXER", 12, "level, pan, mute, solo, arm per FM-1" }
};
static int pattern_curve(const char *tab, const char *card, float *pts, int max) {
  (void)tab; (void)card;
  if (max < NSTEPS) return 0;
  int sel = sel_track();
  float den = vibe_param_get(P_DEN1 + sel);
  for (int s = 0; s < NSTEPS; s++)
    pts[s] = ((pat[pat_front][sel] >> s) & 1u) ? 0.35f + 0.6f * den : 0.05f;
  return NSTEPS;
}
static void pattern_curve_draw(const char *tab, const char *card, int point, int count, float value) {
  (void)tab; (void)card; (void)count;
  if (point < 0 || point >= NSTEPS) return;
  queue_edit(sel_track(), point, value > 0.5f ? 1 : 0);
}
static void editor_setup(void) {
  vibe_editor_cards(CARDS, 3);
  vibe_editor_accent(0xFF8A1F);
  vibe_editor_control(P_TEMPO, VIBE_CTL_SLIDER);
  vibe_editor_control(P_GATE, VIBE_CTL_SLIDER);
  vibe_editor_control(P_SWING, VIBE_CTL_SLIDER);
  vibe_editor_control(P_MIX_SELECT, VIBE_CTL_MENU);
  vibe_editor_control(P_LINK_LEAD, VIBE_CTL_TOGGLE);
  vibe_editor_control(P_STRUM, VIBE_CTL_TOGGLE);
  vibe_editor_control(P_PREVIEW, VIBE_CTL_TOGGLE);
  for (int t = 0; t < NTRACK; t++) {
    vibe_editor_control(P_CH1 + t, VIBE_CTL_MENU);
    vibe_editor_control(P_DEN1 + t, VIBE_CTL_SLIDER);
    vibe_editor_control(track_param(t, 0), VIBE_CTL_SLIDER);
    vibe_editor_control(track_param(t, 1), VIBE_CTL_BIPOLAR);
    vibe_editor_control(track_param(t, 2), VIBE_CTL_TOGGLE);
    vibe_editor_control(track_param(t, 3), VIBE_CTL_TOGGLE);
    vibe_editor_control(track_param(t, 4), VIBE_CTL_TOGGLE);
  }
  vibe_editor_curve("TRACKS", pattern_curve);
  vibe_editor_curve_draw("TRACKS", pattern_curve_draw);
  vibe_editor_button("TRACKS", "MUTATE", 1);
  vibe_editor_button("TRACKS", "RESET", 2);
  vibe_editor_button("GLOBAL", "SAVE", 3);
  vibe_param_help(P_GATE, "How long each step's note lasts, as a share of the step.");
  vibe_param_help(P_DEN1, "Share of active steps that sound (deterministic per bar). Arm bypasses it.");
  vibe_param_help(P_MIX1_SOLO, "While any track is soloed, only soloed tracks sound.");
  vibe_param_help(P_MIX1_ARM, "Armed: every active step sounds (density bypassed) with an accent boost.");
  vibe_param_help(P_LINK_LEAD, "On: PLAY / STOP / TEMPO also lead a Link session. Off: they stay local. Asks only ever come from your presses.");
  vibe_param_help(P_STRUM, "On: an onset on IN 1 plays the next note of a minor arpeggio on the selected FM-1.");
  vibe_param_help(P_PREVIEW, "On: the internal preview voices sound every step. Off: silent here, only your FM-1s sound (MIDI out unchanged).");
}
static void ask_play(int playing) {
  if (link_lead() && vibe_transport()->has) vibe_transport_ask_play(playing);  /* Link session (SDK 31), user press only */
  vibe_transport_out(playing);                                       /* MIDI START/STOP to the FM-1s */
  play_req_val = playing; play_req++;
}
static void toggle_mute(int t) {
  vibe_param_set(track_param(t, 2), vibe_param_get(track_param(t, 2)) > 0.5f ? 0.0f : 1.0f);
  store_dirty = 1;
}
static void toggle_mix(int t, int kind) {            /* kind 3 solo, 4 arm */
  int p = track_param(t, kind);
  vibe_param_set(p, vibe_param_get(p) > 0.5f ? 0.0f : 1.0f);
  store_dirty = 1;
}

void vibe_on_init(float sample_rate) {
  sr_g = sample_rate;
  vibe_notes(VIBE_NOTES);
  vibe_params(PARAMS, P_COUNT);
  vibe_param_groups(GROUPS);
  editor_setup();
  vibe_clock_out(1);
  vibe_tempo_set(120);
  vibe_device(&dev);
  for (int t = 0; t < NTRACK; t++) { pat[0][t] = PAT_DEF[t]; pat[1][t] = PAT_DEF[t]; act_note[t] = -1; sent_cc7[t] = -1; sent_cc10[t] = -1; }
  pat_front = 0; pat_ack = 0;
  if (!load_state()) save_state();                   /* first run: persist the defaults */
  root_f = vibe_param_get(P_ROOT);
  vibe_tempo_set(vibe_param_get(P_TEMPO));
  vibe_label(VB_F1, "MUTE A"); vibe_label(VB_F2, "MUTE B"); vibe_label(VB_F3, "MUTE C");
  vibe_label(VB_F4, "MUTATE"); vibe_label(VB_F5, "RESET"); vibe_label(VB_F6, "SAVE");
  vibe_label(VB_K1, "SOUND"); vibe_label(VB_K6, "SEQ");
  vf_clicks(1);
  vibe_request(VIBE_REQ_AUDIO_INPUT);                /* IN 1 for STRUM (in stays NULL while off) */
  vibe_stage(stage_fb, 960, 540, 0x0B0F14, 0);
  vibe_log("TRIPLE LINK 0.3.1");
}

void vibe_on_event(const vibe_event *e) {
  int fid, r = vf_event(e, &fid);
  if (r == VF_PRESS) {
    if (fid == 1) ask_play(cur_playing ? 0 : 1);
    else if (fid >= 200 && fid < 200 + NTRACK) toggle_mute(fid - 200);
    else if (fid >= 300 && fid < 300 + NTRACK) toggle_mix(fid - 300, 3);
    else if (fid >= 310 && fid < 310 + NTRACK) toggle_mix(fid - 310, 4);
    return;
  }
  if (r == VF_CHANGED && fid >= 100 && fid < 112) {
    static const int SND_PARAM[12] = { P_CH1, P_DEN1, P_MIX1_LEVEL, P_MIX1_PAN,
                                       P_CH2, P_DEN2, P_MIX2_LEVEL, P_MIX2_PAN,
                                       P_CH3, P_DEN3, P_MIX3_LEVEL, P_MIX3_PAN };
    vibe_param_set(SND_PARAM[fid - 100], snd_val[fid - 100]);
    store_dirty = 1;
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
    else if (e->id == VB_F4) mutate_track(sel_track());
    else if (e->id == VB_F5) reset_pending = 1;
    else if (e->id == VB_F6) save_state();
  }
  if (e->type == VIBE_EV_PAD && e->down) {
    if (grid8() && e->id < 64) {                     /* 8x8: rows 0-5 patterns, row 6 transport, row 7 select */
      int row = e->id / 8, col = e->id % 8;
      if (row < 6) {
        int t = row / 2, s = (row % 2) * 8 + col;
        vibe_param_set(P_MIX_SELECT, (float)(t + 1));
        queue_toggle(t, s);
      } else if (row == 6) {
        if (col == 0) ask_play(cur_playing ? 0 : 1);
        else if (col >= 1 && col <= 3) mutate_track(col - 1);
        else if (col >= 4 && col <= 6) toggle_mute(col - 4);
        else reset_pending = 1;
      } else {
        if (col >= 0 && col <= 2) vibe_param_set(P_MIX_SELECT, (float)(col + 1));
        else if (col >= 3 && col <= 5) toggle_mix(col - 3, 3);
        else if (col == 6) toggle_mix(sel_track(), 4);
        else save_state();
      }
    } else if (e->id < NSTEPS) queue_toggle(sel_track(), e->id);
    else if (dev.pads > NSTEPS && e->id < 64) mutate_track((e->id - NSTEPS) % NTRACK);  /* bigger grid: mutate */
  }
  if (e->type == VIBE_EV_STAGE && e->id == VIBE_STAGE_DOWN) {   /* stage tap: toggle that step */
    int x = VIBE_STAGE_X(e), y = VIBE_STAGE_Y(e);
    if (x >= 736 && x < 936 && y >= 492 && y < 528) {   /* stage PREVIEW button */
      vibe_param_set(P_PREVIEW, preview_on() ? 0.0f : 1.0f);
      store_dirty = 1;
    } else if (x >= 150 && x < 950) {
      int s = (x - 150) / 50;
      for (int t = 0; t < NTRACK; t++) {
        int ly = 116 + t * 128;
        if (y >= ly && y < ly + 92 && s >= 0 && s < NSTEPS) {
          vibe_param_set(P_MIX_SELECT, (float)(t + 1));
          queue_toggle(t, s);
        }
      }
    }
  }
  if (e->type == VIBE_EV_SAVE) save_state();          /* the host keeps its state now (SDK 21) */
  if (e->type == VIBE_EV_EDITOR) {                    /* Editor card buttons (plugin) */
    if (e->id == 1) mutate_track(sel_track());
    else if (e->id == 2) reset_pending = 1;
    else if (e->id == 3) save_state();
  }
  if (e->type == VIBE_EV_ENCODER) {
    int sel = sel_track();
    if (e->id == VE_1) {
      float nt = vd_clamp(vibe_param_get(P_TEMPO) + e->value, 40, 240);
      vibe_param_set(P_TEMPO, nt); vibe_tempo_set(nt);
      if (link_lead() && vibe_transport()->has) vibe_transport_ask_tempo(nt);  /* user turned TEMPO: lead Link */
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
    store_dirty = 1;
  }
  if (e->type == VIBE_EV_NOTE && e->down) {
    root_f = vd_clamp((float)e->id, 36, 60);
    vibe_param_set(P_ROOT, root_f);
    store_dirty = 1;
    int i = q_head & 15; q_note[i] = e->id; q_vel[i] = e->value; VIBE_RELEASE(); q_head++;
  }
  if (e->type == VIBE_EV_PARAM) {
    if (e->id == P_TEMPO) vibe_tempo_set(vibe_param_get(P_TEMPO));
    if (e->id == P_ROOT) root_f = vibe_param_get(P_ROOT);
    store_dirty = 1;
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
    } /* SOUND M/S/A buttons: clicks land through FOCUS (vf_clicks -> VF_PRESS) */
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
  int mute3[NTRACK], solo3[NTRACK];
  for (int i = 0; i < NTRACK; i++) {
    mute3[i] = vibe_param_get(track_param(i, 2)) > 0.5f;
    solo3[i] = vibe_param_get(track_param(i, 3)) > 0.5f;
  }
  int muted = !track_audible(t, mute3, solo3, solo3[0] || solo3[1] || solo3[2]);
  vg_text(TRKNAME[t], 10, y + 2, font, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
  if (solo3[t]) vg_text("S", 50, y + 4, VG_SMALL, 0xFFD23F, VG_LEFT);
  if (vibe_param_get(track_param(t, 4)) > 0.5f) vg_text("A", 59, y + 4, VG_SMALL, 0x57FF8A, VG_LEFT);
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
    int soloed = vibe_param_get(track_param(t, 3)) > 0.5f;
    int armed = vibe_param_get(track_param(t, 4)) > 0.5f;
    vg_text(TRKNAME[t], 10, y + 2, VG_BOLD, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
    vg_round(10, y + 24, 34, 26, 5, muted ? 0x7A2E2E : COL_PANEL);
    vg_text("MUT", 27, y + 29, VG_SMALL, COL_TXT, VG_CENTER);
    vf_button(200 + t, 10, y + 24, 34, 26);
    vg_round(48, y + 24, 34, 26, 5, soloed ? 0x8A6D1F : COL_PANEL);
    vg_text("SOL", 65, y + 29, VG_SMALL, soloed ? 0xFFD23F : COL_TXT, VG_CENTER);
    vf_button(300 + t, 48, y + 24, 34, 26);
    vg_round(86, y + 24, 34, 26, 5, armed ? 0x1F6D3A : COL_PANEL);
    vg_text("ARM", 103, y + 29, VG_SMALL, armed ? 0x57FF8A : COL_TXT, VG_CENTER);
    vf_button(310 + t, 86, y + 24, 34, 26);
    for (int j = 0; j < 4; j++) {
      int idx = t * 4 + j;
      int x = 132 + j * 86;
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
  if ((pend_n || reset_pending) && pat_ack == pat_front) {           /* apply queued pattern edits */
    int back = 1 - pat_front;
    for (int t = 0; t < NTRACK; t++) pat[back][t] = reset_pending ? PAT_DEF[t] : pat[pat_front][t];
    for (int i = 0; i < pend_n; i++) {
      if (pend_v[i] < 0) pat[back][pend_t[i]] ^= (uint16_t)(1u << pend_s[i]);
      else if (pend_v[i]) pat[back][pend_t[i]] |= (uint16_t)(1u << pend_s[i]);
      else pat[back][pend_t[i]] &= (uint16_t)~(1u << pend_s[i]);
    }
    VIBE_RELEASE(); pat_front = back; pend_n = 0; reset_pending = 0; store_dirty = 1;
  }
  draw_count++;
  if (store_dirty && draw_count % 20 == 0) save_state();              /* autosave, throttled (control flow) */
  vg_clear(COL_BG);
  if (help) { vg_controls("TRIPLE LINK", HELP, (int)(sizeof HELP / sizeof HELP[0] / 2)); return; }
  draw_header();
  draw_tabs();
  if (page == 0) draw_seq_page(); else draw_sound_page();
  int sel = sel_track();
  if (grid8()) {                                     /* 8x8 LEDs mirror the whole instrument */
    int mute3[NTRACK], solo3[NTRACK];
    for (int i = 0; i < NTRACK; i++) {
      mute3[i] = vibe_param_get(track_param(i, 2)) > 0.5f;
      solo3[i] = vibe_param_get(track_param(i, 3)) > 0.5f;
    }
    int solo_any = solo3[0] || solo3[1] || solo3[2];
    for (int t = 0; t < NTRACK; t++) {
      int muted = !track_audible(t, mute3, solo3, solo_any);
      for (int s = 0; s < NSTEPS; s++) {
        int pad = (t * 2 + s / 8) * 8 + (s % 8);
        int on = (pat[pat_front][t] >> s) & 1u;
        int head = cur_playing && s == cur_step;
        uint32_t c = on ? (muted ? vg_mix(TRKCOL[t], COL_BG, 0.65f) : TRKCOL[t]) : 0x1C242E;
        vibe_led_pad(pad, head ? 0xFFFFFF : c, head ? 1.0f : (on ? 0.85f : 0.2f));
      }
    }
    vibe_led_pad(48, 0x57FF8A, cur_playing ? 1.0f : 0.3f);          /* play/stop */
    for (int t = 0; t < NTRACK; t++) {
      vibe_led_pad(49 + t, 0xB48CFF, 0.6f);                          /* mutate */
      vibe_led_pad(52 + t, TRKCOL[t], mute3[t] ? 0.15f : 0.9f);      /* mute */
      vibe_led_pad(56 + t, TRKCOL[t], t == sel ? 1.0f : 0.3f);       /* select */
      vibe_led_pad(59 + t, 0xFFD23F, solo3[t] ? 1.0f : 0.25f);       /* solo */
    }
    vibe_led_pad(55, 0xFF5757, 0.5f);                                /* reset */
    vibe_led_pad(62, 0x57FF8A, vibe_param_get(track_param(sel, 4)) > 0.5f ? 1.0f : 0.3f);  /* arm selected */
    vibe_led_pad(63, 0x57FF8A, store_dirty ? 1.0f : 0.4f);           /* save */
  } else {
    for (int i = 0; i < NSTEPS; i++) {
      int on = (pat[pat_front][sel] >> i) & 1u;
      vibe_led_pad(i, on ? TRKCOL[sel] : 0x1C242E, (cur_playing && i == cur_step) ? 1.0f : (on ? 0.85f : 0.25f));
    }
  }
  for (int t = 0; t < NTRACK; t++)
    vibe_led_button(VB_F1 + t, TRKCOL[t], vibe_param_get(track_param(t, 2)) > 0.5f ? 0.15f : 0.9f);
  vibe_led_button(VB_F4, 0xB48CFF, 0.7f);
  vibe_led_button(VB_F5, 0xFF5757, 0.5f);
  vibe_led_button(VB_F6, 0x57FF8A, store_dirty ? 1.0f : 0.4f);
  vibe_led_button(VB_PLAY, 0x57FF8A, cur_playing ? 1.0f : 0.15f);
  vibe_led_button(VB_STOP, 0xFF5757, cur_playing ? 0.15f : 0.8f);
}

void vibe_on_stage(uint16_t *fb, int w, int h) {
  (void)fb; (void)h;
  char buf[40], num[12];
  vg_clear(COL_BG);
  vg_text("TRIPLE LINK", 24, 14, VG_BIG | VG_X2, COL_ACC, VG_LEFT);
  buf[0] = 0; buf_cat(buf, vg_itoa((int)(cur_bpm + 0.5f), num)); buf_cat(buf, " BPM");
  buf_cat(buf, cur_playing ? "  PLAY" : "  STOP");
  buf_cat(buf, "  "); buf_cat(buf, vg_itoa(cur_bar + 1, num));
  buf_cat(buf, "."); buf_cat(buf, vg_itoa((cur_step < 0 ? 0 : cur_step / 4) + 1, num));
  vg_text(buf, w - 24, 14, VG_BIG | VG_X2, COL_TXT, VG_RIGHT);
  buf[0] = 0;
  buf_cat(buf, cur_host ? "LINK SESSION" : "OWN CLOCK");
  buf_cat(buf, link_lead() ? " - LEAD" : " - FOLLOW");
  if (vibe_param_get(P_STRUM) > 0.5f) buf_cat(buf, " - STRUM IN");
  if (!preview_on()) buf_cat(buf, " - PREVIEW OFF");
  if (grid8()) buf_cat(buf, " - PADS 8X8");
  vg_text(buf, 24, 62, VG_MED | VG_X2, COL_DIM, VG_LEFT);
  vg_round(736, 492, 200, 36, 6, preview_on() ? 0x2B3644 : COL_CELL);
  vg_frame(736, 492, 200, 36, 2, preview_on() ? COL_ACC : COL_DIM);
  vg_text(preview_on() ? "PREVIEW ON" : "PREVIEW OFF", 836, 500, VG_SMALL | VG_X2, preview_on() ? COL_TXT : COL_DIM, VG_CENTER);
  int mute3[NTRACK], solo3[NTRACK];
  for (int i = 0; i < NTRACK; i++) {
    mute3[i] = vibe_param_get(track_param(i, 2)) > 0.5f;
    solo3[i] = vibe_param_get(track_param(i, 3)) > 0.5f;
  }
  int sel = sel_track();
  for (int t = 0; t < NTRACK; t++) {
    int y = 116 + t * 128;
    int muted = !track_audible(t, mute3, solo3, solo3[0] || solo3[1] || solo3[2]);
    vg_text(TRKNAME[t], 16, y + 8, VG_MED | VG_X2, muted ? COL_DIM : TRKCOL[t], VG_LEFT);
    int pair = (int)(vibe_param_get(P_CH1 + t) + 0.5f); if (pair < 0) pair = 0; if (pair > 2) pair = 2;
    buf[0] = 0; buf_cat(buf, "CH "); buf_cat(buf, CH_CHOICES[pair]);
    vg_text(buf, 16, y + 40, VG_SMALL | VG_X2, COL_DIM, VG_LEFT);
    buf[0] = 0;
    if (mute3[t]) buf_cat(buf, "M ");
    if (solo3[t]) buf_cat(buf, "S ");
    if (vibe_param_get(track_param(t, 4)) > 0.5f) buf_cat(buf, "A");
    if (buf[0]) vg_text(buf, 16, y + 64, VG_SMALL | VG_X2, 0xFFD23F, VG_LEFT);
    for (int s = 0; s < NSTEPS; s++) {
      int x = 150 + s * 50;
      int on = (pat[pat_front][t] >> s) & 1u;
      uint32_t c = on ? (muted ? vg_mix(TRKCOL[t], COL_BG, 0.65f) : TRKCOL[t]) : (s % 4 == 0 ? 0x2B3644 : COL_CELL);
      vg_round(x, y, 46, 92, 6, c);
      if (cur_playing && s == cur_step) vg_frame(x - 2, y - 2, 50, 96, 3, 0xFFFFFF);
      if (t == 0 && s % 4 == 0) vg_text(vg_itoa(s / 4 + 1, num), x + 23, y - 32, VG_SMALL | VG_X2, COL_DIM, VG_CENTER);
    }
    if (t == sel) vg_frame(146, y - 4, 808, 100, 2, COL_TXT);
  }
  vg_text("Tap a lane to toggle a step - pads and display do everything", 24, 508, VG_SMALL | VG_X2, COL_DIM, VG_LEFT);
}
