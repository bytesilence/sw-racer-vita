#ifndef VITA_GUEST_PC_PROFILE_H
#define VITA_GUEST_PC_PROFILE_H

#include <stdint.h>
#include <stdio.h>

#if VITA_GOG_BUDGET_PROFILE
typedef enum { PROFILE_GUEST, PROFILE_WIN32, PROFILE_GRAPHICS } GuestPcDomain;
void guest_pc_profile_set_domain(GuestPcDomain domain);
#endif

void configure_guest_pc_profile(void);
void start_guest_pc_profile(FILE *log, uint64_t guest_started);
void report_guest_pc_profile(FILE *log);
void stop_guest_pc_profile(FILE *log);

#endif
