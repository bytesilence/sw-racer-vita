#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

struct gcov_info;
extern const struct gcov_info *const __gcov_info_start[], *const __gcov_info_end[];
void __gcov_info_to_gcda(const struct gcov_info *, void (*)(const char *, void *),
    void (*)(const void *, unsigned, void *), void *(*)(unsigned, void *), void *);
void __gcov_filename_to_gcfn(const char *, void (*)(const void *, unsigned, void *), void *);

typedef struct ProfileAllocation {
    struct ProfileAllocation *next;
    max_align_t alignment;
} ProfileAllocation;

typedef struct {
    FILE *stream;
    ProfileAllocation *allocations;
    size_t bytes;
    bool failed;
} ProfileDump;

static void write_profile_data(const void *data, unsigned size, void *argument)
{
    ProfileDump *dump = argument;
    if (!dump->failed) {
        const size_t written = fwrite(data, 1, size, dump->stream);
        dump->bytes += written;
        dump->failed = written != size;
    }
}

static void write_profile_name(const char *name, void *argument)
{
    __gcov_filename_to_gcfn(name, write_profile_data, argument);
}

static void *allocate_profile_data(unsigned size, void *argument)
{
    ProfileDump *dump = argument;
    if (size > SIZE_MAX - sizeof(ProfileAllocation)) return NULL;
    ProfileAllocation *allocation = malloc(sizeof(*allocation) + size);
    if (!allocation) return NULL;
    allocation->next = dump->allocations;
    dump->allocations = allocation;
    return allocation + 1;
}

void arm_profile_dump(FILE *report)
{
    const char *path = "uma0:/Transfer/SW_RACER/arm-profile-0330.gcfn";
    FILE *stream = fopen(path, "wb");
    if (!stream) {
        path = "ux0:/data/arm-profile-0330.gcfn";
        stream = fopen(path, "wb");
    }
    if (!stream) {
        fputs("arm_profile_save=FAIL open\n", report);
        return;
    }
    ProfileDump dump = {.stream = stream};
    unsigned units = 0;
    for (const struct gcov_info *const *entry = __gcov_info_start; entry != __gcov_info_end && !dump.failed; ++entry) {
        __gcov_info_to_gcda(*entry, write_profile_name, write_profile_data, allocate_profile_data, &dump);
        while (dump.allocations) {
            ProfileAllocation *allocation = dump.allocations;
            dump.allocations = allocation->next;
            free(allocation);
        }
        ++units;
    }
    const bool passed = fclose(stream) == 0 && !dump.failed && units != 0;
    fprintf(report, "arm_profile_save=%s units=%u bytes=%lu path=%s\n",
        passed ? "PASS" : "FAIL", units, (unsigned long)dump.bytes, path);
}
