#---------------------------------------------------------------------------------
# Red3D Pass — processus de fond (mode passage) : make -> Red3D-Pass.cia
#   réutilise ../source/social.c (même protocole d'échange que l'écran Social de Red3D)
#---------------------------------------------------------------------------------
ifeq ($(strip $(DEVKITARM)),)
$(error "DEVKITARM n'est pas défini")
endif
include $(DEVKITARM)/base_tools

TARGET       := Red3D-Pass
APP_TITLE    := Red3D Pass
PRODUCT_CODE := CTR-N-R3DP
UNIQUE_ID    := $(shell sed -n "s/^#define PASS_UNIQUE_ID[ \t]*\(0x[0-9A-Fa-f]*\).*/\1/p" ../source/pass_id.h)

ARCH    := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
CFLAGS  := -O2 -Wall -std=gnu11 -ffunction-sections $(ARCH) -D__3DS__ \
           -I$(DEVKITPRO)/libctru/include -I../source
LDFLAGS := -specs=3dsx.specs $(ARCH) -Wl,--gc-sections -L$(DEVKITPRO)/libctru/lib

OBJS := main.o social.o miistudio.o

.PHONY: all clean
all: $(TARGET).cia

main.o: main.c ../source/social.h
	$(CC) $(CFLAGS) -c $< -o $@

miistudio.o: ../source/miistudio.c ../source/miistudio.h
	$(CC) $(CFLAGS) -c $< -o $@

social.o: ../source/social.c ../source/social.h
	$(CC) $(CFLAGS) -c $< -o $@

$(TARGET).elf: $(OBJS)
	$(CC) $(LDFLAGS) $(OBJS) -lctru -lm -o $@

$(TARGET).cia: $(TARGET).elf pass.rsf
	@command -v makerom >/dev/null || { echo "makerom introuvable"; exit 1; }
	makerom -f cia -o $@ -elf $(TARGET).elf -rsf pass.rsf -target t -exefslogo \
		-DAPP_TITLE="$(APP_TITLE)" -DAPP_PRODUCT_CODE="$(PRODUCT_CODE)" -DAPP_UNIQUE_ID="$(UNIQUE_ID)"
	@echo "OK -> $@"

clean:
	rm -f *.o $(TARGET).elf $(TARGET).cia
