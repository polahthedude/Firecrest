// The Wii Menu channel's program (ports/wii/make_wad.py packs it): starts sd:/apps/falcon_game/boot.dol, so the channel never needs
// reinstalling when the game on the card changes. Linked high (CMakeLists.txt), above everything the game's DOL loads into.
#include <fat.h>
#include <gccore.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct {
    u32 offset[18], address[18], size[18];  // 7 text sections, then 11 data
    u32 bss, bssSize, entry;
} Dol;

static const char* boot(void) {
    if (!fatInitDefault()) return "No SD card.";
    FILE* f = fopen("sd:/apps/falcon_game/boot.dol", "rb");
    if (f == NULL) return "No sd:/apps/falcon_game/boot.dol.";
    static Dol dol;
    if (fread(&dol, sizeof dol, 1, f) != 1) return "boot.dol is too short.";
    for (int i = 0; i < 18; i++) {
        if (dol.size[i] == 0) continue;
        if (dol.address[i] < 0x80003000 || dol.address[i] + dol.size[i] > 0x81200000) return "boot.dol loads where this program is.";
        if (fseek(f, dol.offset[i], SEEK_SET) != 0 || fread((void*)dol.address[i], 1, dol.size[i], f) != dol.size[i]) return "boot.dol is cut short.";
        DCFlushRange((void*)dol.address[i], dol.size[i]), ICInvalidateRange((void*)dol.address[i], dol.size[i]);
    }
    fclose(f);
    memset((void*)dol.bss, 0, dol.bssSize), DCFlushRange((void*)dol.bss, dol.bssSize);
    fatUnmount("sd:");
    SYS_ResetSystem(SYS_SHUTDOWN, 0, 0);
    IRQ_Disable();
    ((void (*)(void))dol.entry)();
    return "boot.dol did not start.";
}

int main(void) {
    const char* failed = boot();
    VIDEO_Init();
    GXRModeObj* mode = VIDEO_GetPreferredMode(NULL);
    void* frame = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
    console_init(frame, 20, 20, mode->fbWidth, mode->xfbHeight, mode->fbWidth * VI_DISPLAY_PIX_SZ);
    VIDEO_Configure(mode), VIDEO_SetNextFramebuffer(frame), VIDEO_SetBlack(false), VIDEO_Flush(), VIDEO_WaitVSync();
    printf("\n\n  Firecrest could not start: %s\n  Back to the Wii Menu in 10 seconds.\n", failed);
    sleep(10);
    SYS_ResetSystem(SYS_RETURNTOMENU, 0, 0);
    return 0;
}
