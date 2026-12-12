// MUS player with a small 2-operator FM synth that uses the instruments
// from the WAD's GENMIDI lump (the same ones the DOS version used on OPL).
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MA_NO_RESOURCE_MANAGER
#include "miniaudio.h"

#include "i_sound.h"
#include "w_wad.h"
#include "z_zone.h"

#define RATE 44100
#define VOICES 24
#define TABLE 1024
#define TICK_SAMPLES (RATE / 140)

typedef struct {
    float phase, step, level, env_db;
    float attack, decay, sustain_db, release;
    int wave, holds, stage; // 0 attack, 1 decay, 2 sustain, 3 release
    float env;
} op_t;

typedef struct {
    int active, channel, note, additive, age, velocity;
    float feedback, last1, last2, base_note;
    op_t mod, car;
} voice_t;

typedef struct {
    int program, volume, pan, velocity;
    float bend;
} midichan_t;

typedef struct {
    const unsigned char *start, *end;
} song_t;

static ma_device device;
static ma_mutex lock;
static int ready = 0;
static volatile int suspended = 0;
static const unsigned char *instruments;
static float sine[TABLE], gain_table[1024];
static voice_t voices[VOICES];
static midichan_t chans[16];
static const song_t *song;
static const unsigned char *pos;
static int looping, paused, wait_samples, note_counter;
static float volume = 0.5f;

static float db_gain(float db)
{
    int i = (int) (db * 8.0f);
    if (i < 0) i = 0;
    return i >= 1023 ? 0.0f : gain_table[i];
}

static float wave_at(int wave, float phase)
{
    int i = (int) ((phase - floorf(phase)) * TABLE) & (TABLE - 1);

    switch (wave)
    {
        case 1: return i < TABLE / 2 ? sine[i] : 0.0f;
        case 2: return fabsf(sine[i]);
        case 3: return (i & (TABLE / 4)) ? 0.0f : fabsf(sine[i]);
        default: return sine[i];
    }
}

static float rate_step(int rate, float seconds_at_one)
{
    if (rate == 0) return 0.0f;
    return 1.0f / (seconds_at_one / (float) (1 << (rate - 1)) * RATE + 1.0f);
}

static void setup_op(op_t *op, const unsigned char *d)
{
    static const float mult[16] = { .5f,1,2,3,4,5,6,7,8,9,10,10,12,12,15,15 };

    memset(op, 0, sizeof(*op));
    op->step = mult[d[0] & 15];
    op->holds = d[0] & 0x20;
    op->attack = rate_step(d[1] >> 4, 2.8f);
    op->decay = rate_step(d[1] & 15, 39.0f) * 96.0f;
    op->sustain_db = (d[2] >> 4) == 15 ? 93.0f : (d[2] >> 4) * 3.0f;
    op->release = rate_step(d[2] & 15, 39.0f) * 96.0f;
    op->wave = d[3] & 3;
    op->level = (d[5] & 0x3f) * 0.75f;
}

// returns the current linear amplitude of the operator envelope
static float envelope(op_t *op)
{
    switch (op->stage)
    {
        case 0:
            op->env += op->attack;
            if (op->env >= 1.0f) { op->env = 1.0f; op->stage = 1; op->env_db = 0; }
            return op->env;
        case 1:
            op->env_db += op->decay;
            if (op->env_db >= op->sustain_db) { op->env_db = op->sustain_db; op->stage = 2; }
            break;
        case 2:
            if (!op->holds) op->env_db += op->release;
            break;
        default:
            op->env_db += op->release > 0 ? op->release : 0.01f;
            break;
    }
    return db_gain(op->env_db);
}

static void release_op(op_t *op)
{
    if (op->stage == 0)
        op->env_db = op->env > 0.001f ? -20.0f * log10f(op->env) : 60.0f;
    op->stage = 3;
}

static void note_off(int channel, int note)
{
    for (int i = 0; i < VOICES; ++i)
    {
        voice_t *v = &voices[i];
        if (v->active && v->channel == channel && (note < 0 || v->note == note))
        {
            release_op(&v->mod);
            release_op(&v->car);
        }
    }
}

static void note_on(int channel, int note, int velocity)
{
    int program = chans[channel].program, pick = 0;

    if (channel == 15)
    {
        if (note < 35 || note > 81) return;
        program = 128 + note - 35;
    }

    const unsigned char *ins = instruments + 8 + program * 36;
    const unsigned char *data = ins + 4;

    for (int i = 0; i < VOICES; ++i)
    {
        if (!voices[i].active) { pick = i; break; }
        if (voices[i].age < voices[pick].age) pick = i;
    }

    voice_t *v = &voices[pick];
    float played = (ins[0] & 1) || channel == 15 ? ins[3] : note;
    short offset = (short) (data[14] | (data[15] << 8));

    if (!(ins[0] & 1)) played += offset;

    setup_op(&v->mod, data);
    setup_op(&v->car, data + 7);
    v->additive = data[6] & 1;
    v->feedback = (data[6] >> 1) & 7 ? powf(2.0f, ((data[6] >> 1) & 7) - 6) : 0.0f;
    v->last1 = v->last2 = 0;
    v->base_note = played;
    v->active = 1;
    v->channel = channel;
    v->note = note;
    v->velocity = velocity;
    v->age = ++note_counter;
}

// process events until the next delay
static void run_events(void)
{
    int looped = 0;

    while (wait_samples <= 0 && song)
    {
        if (pos >= song->end || ((*pos >> 4) & 7) == 6)
        {
            if (!looping || looped) { song = NULL; for (int c = 0; c < 16; ++c) note_off(c, -1); return; }
            looped = 1;
            pos = song->start;
            continue;
        }

        int event = *pos++;
        int type = (event >> 4) & 7, ch = event & 15;
        int a = 0, b = 0;

        if (type != 5 && pos < song->end) a = *pos++;

        switch (type)
        {
            case 0:
                note_off(ch, a & 127);
                break;
            case 1:
                if ((a & 128) && pos < song->end) chans[ch].velocity = *pos++ & 127;
                note_on(ch, a & 127, chans[ch].velocity);
                break;
            case 2:
                chans[ch].bend = (a - 128) / 64.0f; // +-2 semitones
                break;
            case 3:
                if (a == 10 || a == 11) note_off(ch, -1);
                break;
            case 4:
                if (pos < song->end) b = *pos++ & 127;
                if (a == 0) chans[ch].program = b;
                if (a == 3) chans[ch].volume = b;
                if (a == 4) chans[ch].pan = b;
                break;
        }

        if (event & 128)
        {
            int ticks = 0, c;
            do {
                c = pos < song->end ? *pos++ : 0;
                ticks = ticks * 128 + (c & 127);
            } while (c & 128);
            wait_samples += ticks * TICK_SAMPLES;
        }
    }
}

static void render(float *out, int frames)
{
    for (int f = 0; f < frames; ++f)
    {
        float left = 0, right = 0;

        if (wait_samples <= 0) run_events();
        --wait_samples;

        for (int i = 0; i < VOICES; ++i)
        {
            voice_t *v = &voices[i];
            if (!v->active) continue;

            midichan_t *c = &chans[v->channel];

            float hz = 440.0f * powf(2.0f, (v->base_note + c->bend - 69) / 12.0f);
            float inc = hz / RATE;

            float me = envelope(&v->mod) * db_gain(v->mod.level);
            float m = wave_at(v->mod.wave, v->mod.phase + v->feedback * (v->last1 + v->last2) * 0.5f) * me;
            v->last2 = v->last1;
            v->last1 = m;

            float ce = envelope(&v->car);
            float s = wave_at(v->car.wave, v->car.phase + (v->additive ? 0.0f : m * 2.0f));
            s *= ce * db_gain(v->car.level);
            if (v->additive) s += m;

            v->mod.phase += inc * v->mod.step;
            v->car.phase += inc * v->car.step;
            v->mod.phase -= (int) v->mod.phase;
            v->car.phase -= (int) v->car.phase;

            float amp = (v->velocity / 127.0f) * (c->volume / 127.0f);
            float pan = c->pan / 127.0f;
            left += s * amp * (1.0f - pan);
            right += s * amp * pan;

            if (v->car.stage > 0 && v->car.env_db >= 90.0f) v->active = 0;
        }

        left *= volume * 0.45f;
        right *= volume * 0.45f;
        out[f * 2] = left > 1 ? 1 : left < -1 ? -1 : left;
        out[f * 2 + 1] = right > 1 ? 1 : right < -1 ? -1 : right;
    }
}

static void callback(ma_device *d, void *out, const void *in, ma_uint32 frames)
{
    (void) d;
    (void) in;

    if (suspended) return; // miniaudio already zeroed the buffer

    ma_mutex_lock(&lock);
    if (!paused) render(out, (int) frames);
    ma_mutex_unlock(&lock);
}

static void reset_synth(void)
{
    memset(voices, 0, sizeof(voices));
    for (int i = 0; i < 16; ++i)
    {
        chans[i].program = 0;
        chans[i].volume = 100;
        chans[i].pan = 64;
        chans[i].velocity = 100;
        chans[i].bend = 0;
    }
    wait_samples = 0;
}

void I_MA_MusicSuspend(int value)
{
    suspended = value;
}

static boolean Music_Init(void)
{
    int lump = W_CheckNumForName("genmidi");
    if (lump < 0) return False;

    instruments = W_CacheLumpNum(lump, PU_STATIC);
    if (W_LumpLength(lump) < 8 + 175 * 36 || memcmp(instruments, "#OPL_II#", 8)) return False;

    for (int i = 0; i < TABLE; ++i) sine[i] = sinf(i * 6.2831853f / TABLE);
    for (int i = 0; i < 1024; ++i) gain_table[i] = powf(10.0f, -(i / 8.0f) / 20.0f);
    reset_synth();

    if (ma_mutex_init(&lock) != MA_SUCCESS) return False;

    ma_device_config config = ma_device_config_init(ma_device_type_playback);
    config.playback.format = ma_format_f32;
    config.playback.channels = 2;
    config.sampleRate = RATE;
    config.dataCallback = callback;

    if (ma_device_init(NULL, &config, &device) != MA_SUCCESS) return False;
    if (ma_device_start(&device) != MA_SUCCESS)
    {
        ma_device_uninit(&device);
        return False;
    }

    ready = 1;
    return True;
}

static void Music_Shutdown(void)
{
    if (!ready) return;
    ma_device_uninit(&device);
    ma_mutex_uninit(&lock);
    ready = 0;
}

static void Music_SetVolume(int value)
{
    volume = value / 127.0f;
}

static void Music_Pause(void) { paused = 1; }
static void Music_Resume(void) { paused = 0; }

static void *Music_Register(void *data, int len)
{
    const unsigned char *d = data;
    if (len < 16 || memcmp(d, "MUS\x1a", 4)) return NULL;

    int length = d[4] | (d[5] << 8), start = d[6] | (d[7] << 8);
    if (start >= len) return NULL;

    song_t *s = malloc(sizeof(song_t));
    if (s == NULL) return NULL;
    s->start = d + start;
    s->end = d + (start + length < len ? start + length : len);
    return s;
}

static void Music_Stop(void)
{
    ma_mutex_lock(&lock);
    song = NULL;
    reset_synth();
    ma_mutex_unlock(&lock);
}

static void Music_Play(void *handle, boolean loop)
{
    if (handle == NULL) return;

    ma_mutex_lock(&lock);
    reset_synth();
    song = handle;
    pos = song->start;
    looping = loop;
    paused = 0;
    ma_mutex_unlock(&lock);
}

static void Music_UnRegister(void *handle)
{
    if (handle == NULL) return;
    if (song == handle) Music_Stop();
    free(handle);
}

static snddevice_t music_devices[] = {
    SNDDEVICE_PAS, SNDDEVICE_GUS, SNDDEVICE_WAVEBLASTER, SNDDEVICE_SOUNDCANVAS,
    SNDDEVICE_GENMIDI, SNDDEVICE_AWE32, SNDDEVICE_SB, SNDDEVICE_ADLIB
};

music_module_t music_ma_module = {
    music_devices,
    sizeof(music_devices) / sizeof(*music_devices),
    Music_Init,
    Music_Shutdown,
    Music_SetVolume,
    Music_Pause,
    Music_Resume,
    Music_Register,
    Music_UnRegister,
    Music_Play,
    Music_Stop,
    NULL
};
