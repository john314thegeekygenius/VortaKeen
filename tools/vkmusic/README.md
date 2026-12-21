# vkmusic - music for VortaKeen

`imf2gba` turns the AdLib (IMF) songs in `music/imfs` into looping 8-bit PCM that the GBA
streams from ROM, and generates the files the game build needs:

| Generated file          | What it is                                                        |
|-------------------------|-------------------------------------------------------------------|
| `music/pcm/*.pcm`       | Raw signed 8-bit mono PCM, one file per song                      |
| `music/VK_MUSIC.h`      | `VKM_*` song ids, sample timing constants, the track table        |
| `music/VK_MusicData.s`  | `.incbin`s the PCM into the ROM (assembled together with `crt0.s`)|

These are all checked in, so a normal `make` needs nothing but the ARM toolchain.
Only run `make music` if you change the songs or the quality settings (needs `g++`).

## How it works

* The IMF is played through an OPL2 emulator ([ymfm](https://github.com/aaronsgiles/ymfm), BSD-3, in `ymfm/`).
* The output rate is `560 * MUSIC_SPT` (560 Hz is the Keen 1-3 IMF tick rate), so tempo is exact.
  The default `MUSIC_SPT = 19` gives 10640 Hz and a 13 MB set; `24` (13.4 kHz, 17 MB) sounds
  brighter. Edit it at the top of the music section of the `Makefile`.
* Songs are rendered twice and only the second pass is kept, then resampled as a circular
  buffer, so the loop is seamless and notes still ringing at the end carry over to the start.
* DC offset is removed first (OPL2's half-sine and pulse waveforms are unipolar and some songs carry a lot of it),
  then every song is normalised to the same K-weighted loudness (ITU-R BS.1770 / LUFS) with a soft limiter, so all
  songs are equally loud and the music can be matched to the sound effects.
* The target is `MUSIC_LUFS` in the `Makefile`, measured *as heard at the GBA output*. The sound effects
  (PSG square waves at full volume) measure about -18 LUFS, so the default of -19 puts the music at roughly
  the same level. Raise it for louder music, lower it for quieter. The music plays at full Direct Sound volume.

## Playback (src/VK_SoundEngine.c)

DMA1 feeds Direct Sound A, Timer0 is the sample clock and Timer1 (cascaded) counts samples
so the IRQ handler restarts the song at the exact loop point. The CPU does no work while music
plays, and the PSG sound effects are untouched.

```c
VK_PlayMusic(VKM_MENU);      // does nothing if it is already playing
VK_StopMusic();
VK_SetMusicEnabled(0/1);     // the options menu switch
VK_PlayLevelMusic(level);    // uses VK_MusicForLevel()
```

## Choosing which song plays where

Edit `VK_MusicForLevel()` in `src/VK_SoundEngine.c`. The original Keen 1-3 had no level music,
so the default assignment is just a starting point.

## Adding songs

Drop the `.imf` in `music/imfs`, add its name to `MUSIC_IMFS` in the `Makefile`, run `make music`.
Songs must be 560 Hz type-1 IMFs (all Keen 1-3 ones are).
