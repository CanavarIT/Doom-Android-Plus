//
// Copyright(C) 1993-1996 Id Software, Inc.
// Copyright(C) 2005-2014 Simon Howard
// Copyright(C) 2008 David Flater
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
//
// DESCRIPTION:
//  System interface for sound.
//

#include <stdio.h>
#include <stdlib.h>

#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_RESOURCE_MANAGER
#include "miniaudio.h"

#include "i_sound.h"
#include "i_system.h"
#include "i_swap.h"
#include "m_misc.h"
#include "w_wad.h"
#include "z_zone.h"

#include "doomtype.h"

#define NUM_CHANNELS 16

typedef struct {
    byte *data;
    ma_uint64 frames;
    int sample_rate;
} cached_sound_t;

// Every channel owns its own player, so the same effect can overlap with itself
typedef struct {
    ma_audio_buffer buffer;
    ma_sound sound;
    boolean used;
} channel_t;

static boolean sound_initialized = False;
static channel_t channels[NUM_CHANNELS];
static boolean use_sfx_prefix = True;
static ma_engine engine;

static void ReleaseChannel(int channel)
{
    if (!channels[channel].used)
        return;

    ma_sound_uninit(&channels[channel].sound);
    ma_audio_buffer_uninit(&channels[channel].buffer);
    channels[channel].used = False;
}

static void GetSfxLumpName(sfxinfo_t *sfx, char *buf, size_t buf_len)
{
    // Linked sfx lumps? Get the lump number for the sound linked to.
    if (sfx->link != NULL)
        sfx = sfx->link;

    // Doom adds a DS* prefix to sound lumps; Heretic and Hexen don't do this.
    if (use_sfx_prefix)
        M_snprintf(buf, buf_len, "ds%s", sfx->name);
    else
        M_StringCopy(buf, sfx->name, buf_len);
}

static void I_MA_PrecacheSounds(sfxinfo_t *sounds, int num_sounds)
{
    for (int i = 0; i < num_sounds; ++i)
    {
        sfxinfo_t *sfxinfo = &sounds[i];

        // need to load the sound
        char name[9];
        GetSfxLumpName(sfxinfo, name, sizeof(name));
        sfxinfo->lumpnum = W_CheckNumForName(name);
        //printf("sfx->name = %s", sfxinfo->name);
        //printf("sfx->lumpnum = %d", sfxinfo->lumpnum);
        int lumpnum = sfxinfo->lumpnum;
        if (lumpnum == -1)
            continue;

        byte *data = W_CacheLumpNum(lumpnum, PU_STATIC);
        unsigned int lumplen = W_LumpLength(lumpnum);

        // Check the header, and ensure this is a valid sound
        if (lumplen < 8 || data[0] != 0x03 || data[1] != 0x00)
            continue;

        // 16 bit sample rate field, 32 bit length field
        int samplerate = (data[3] << 8) | data[2];
        unsigned int length = (data[7] << 24) | (data[6] << 16) | (data[5] << 8) | data[4];

        // If the header specifies that the length of the sound is greater than
        // the length of the lump itself, this is an invalid sound lump

        // We also discard sound lumps that are less than 49 samples long,
        // as this is how DMX behaves - although the actual cut-off length
        // seems to vary slightly depending on the sample rate.  This needs
        // further investigation to better understand the correct behavior.
        if (length > lumplen - 8 || length <= 48)
            continue;

        // 8 byte header, then 16 padding bytes at each end of the samples.
        // One byte is one sample (8-bit mono), so frames == bytes.
        cached_sound_t *snd = malloc(sizeof(cached_sound_t));
        if (snd == NULL)
            continue;

        snd->data = data + 8 + 16;
        snd->frames = length - 32;
        snd->sample_rate = samplerate;
        sfxinfo->driver_data = snd;

        // don't need the original lump any more
        //W_ReleaseLumpNum(lumpnum);
    }
}

static void I_MA_UpdateSoundParams(int handle, int vol, int sep)
{
    if (!sound_initialized || handle < 0 || handle >= NUM_CHANNELS || !channels[handle].used)
        return;

    float pan = (float)(sep - 127) / 127.0f;

    ma_sound_set_volume(&channels[handle].sound, (float)vol / 64.0f);
    ma_sound_set_pan(&channels[handle].sound, pan);
}

// Retrieve the raw data lump index for a given SFX name.
static int I_MA_GetSfxLumpNum(sfxinfo_t *sfx)
{
    char name[9];
    GetSfxLumpName(sfx, name, sizeof(name));

    return W_GetNumForName(name);
}

// Starting a sound means adding it
//  to the current list of active sounds
//  in the internal channels.
// As the SFX info struct contains
//  e.g. a pointer to the raw data,
//  it is ignored.
// As our sound handling does not handle
//  priority, it is ignored.
// Pitching (that is, increased speed of playback)
//  is set, but currently not used by mixing.
static int I_MA_StartSound(sfxinfo_t *sfxinfo, int channel, int vol, int sep)
{
    if (!sound_initialized || channel < 0 || channel >= NUM_CHANNELS)
        return -1;

    ReleaseChannel(channel);

    cached_sound_t *snd = sfxinfo->driver_data;
    if (snd == NULL)
        return -1;

    channel_t *c = &channels[channel];
    ma_audio_buffer_config config = ma_audio_buffer_config_init(
            ma_format_u8, 1, snd->frames, snd->data, NULL);
    config.sampleRate = snd->sample_rate;

    if (ma_audio_buffer_init(&config, &c->buffer) != MA_SUCCESS)
        return -1;

    if (ma_sound_init_from_data_source(&engine, &c->buffer,
            MA_SOUND_FLAG_NO_SPATIALIZATION, NULL, &c->sound) != MA_SUCCESS)
    {
        ma_audio_buffer_uninit(&c->buffer);
        return -1;
    }

    c->used = True;
    I_MA_UpdateSoundParams(channel, vol, sep);
    ma_sound_start(&c->sound);

    return channel;
}

static void I_MA_StopSound(int handle)
{
    if (!sound_initialized || handle < 0 || handle >= NUM_CHANNELS)
        return;

    ReleaseChannel(handle);
}

static boolean I_MA_SoundIsPlaying(int handle)
{
    if (!sound_initialized || handle < 0 || handle >= NUM_CHANNELS || !channels[handle].used)
        return False;

    return !ma_sound_at_end(&channels[handle].sound);
}

// Periodically called to update the sound system
static void I_MA_UpdateSound(void)
{
    for (int i = 0; i < NUM_CHANNELS; ++i)
    {
        if (channels[i].used && !I_MA_SoundIsPlaying(i))
            ReleaseChannel(i);
    }
}

static void I_MA_ShutdownSound(void)
{
    if (!sound_initialized)
        return;

    for (int i = 0; i < NUM_CHANNELS; ++i)
        ReleaseChannel(i);

    ma_engine_uninit(&engine);

    sound_initialized = False;
}

static boolean I_MA_InitSound(boolean _use_sfx_prefix)
{
    use_sfx_prefix = _use_sfx_prefix;

    // No sounds yet
    for (int i = 0; i < NUM_CHANNELS; ++i)
        channels[i].used = False;

    if (ma_engine_init(NULL, &engine) != MA_SUCCESS) {
        printf("Failed init audio engine.\n");
        return False;
    }

    sound_initialized = True;

    return True;
}

static snddevice_t sound_ma_devices[] = {
        SNDDEVICE_SB,
        SNDDEVICE_PAS,
        SNDDEVICE_GUS,
        SNDDEVICE_WAVEBLASTER,
        SNDDEVICE_SOUNDCANVAS,
        SNDDEVICE_AWE32
};

sound_module_t sound_ma_module = {
        sound_ma_devices,
        ARRLEN(sound_ma_devices),
        I_MA_InitSound,
        I_MA_ShutdownSound,
        I_MA_GetSfxLumpNum,
        I_MA_UpdateSound,
        I_MA_UpdateSoundParams,
        I_MA_StartSound,
        I_MA_StopSound,
        I_MA_SoundIsPlaying,
        I_MA_PrecacheSounds
};
