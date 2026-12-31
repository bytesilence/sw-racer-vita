#include "race_report.h"
#include "thread_load.h"
#include "gpu_timing.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <string.h>

enum { BUFFER_BYTES = 64 * 1024, TAIL_BYTES = 1024 * 1024, MAX_WRITES = 1024, MAX_MARKS = 32768 };
enum { WRITE_BUFFER, WRITE_EXPLICIT, WRITE_PERIODIC, WRITE_FINISH };

typedef struct {
    uint64_t start, elapsed;
    unsigned bytes, cause;
    bool disk;
} ReportWrite;

typedef struct {
    uint64_t at_us, frame_us;
    unsigned frame, progress, segment, render_frame;
    int lap, node;
} TrackMark;

static FILE *stream;
static char stream_buffer[BUFFER_BYTES], tail[TAIL_BYTES];
static ReportWrite writes[MAX_WRITES];
static TrackMark marks[MAX_MARKS];
static unsigned tail_end, tail_used, write_count, dropped_writes, mark_count, dropped_marks, write_cause;
static uint64_t received, guest_exit_us;
static atomic_bool in_race;
static bool memory, race_finished;
static SceUID write_lock = -1, stream_lock = -1, report_thread;

// Background writer (default): the game only copies its log into the RAM ring `tail`, a thread on CPU3
// writes it to the card. Written synchronously, each 64 KB took 30–45 ms on uma0 and one write 453 ms
// in the race (08.40, Mon Gazza); 157 of 162 frames over 100 ms contained such a write.
static bool async;
static FILE *async_disk;
static atomic_uint async_produced, async_consumed;
static atomic_bool async_stop;
static SceUID async_thread = -1, async_signal = -1;
static unsigned async_waits, async_disk_writes, async_peak, async_errors;
static uint64_t async_disk_us, async_disk_max_us;

int __real_fflush(FILE *file);
int __real_fputs(const char *text, FILE *file);
int __real_fputc(int c, FILE *file);
size_t __real_fwrite(const void *data, size_t size, size_t count, FILE *file);

static bool lock_stream(FILE *file)
{
    return !stream || file != stream || sceKernelLockMutex(stream_lock, 1, NULL) >= 0;
}

static void unlock_stream(FILE *file)
{
    if (stream && file == stream) sceKernelUnlockMutex(stream_lock, 1);
}

// Normal play (09.96): these lines come with every picture, 2 KB together or almost 300 MB per hour. In the race the log keeps them
// for the first 64 pictures and for every 64th; race_track_sample with the time of each picture stays.
// 11.56: the tests too, and the lines only they write (3 KB per picture, formatted on the game thread and on CPU2). render_frame stays
// there, it comes after the race. Marker log-every-picture: every line, as until 11.55.
// 11.87: normal play keeps them for the first eight pictures of a race only, and not in the camera flight. race_track_sample comes with
// every 64th picture (race_drive.c). Marker log-full: as a test.
enum { DETAIL_PICTURES = 64, PLAY_PICTURES = 8 };
static bool play_log, thin_log;
static atomic_bool picture_detail = true;

void race_report_play(bool on)
{
    play_log = on;
    atomic_store_explicit(&picture_detail, !on, memory_order_relaxed);
    if (stream) fprintf(stream, "race_report_play=%u\n", on);
}

void race_report_thin(bool on)
{
    thin_log = on;
    if (stream) fprintf(stream, "race_report_picture_lines=%s\n", play_log ? "first" : on ? "every_64th" : "all");
}

bool race_report_picture_lines(void)
{
    return !(play_log || thin_log) || atomic_load_explicit(&picture_detail, memory_order_relaxed);
}

static bool picture_line(const char *format)
{
    static const struct { const char *text; unsigned length; } lines[] = {
#define LINE(text) {text, sizeof(text) - 1}
        LINE("world_catalog_scene "), LINE("world_cpu2_frame "), LINE("world_cpu2_submit "), LINE("world_partial_frame "),
        LINE("world_pod_selection "), LINE("world_coarse_pods tick="), LINE("world_coarse_player tick="),
        LINE("world_coarse_pod_draws "), LINE("race_tick=%s"), LINE("face_list_producer "), LINE("race_scene_parallel_consumer "),
        LINE("world_cull_frame "), LINE("mesh_transform_frame "), LINE("mesh_transform_range "), LINE("mesh_transform_profile="),
        LINE("mesh_face_batch_frame "), LINE("mesh_face_profile "), LINE("spline_matrix_frame "), LINE("spline_matrix_rejected="),
        LINE("face_pack_frame "), LINE("face_list_batch_frame "), LINE("face_geometry_frame "), LINE("model_color_frame "),
        LINE("native_affine_frame "), LINE("collision_batch_frame "),
        LINE("render_frame="),  // the last one: only in normal play
#undef LINE
    };
    const unsigned count = sizeof(lines) / sizeof(*lines) - !play_log;
    for (unsigned i = 0; i < count; ++i)
        if (!strncmp(format, lines[i].text, lines[i].length)) return true;
    return false;
}

void race_report_driving(bool driving)
{
    if (thin_log && !driving) atomic_store_explicit(&picture_detail, true, memory_order_relaxed);
}

// The cookie lock protects the RAM ring after stdio has assembled a write.
// Take a separate lock before touching the FILE buffer from any producer.
int __wrap_fprintf(FILE *file, const char *format, ...)
{
    if ((play_log || thin_log) && file == stream && !atomic_load_explicit(&picture_detail, memory_order_relaxed)
            && picture_line(format)) return 0;
    if (!lock_stream(file)) return -1;
    va_list arguments;
    va_start(arguments, format);
    const int result = vfprintf(file, format, arguments);
    va_end(arguments);
    unlock_stream(file);
    return result;
}

int __wrap_fputs(const char *text, FILE *file)
{
    if (!lock_stream(file)) return EOF;
    const int result = __real_fputs(text, file);
    unlock_stream(file);
    return result;
}

int __wrap_fputc(int c, FILE *file)
{
    if (!lock_stream(file)) return EOF;
    const int result = __real_fputc(c, file);
    unlock_stream(file);
    return result;
}

size_t __wrap_fwrite(const void *data, size_t size, size_t count, FILE *file)
{
    if (!lock_stream(file)) return 0;
    const size_t result = __real_fwrite(data, size, count, file);
    unlock_stream(file);
    return result;
}

static void append_tail(const char *data, unsigned bytes)
{
    received += bytes;
    if (bytes > sizeof(tail)) {
        data += bytes - sizeof(tail);
        bytes = sizeof(tail);
    }
    const unsigned contiguous = sizeof(tail) - tail_end;
    const unsigned first = bytes < contiguous ? bytes : contiguous;
    memcpy(tail + tail_end, data, first);
    memcpy(tail, data + first, bytes - first);
    tail_end = (tail_end + bytes) % sizeof(tail);
    tail_used = bytes < sizeof(tail) - tail_used ? tail_used + bytes : sizeof(tail);
}

static int async_writer(SceSize args, void *argp)
{
    (void)args;
    (void)argp;
    for (;;) {
        const bool stopping = atomic_load_explicit(&async_stop, memory_order_acquire);
        const unsigned consumed = atomic_load_explicit(&async_consumed, memory_order_relaxed);
        const unsigned produced = atomic_load_explicit(&async_produced, memory_order_acquire);
        if (produced == consumed) {
            if (stopping) break;
            SceUInt timeout = 100000;
            sceKernelWaitSema(async_signal, 1, &timeout);
            continue;
        }
        const unsigned offset = consumed % TAIL_BYTES;
        unsigned count = produced - consumed;
        if (count > TAIL_BYTES - offset) count = TAIL_BYTES - offset;
        const uint64_t began = sceKernelGetSystemTimeWide();
        const bool saved = __real_fwrite(tail + offset, 1, count, async_disk) == count && __real_fflush(async_disk) == 0;
        const uint64_t elapsed = sceKernelGetSystemTimeWide() - began;
        async_errors += !saved;
        ++async_disk_writes;
        async_disk_us += elapsed;
        if (elapsed > async_disk_max_us) async_disk_max_us = elapsed;
        atomic_store_explicit(&async_consumed, consumed + count, memory_order_release);
    }
    return 0;
}

// Called with write_lock held, so there is one producer.
static void async_append(const char *data, unsigned count)
{
    while (count) {
        const unsigned produced = atomic_load_explicit(&async_produced, memory_order_relaxed);
        const unsigned used = produced - atomic_load_explicit(&async_consumed, memory_order_acquire);
        const unsigned offset = produced % TAIL_BYTES;
        unsigned room = TAIL_BYTES - used;
        if (room > TAIL_BYTES - offset) room = TAIL_BYTES - offset;
        if (!room) {
            // The card is more than 1 MB behind: wait rather than lose diagnostics.
            ++async_waits;
            sceKernelSignalSema(async_signal, 1);
            sceKernelDelayThread(1000);
            continue;
        }
        const unsigned part = count < room ? count : room;
        memcpy(tail + offset, data, part);
        atomic_store_explicit(&async_produced, produced + part, memory_order_release);
        if (used + part > async_peak) async_peak = used + part;
        data += part;
        count -= part;
    }
    sceKernelSignalSema(async_signal, 1);
}

static bool start_async_writer(FILE *disk)
{
    async_disk = disk;
    async_signal = sceKernelCreateSema("RacerReportSignal", 0, 0, 1, NULL);
    if (async_signal < 0) return false;
    // CPU3 first: the thread mostly waits for the card and should not interrupt the race threads.
    async_thread = sceKernelCreateThread("RacerReportWriter", async_writer, 0x10000110, 16 * 1024, 0, 0x80000, NULL);
    if (async_thread < 0)
        async_thread = sceKernelCreateThread("RacerReportWriter", async_writer, 0x10000110, 16 * 1024, 0, 0, NULL);
    thread_load_note("RacerReportWriter", async_thread);
    if (async_thread >= 0 && sceKernelStartThread(async_thread, 0, NULL) >= 0) return true;
    if (async_thread >= 0) sceKernelDeleteThread(async_thread);
    sceKernelDeleteSema(async_signal);
    async_thread = async_signal = -1;
    return false;
}

static bool stop_async_writer(void)
{
    if (async_thread < 0) return true;
    atomic_store_explicit(&async_stop, true, memory_order_release);
    sceKernelSignalSema(async_signal, 1);
    SceUInt timeout = 30 * 1000 * 1000;
    const bool ended = sceKernelWaitThreadEnd(async_thread, NULL, &timeout) >= 0;
    if (ended) {
        sceKernelDeleteThread(async_thread);
        sceKernelDeleteSema(async_signal);
        async_thread = async_signal = -1;
    }
    return ended && !async_errors;
}

static int write_report(void *cookie, const char *data, int count)
{
    FILE *disk = cookie;
    if (sceKernelLockMutex(write_lock, 1, NULL) < 0) return -1;
    const bool measured = atomic_load_explicit(&in_race, memory_order_relaxed);
    const bool to_disk = !async && (!measured || !memory);
    const uint64_t began = measured ? sceKernelGetSystemTimeWide() : 0;
    bool saved;
    if (async) {
        async_append(data, (unsigned)count);
        saved = true;
    } else if (to_disk) {
        saved = fwrite(data, 1, (size_t)count, disk) == (size_t)count && __real_fflush(disk) == 0;
    } else {
        append_tail(data, (unsigned)count);
        saved = true;
    }
    if (measured) {
        const uint64_t elapsed = sceKernelGetSystemTimeWide() - began;
        if (write_count < MAX_WRITES) {
            const unsigned cause = sceKernelGetThreadId() == report_thread ? write_cause : WRITE_BUFFER;
            writes[write_count++] = (ReportWrite){began, elapsed, (unsigned)count, cause, to_disk};
        } else {
            ++dropped_writes;
        }
    }
    sceKernelUnlockMutex(write_lock, 1);
    return saved ? count : -1;
}

FILE *race_report_open(FILE *disk)
{
    const char path[] = "ux0:/data/SW_RACER/race-report-policy.txt";
    FILE *request = fopen(path, "rb");
    if (request) {
        char option[12];
        const bool read = fgets(option, sizeof(option), request) && fgetc(request) == EOF;
        fclose(request);
        if (sceIoRemove(path) < 0 || !read
            || (strcmp(option, "direct\n") && strcmp(option, "memory\n") && strcmp(option, "async\n"))) {
            fputs("race_report_policy=invalid\n", disk);
            return disk;
        }
        memory = !strcmp(option, "memory\n");
        async = !strcmp(option, "async\n");
    } else {
        // Without a test request, normal play and tests use the background writer.
        async = true;
    }
    write_lock = sceKernelCreateMutex("RacerReport", 0, 0, NULL);
    if (write_lock >= 0) stream_lock = sceKernelCreateMutex("RacerReportStream", 0, 0, NULL);
    if (stream_lock < 0) {
        if (write_lock >= 0) sceKernelDeleteMutex(write_lock);
        fputs("race_report_policy=unavailable\n", disk);
        return disk;
    }
    FILE *candidate = funopen(disk, NULL, write_report, NULL, NULL);
    if (!candidate || setvbuf(candidate, stream_buffer, _IOFBF, sizeof(stream_buffer)) != 0) {
        if (candidate) fclose(candidate);
        sceKernelDeleteMutex(stream_lock);
        sceKernelDeleteMutex(write_lock);
        fputs("race_report_policy=unavailable\n", disk);
        return disk;
    }
    const bool async_requested = async;
    if (async && !start_async_writer(disk)) async = false;
    stream = candidate;
    report_thread = sceKernelGetThreadId();
    fprintf(stream, "race_report_policy=%s buffer_bytes=%u tail_bytes=%u\n",
        memory ? "memory" : async ? "async" : "direct", BUFFER_BYTES, memory || async ? TAIL_BYTES : 0);
    if (async_requested && !async) fputs("race_report_async=unavailable\n", stream);
    return stream;
}

static int flush_report(FILE *log, unsigned cause)
{
    if (!log || log != stream) return __real_fflush(log);
    if (!lock_stream(log)) return EOF;
    const bool owner = sceKernelGetThreadId() == report_thread;
    if (owner) write_cause = cause;
    const int result = __real_fflush(log);
    if (owner) write_cause = WRITE_BUFFER;
    unlock_stream(log);
    return result;
}

int __wrap_fflush(FILE *log)
{
    return flush_report(log, WRITE_EXPLICIT);
}

void race_report_periodic_flush(FILE *log)
{
    flush_report(log, WRITE_PERIODIC);
}

bool race_report_compact(void)
{
    return stream && memory;
}

void race_report_begin(void)
{
    if (!stream || in_race || race_finished) return;
    // Keep the normal entry and its first ready marker visible to the paired agent.
    if (!lock_stream(stream)) return;
    __real_fflush(stream);
    atomic_store_explicit(&in_race, true, memory_order_relaxed);
    unlock_stream(stream);
}

bool race_report_track(unsigned frame, int lap, unsigned progress, int node, unsigned segment,
    uint64_t at_us, uint64_t frame_us)
{
    atomic_store_explicit(&picture_detail, play_log ? frame <= PLAY_PICTURES : frame <= DETAIL_PICTURES || frame % DETAIL_PICTURES == 0,
        memory_order_relaxed);
    if (!in_race || !memory) return false;
    if (mark_count < MAX_MARKS) {
        marks[mark_count++] = (TrackMark){at_us, frame_us, frame, progress, segment, gpu_timing_game_frame(), lap, node};
    } else {
        ++dropped_marks;
    }
    return true;
}

static void write_tail(void)
{
    const unsigned first = (tail_end + sizeof(tail) - tail_used) % sizeof(tail);
    unsigned offset = first;
    unsigned count = tail_used;
    if (received > tail_used) {
        // The oldest bytes can begin halfway through one diagnostic record.
        while (count && tail[offset] != '\n') {
            offset = (offset + 1) % sizeof(tail);
            --count;
        }
        if (count) {
            offset = (offset + 1) % sizeof(tail);
            --count;
        }
    }
    const unsigned contiguous = sizeof(tail) - offset;
    const unsigned part = count < contiguous ? count : contiguous;
    fwrite(tail + offset, 1, part, stream);
    fwrite(tail, 1, count - part, stream);
}

void race_report_end(void)
{
    if (!stream || !in_race) return;
    if (!lock_stream(stream)) return;
    write_cause = WRITE_FINISH;
    __real_fflush(stream);
    write_cause = WRITE_BUFFER;
    atomic_store_explicit(&in_race, false, memory_order_relaxed);
    race_finished = true;
    unlock_stream(stream);
    if (memory) {
        fprintf(stream, "\nrace_report_ram received=%" PRIu64 " retained=%u marks=%u lost_marks=%u\n",
            received, tail_used, mark_count, dropped_marks);
        write_tail();
        for (unsigned i = 0; i < mark_count; ++i) {
            const TrackMark *mark = &marks[i];
            fprintf(stream, "race_track_sample=%u lap=%d progress_bp=%u node=%d segment_bp=%u at_us=%" PRIu64
                " frame_us=%" PRIu64 " display_swap=%u\n",
                mark->frame, mark->lap, mark->progress, mark->node, mark->segment, mark->at_us, mark->frame_us,
                gpu_timing_resolve_input_frame(mark->render_frame));
        }
    }
    for (unsigned i = 0; i < write_count; ++i) {
        const ReportWrite *write = &writes[i];
        static const char *const causes[] = {"buffer", "explicit", "periodic", "finish"};
        fprintf(stream, "race_report_write at_us=%" PRIu64 " elapsed_us=%" PRIu64 " bytes=%u cause=%s disk=%u\n",
            write->start, write->elapsed, write->bytes, causes[write->cause], write->disk);
    }
    fprintf(stream, "race_report_writes count=%u dropped=%u\n", write_count, dropped_writes);
    if (async) {
        fprintf(stream, "race_report_async disk_writes=%u disk_us=%" PRIu64 " max_disk_us=%" PRIu64
            " peak_bytes=%u waits=%u errors=%u\n", async_disk_writes, async_disk_us, async_disk_max_us,
            async_peak, async_waits, async_errors);
    }
}

void race_report_guest_exit(void)
{
    if (stream) guest_exit_us = sceKernelGetSystemTimeWide();
}

bool race_report_close(FILE *log)
{
    if (log != stream) return true;
    race_report_end();
    if (guest_exit_us) {
        const uint64_t now = sceKernelGetSystemTimeWide();
        fprintf(log, "race_report_exit guest_exit_us=%" PRIu64 " report_final_us=%" PRIu64
            " elapsed_us=%" PRIu64 "\n", guest_exit_us, now, now - guest_exit_us);
    }
    const bool intact = !ferror(stream);
    const int result = fclose(stream);
    stream = NULL;
    // fclose moved the last bytes into the ring; the writer drains it before the file is closed.
    const bool drained = stop_async_writer();
    sceKernelDeleteMutex(stream_lock);
    sceKernelDeleteMutex(write_lock);
    return result == 0 && intact && drained;
}
