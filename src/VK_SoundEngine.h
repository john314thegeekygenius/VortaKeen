
/*
 * 
 * VortaKeen - A port of Commander Keen Invasion of the Vorticons for the Gameboy Advance
 * 
 * Started 06.17.22
 * 
 * Copyright (c) John314
 * 
 * Commander Keen is a trademark of ID software
 * 
*/

#ifndef __VK_SOUND_ENG__
#define __VK_SOUND_ENG__

#include "../sound/VK_SOUNDS.h"
#include "../music/VK_MUSIC.h"

extern short VK_SoundEnabled;
extern short VK_MusicEnabled;

GBA_ARM void VK_SoundHandler();
void VK_SetupSound();
void VK_PlaySoundIRQ(unsigned short *data,unsigned short len, unsigned short priority);
void VK_PlaySound(unsigned short soundid);
void VK_StopSound();
int VK_SoundDone();

// Music
void VK_PlayMusic(short track); // VKM_ id, does nothing if it's already playing. VKM_NONE stops
void VK_StopMusic();
void VK_SetMusicEnabled(short enabled);
int VK_MusicPlaying();
short VK_MusicForLevel(unsigned short levelid);
void VK_PlayLevelMusic(unsigned short levelid);

#endif
