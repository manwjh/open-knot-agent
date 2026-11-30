#include "vad.h"

#include "knot/config.h"

#include <string.h>

/* 10*log10(1 + k/8) in tenths of a decibel: the three bits under the leading
 * one. The values are the true logarithm rounded to a tenth; the worst error is
 * under 0.1 dB, which is already finer than a threshold set in whole decibels. */
static const uint8_t FRAC_TENTHS[8] = { 0, 5, 10, 14, 18, 21, 24, 27 };

/* 10^(dB/20) in Q8, for 0..24 dB of gain: 256 is unity. The AGC's gain is
 * whole decibels, so a table lookup is the whole conversion and the core links
 * no libm. */
static const uint16_t LIN_Q8[25] = {
    256, 287, 322, 362, 406,
    455, 511, 573, 643, 722,
    810, 908, 1019, 1144, 1283,
    1440, 1615, 1812, 2033, 2282,
    2560, 2872, 3223, 3616, 4057
};

/* Mean square to dBFS. Full scale is a square wave at full amplitude, so its
 * mean square, 32768 squared, reads 0 dB; a full-scale sine therefore reads
 * -3. Arithmetic only, because the core links no libm. */
static int db_of(uint64_t ms)
{
    if (ms == 0)
        return -96;

    int bit = 63 - __builtin_clzll(ms);
    int frac = bit >= 3 ? (int)((ms >> (bit - 3)) & 7u) : 0;
    int tenths = bit * 301 / 10 + FRAC_TENTHS[frac] - 903;

    return tenths >= 0 ? (tenths + 5) / 10 : (tenths - 5) / 10;
}

/* One-pole high pass, about 40 Hz at 16 kHz. A PDM microphone's offset is a
 * constant the energy would otherwise count as signal on every frame. */
static int16_t dc_block(knot_vad_t *v, int16_t in)
{
    int32_t x = in;
    int32_t y = x - v->dc_x1 + ((v->dc_y1 * 2016) >> 11);

    v->dc_x1 = x;
    v->dc_y1 = y;

    if (y > 32767)
        y = 32767;
    else if (y < -32768)
        y = -32768;

    return (int16_t)y;
}

/* The automatic gain, the second half of the condition stage. It is gated by
 * the previous frame's `speech`, and reads the previous frame's level and floor
 * too, so within one frame the gain and the judgement never chase each other:
 * while speech is held the gain climbs toward "floor + boost", while quiet it
 * eases back to unity so the floor keeps measuring raw room noise. A fixed Q8
 * table turns the whole-dB gain into a linear multiplier. */
static void agc_frame(knot_vad_t *v, int16_t *pcm, size_t frames)
{
    if (!v->agc_on)
        return;

    if (v->speech) {
        int target = v->floor_db + v->agc_boost_db - v->level_db;

        if (target < 0)
            target = 0;
        else if (target > v->agc_max_db)
            target = v->agc_max_db;

        if (v->agc_gain_db < target) {
            v->agc_gain_db += v->agc_attack_db;
            if (v->agc_gain_db > target)
                v->agc_gain_db = (int8_t)target;
        } else if (v->agc_gain_db > target) {
            v->agc_gain_db -= v->agc_release_db;
            if (v->agc_gain_db < target)
                v->agc_gain_db = (int8_t)target;
        }
    } else {
        if (v->agc_gain_db > 0) {
            v->agc_gain_db -= v->agc_release_db;
            if (v->agc_gain_db < 0)
                v->agc_gain_db = 0;
        }
    }

    int32_t gain = LIN_Q8[v->agc_gain_db];

    for (size_t i = 0; i < frames; i++) {
        int32_t s = (int32_t)pcm[i] * gain >> 8;

        if (s > 32767)
            s = 32767;
        else if (s < -32768)
            s = -32768;
        pcm[i] = (int16_t)s;
    }
}

/* The room moves both ways, and not at the same speed: a door closing ends, so
 * the floor follows a quiet room down in fractions of a second, while it climbs
 * slowly enough that a long sentence cannot teach it the speaker's own level.
 * It is only tracked while nobody is speaking - and a frame already over the
 * attack threshold counts as speech even before the hysteresis has confirmed
 * it, or the attack window itself raises the floor it is about to be judged
 * against. */
static void track_floor(knot_vad_t *v, int db)
{
    int32_t step;

    if (v->speech || db >= v->thr1_db)
        return;

    if (db < v->floor_db) {
        step = (v->floor_db - db) / 4;
        if (step < 1)
            step = 1;
        if (step > 8)
            step = 8;
        v->floor_db = (int16_t)(v->floor_db - step);
    } else if (db > v->floor_db) {
        step = (db - v->floor_db) / 64;
        if (step < 1)
            step = 1;
        v->floor_db = (int16_t)(v->floor_db + step);
    }

    /* Only the quiet end needs the clamp: the step upward is a fraction of the
     * gap to the frame, so it approaches the loudest a frame can be without
     * passing it. */
    if (v->floor_db < -96)
        v->floor_db = -96;
}

void knot_vad_init(knot_vad_t *v, int thr0_db, int thr1_db, uint32_t t0_ms,
                   uint32_t t1_ms)
{
    memset(v, 0, sizeof *v);

    v->floor_db = -96;
    v->level_db = -96;

    v->agc_boost_db = KNOT_VAD_AGC_BOOST_DB;
    v->agc_max_db = KNOT_VAD_AGC_MAX_DB;
    v->agc_attack_db = KNOT_VAD_AGC_ATTACK_DB;
    v->agc_release_db = KNOT_VAD_AGC_RELEASE_DB;

    knot_vad_tune(v, thr0_db, thr1_db, t0_ms, t1_ms);
}

void knot_vad_tune(knot_vad_t *v, int thr0_db, int thr1_db, uint32_t t0_ms,
                   uint32_t t1_ms)
{
    if (thr0_db < -96)
        thr0_db = -96;
    if (thr0_db > 0)
        thr0_db = 0;
    if (thr1_db < -96)
        thr1_db = -96;
    if (thr1_db > 0)
        thr1_db = 0;

    v->thr0_db = (int8_t)thr0_db;
    v->thr1_db = (int8_t)thr1_db;

    uint32_t t0 = (t0_ms + KNOT_AUDIO_FRAME_MS - 1u) / KNOT_AUDIO_FRAME_MS;
    uint32_t t1 = (t1_ms + KNOT_AUDIO_FRAME_MS - 1u) / KNOT_AUDIO_FRAME_MS;

    v->t0 = (uint16_t)(t0 ? t0 : 1u);
    v->t1 = (uint16_t)(t1 ? t1 : 1u);
}

void knot_vad_place(int floor, int *thr0, int *thr1)
{
    if (floor < KNOT_VAD_CAL_FLOOR_MIN_DB)
        floor = KNOT_VAD_CAL_FLOOR_MIN_DB;
    else if (floor > KNOT_VAD_CAL_FLOOR_MAX_DB)
        floor = KNOT_VAD_CAL_FLOOR_MAX_DB;

    *thr0 = floor + KNOT_VAD_CAL_RELEASE_DB;
    *thr1 = floor + KNOT_VAD_CAL_ATTACK_DB;

    if (*thr1 > 0)
        *thr1 = 0;
    if (*thr0 >= *thr1)
        *thr0 = *thr1 - 1;
}

bool knot_vad_frame(knot_vad_t *v, int16_t *pcm, size_t frames)
{
    uint64_t energy = 0;

    for (size_t i = 0; i < frames; i++)
        pcm[i] = dc_block(v, pcm[i]);

    /* Condition, then measure: the AGC shapes the level, and the judgement
     * reads what the consumer will actually keep. */
    agc_frame(v, pcm, frames);

    for (size_t i = 0; i < frames; i++) {
        int32_t s = pcm[i];

        energy += (uint64_t)((int64_t)s * s);
    }

    int db = db_of(frames ? energy / frames : 0);

    v->level_db = (int16_t)db;
    track_floor(v, db);

    /* The stopwatch an app reads: every frame at or over the attack threshold
     * is a person sounding, and the count resets on it. It runs regardless of
     * the hysteresis, so the flag's release window does not hide the fact that
     * the voice is already gone. It saturates rather than wraps: an app asks
     * for small values, and a wrapped count would answer a wrong one. */
    if (db >= v->thr1_db)
        v->quiet = 0;
    else if (v->quiet < 0xFFFF)
        v->quiet++;

    if (!v->speech) {
        if (db >= v->thr1_db) {
            if (++v->over >= v->t1) {
                v->speech = true;
                v->over = 0;
                v->under = 0;
            }
        } else {
            v->over = 0;
        }
    } else {
        if (db < v->thr0_db) {
            if (++v->under >= v->t0) {
                v->speech = false;
                v->over = 0;
                v->under = 0;
            }
        } else {
            v->under = 0;
        }
    }

    return v->speech;
}
