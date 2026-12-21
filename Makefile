
#---------------------------------------------------------------------------------
# options for code generation
#---------------------------------------------------------------------------------
ARCH	:=	-mthumb -mthumb-interwork

CFLAGS	:=	-Wno-incompatible-pointer-types -Wall -O2  \
		-mcpu=arm7tdmi -mtune=arm7tdmi\
		$(ARCH)

CXXFLAGS	:=	$(CFLAGS) -fno-rtti -fno-exceptions

ASFLAGS	:=	$(ARCH)
LDFLAGS	=	$(ARCH) -Wl,-Map,$(notdir $*.map)

#---------------------------------------------------------------------------------
# any extra libraries we wish to link with the project
#---------------------------------------------------------------------------------
LIBS	:= -lmm -lgba

#---------------------------------------------
# files
#---------------------------------------------

BIN_NAME = VORTKEEN

GB_SRC = src/GBA_Defs.c src/VK_Main.c src/VK_SoundEngine.c src/VK_GraphicsEngine.c src/VK_LevelEngine.c src/VK_InputEngine.c src/VK_GUIEngine.c src/VK_SpriteEngine.c src/VK_ObjectsEngine.c src/VK_MainEngine.c 

GB_GBA = bin/$(BIN_NAME).gba

#-o $(GB_OBJ)

#https://gist.github.com/JShorthouse/bfe49cdfad126e9163d9cb30fd3bf3c2

build:
	arm-none-eabi-gcc crt0.s music/VK_MusicData.s -O2 $(GB_SRC) -w -mcpu=arm7tdmi -nostartfiles -Tlnkscript
	mkdir -p bin/
	#mv a.out $(GB_GBA)
	arm-none-eabi-objcopy -v -O binary a.out $(GB_GBA)
	./gbafix $(GB_GBA) -t $(BIN_NAME)

all: build


# Regenerate the music PCM from music/imfs (needs g++, only done when you change the music).
# More samples per tick = better sound but a bigger ROM: 19 -> 10.6 kHz (13 MB), 24 -> 13.4 kHz (17 MB)
MUSIC_SPT = 19
# Loudness of the music in LUFS, as heard at the GBA output. The sound effects measure about
# -18 LUFS, so -19 puts the music at roughly the same level. Raise/lower it to taste.
MUSIC_LUFS = -19
MUSIC_IMFS = menu marooned mars happy froggy ending musbones musbpipe muscorid muscreek \
	musdark musdesrt musegypt musepic musforst musgreek mushome musjung

imf2gba: tools/vkmusic/imf2gba.cpp
	g++ -O2 -std=c++14 tools/vkmusic/imf2gba.cpp tools/vkmusic/ymfm/ymfm_opl.cpp \
		tools/vkmusic/ymfm/ymfm_adpcm.cpp tools/vkmusic/ymfm/ymfm_pcm.cpp -o tools/vkmusic/imf2gba

music: imf2gba
	mkdir -p music/pcm
	cd music/imfs && ../../tools/vkmusic/imf2gba --spt $(MUSIC_SPT) --lufs $(MUSIC_LUFS) --pcm-dir ../pcm \
		--header ../VK_MUSIC.h --asm ../VK_MusicData.s --asm-prefix music/pcm/ \
		$(addsuffix .imf,$(MUSIC_IMFS))
