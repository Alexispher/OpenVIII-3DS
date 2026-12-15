.SUFFIXES:
.DEFAULT_GOAL := all
ifeq ($(strip $(DEVKITARM)),)
$(error DEVKITARM must point to the devkitARM installation)
endif
include $(DEVKITARM)/3ds_rules

TARGET := openviii
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -Werror -ffunction-sections -fdata-sections $(ARCH)
CPPFLAGS := -I$(DEVKITPRO)/libctru/include -Ivendor -MMD -MP
LDFLAGS := -specs=3dsx.specs $(ARCH) -Wl,--gc-sections,-u,runtime_licenses,-Map,$(TARGET).map
LIBS := -L$(DEVKITPRO)/libctru/lib -lcitro2d -lcitro3d -lctru -lm

.PHONY: all clean
all: $(TARGET).3dsx

build:
	mkdir -p $@

GAME_OBJECTS := $(addprefix build/,main.o game.o fs_archive.o field_image.o zzz.o jsm.o movie.o infirmary.o sound.o field_model.o)
OBJECTS := $(GAME_OBJECTS) build/pp_pack.o build/notices.o

build/%.o: source/%.c | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/pp_pack.o: vendor/pp_pack.c vendor/pp_pack.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

build/notices.o: source/notices.S vendor/OpenVIII-LICENSE vendor/LICENSE | build
	$(CC) $(ARCH) -c $< -o $@

$(TARGET).elf: $(OBJECTS)
	$(CC) $(LDFLAGS) $^ $(LIBS) -o $@

build/$(TARGET).smdh: $(DEVKITPRO)/libctru/default_icon.png Makefile | build
	smdhtool --create "OpenVIII" "Native Nintendo 3DS port" "OpenVIII team" $< $@

$(TARGET).3dsx: $(TARGET).elf build/$(TARGET).smdh Makefile
	3dsxtool $< $@ --smdh=build/$(TARGET).smdh

clean:
	rm -f $(OBJECTS) $(OBJECTS:.o=.d) build/$(TARGET).smdh $(TARGET).elf $(TARGET).3dsx $(TARGET).map

-include $(OBJECTS:.o=.d)
