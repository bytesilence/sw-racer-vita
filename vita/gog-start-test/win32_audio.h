#ifndef VITA_WIN32_AUDIO_H
#define VITA_WIN32_AUDIO_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unicorn/unicorn.h>
#include "win32_files.h"

enum { WIN32_AUDIO_THUNKS = 0x50004000, WIN32_AUDIO_THUNKS_END = 0x50004780,
    WIN32_AUDIO_STREAM_PUMP = 0x004234c0, WIN32_AUDIO_THREAD = 0x00423330 };

bool win32_audio_install(uc_engine *uc, FILE *log);
bool win32_audio_create(uc_engine *uc, const uint8_t clsid[16], const uint8_t iid[16], uint32_t destination);
bool win32_audio_call(uc_engine *uc, uint32_t pc, uint32_t sp, uint32_t *result, unsigned *argument_bytes);
uint32_t win32_audio_create_event(const uint32_t *args);
uint32_t win32_audio_create_thread(uc_engine *uc, const uint32_t *args);
bool win32_audio_event_handle(uint32_t handle);
bool win32_audio_thread_handle(uint32_t handle);
bool win32_audio_close_handle(uint32_t handle);
void win32_audio_read_wav(const char *path);
void win32_audio_report(FILE *log, unsigned frame);
bool win32_audio_load_wave(Win32Files *files, uint32_t source, uint32_t handle, uint32_t offset, uint32_t size);
void win32_audio_start_voice_worker(FILE *log, Win32Files *files);
void win32_audio_stop_voice_worker(void);
bool win32_audio_queue_voice(uint32_t source, const char *path, uint32_t offset, uint32_t size, bool measure);

#endif
