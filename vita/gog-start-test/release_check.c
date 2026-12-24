#include "release_check.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <psp2/common_dialog.h>
#include <psp2/io/stat.h>
#include <psp2/message_dialog.h>
#include <vitaGL.h>
#include <zlib.h>

// The same English GOG build that gog_start.c load_gog_pe accepts.
enum { EXE_SIZE = 872448 };
#define EXE_CRC32 UINT32_C(0xf7eb1244)
#define GAME_DIR "ux0:/data/SW_RACER"

static const char missing_files[] =
    "The game files were not found.\n\n"
    "Run prepare_game_data.py on your PC and copy the folder SW_RACER it creates to ux0:data/, so that "
    "ux0:data/SW_RACER/SWEP1RCR.EXE and ux0:data/SW_RACER/data/ exist.";
static const char wrong_version[] =
    "This SWEP1RCR.EXE is not supported.\n\n"
    "The port needs the English GOG version of the game. Run prepare_game_data.py on your PC: it checks your copy "
    "and creates the folder SW_RACER for ux0:data/.";
static const char missing_shader_compiler[] =
    "libshacccg.suprx was not found.\n\n"
    "Like most 3D homebrew, the port needs the shader compiler in ur0:data/libshacccg.suprx. "
    "The README links a guide to extract it.";

static bool exists(const char *path, bool directory)
{
    SceIoStat stat;
    if (sceIoGetstat(path, &stat) < 0) return false;
    return directory == SCE_S_ISDIR(stat.st_mode);
}

static bool supported_exe(FILE *exe)
{
    uint8_t *data = malloc(EXE_SIZE);
    const bool supported = data && fread(data, 1, EXE_SIZE, exe) == EXE_SIZE && fgetc(exe) == EOF && !ferror(exe)
        && (uint32_t)crc32(0, data, EXE_SIZE) == EXE_CRC32;
    free(data);
    return supported;
}

static const char *start_problem(void)
{
    FILE *exe = fopen(GAME_DIR "/SWEP1RCR.EXE", "rb");
    if (exe == NULL || !exists(GAME_DIR "/data", true)) {
        if (exe != NULL) fclose(exe);
        return missing_files;
    }
    const bool supported = supported_exe(exe);
    fclose(exe);
    if (!supported) return wrong_version;
    // vitaShaRK looks in both places, depending on its version.
    if (!exists("ur0:/data/libshacccg.suprx", false) && !exists("ur0:/data/external/libshacccg.suprx", false)) {
        return missing_shader_compiler;
    }
    return NULL;
}

// The system dialog needs a running display: vitaGL with the same set-up as vita_graphics_open, and vglSwapBuffers(GL_TRUE)
// draws the dialog over each picture, as for the keyboard in text_entry.c. vitaGL starts without libshacccg.suprx.
static void show_message(const char *text)
{
    vglSetCircularPoolSize(4 * 1024 * 1024);
    vglInitWithCustomSizes(1024 * 1024, 960, 544, 24 * 1024 * 1024, 32 * 1024 * 1024, 0, 0, SCE_GXM_MULTISAMPLE_NONE);
    SceCommonDialogConfigParam config;
    sceCommonDialogConfigParamInit(&config);
    sceCommonDialogSetConfigParam(&config);

    SceMsgDialogUserMessageParam message;
    memset(&message, 0, sizeof(message));
    message.buttonType = SCE_MSG_DIALOG_BUTTON_TYPE_OK;
    message.msg = (const SceChar8 *)text;
    SceMsgDialogParam parameters;
    sceMsgDialogParamInit(&parameters);
    parameters.mode = SCE_MSG_DIALOG_MODE_USER_MSG;
    parameters.userMsgParam = &message;
    if (sceMsgDialogInit(&parameters) < 0) return;
    while (sceMsgDialogGetStatus() != SCE_COMMON_DIALOG_STATUS_FINISHED) {
        glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        vglSwapBuffers(GL_TRUE);
    }
    sceMsgDialogTerm();
}

bool release_check_start(void)
{
    const char *problem = start_problem();
    if (problem == NULL) return true;
    show_message(problem);
    return false;
}
