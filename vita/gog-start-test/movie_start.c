#include "movie_start.h"

#include "movie_player.h"
#include "render_thread.h"
#include "vita_audio.h"

#include <inttypes.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum {
    FILMS = 3,
    CORE3_MASK = 0x80000, CORE2_MASK = 0x40000, FILM_PRIORITY = 0x10000108, FILM_STACK = 64 * 1024,
    PICTURE_WAIT_US = 4000,   // render thread: how often it looks for a picture while the game gives it nothing to do
    STEP_US = 10000,
    // All waits for the film thread count their own steps, not the time: in standby the clock goes on while all threads stand still.
    SILENT_STEPS = 2000,      // 20 s without a sign of life of the film thread: go on without films
    CLOSE_STEPS = 300,
    LAST_PICTURE_STEPS = 50,
    END_US = 2000000,         // for the last instructions of the film thread
    HOLD_US = 30000000, HOLD_STEP_US = 100000,
    MOST_UNSEEN = 300,        // pictures in a row that the render thread did not take: 20 s
    MOST_FAILURES = 30,       // pictures in a row that it could not show
    MOST_ERRORS = 8,          // waits in a row that ended neither with a batch nor with the time
};

static const char *const names[FILMS] = {"Goldie.znm", "TextCrawl.znm", "IntroScene.znm"};

// Between the film thread and the render thread: two pictures. `slots` names the one that is ready (bits 0 and 1) and the one that is being
// read (bits 2 and 3); 1 and 2 stand for the two, 0 for none. The film thread only writes into one that is neither.
enum { READY = 3, READING = 3 << 2 };
static struct {
    uint16_t *pixels;
    size_t bytes;
    unsigned width, height;
} pictures[2];
static atomic_uint slots;

static atomic_bool showing;  // the render thread looks for pictures of the films
static atomic_bool cover;    // the pictures of the game are left out; only the game thread sets it
static atomic_bool missed;   // one was left out
static atomic_bool stop, over, refused;
static atomic_uint alive, seen;

// Film thread, until `over`
static struct {
    MovieReport report;
    int file;
} films[FILMS];
static unsigned offered, replaced, unseen, seen_before;
static bool failed;  // no picture can be shown any more
static bool hang;    // marker movies-hang
static char folder[200];
static uint64_t ended_us;

// Game thread. HOLDS: the films ended when the game was about to draw the menu. Its loading bar and its black pictures would only flash
// up now, so the screen keeps the black of the last film until the last of the three SmushPlay.
static enum { OFF, RUNS, HOLDS, DONE } state;
static SceUID thread = -1;
static bool begun, repaint, lost;
static unsigned taken, core;
static uint64_t began_us, waited_us, held_us, looked_us, process_us, ran_us;
static VitaGraphics *screen;
static FILE *report_log;

static void tick(void) { atomic_fetch_add_explicit(&alive, 1, memory_order_relaxed); }
static bool film_stopped(void) { return atomic_load_explicit(&stop, memory_order_acquire); }

static uint64_t film_now(void)
{
    tick();
    return sceKernelGetSystemTimeWide();
}

static void film_wait(uint32_t microseconds)
{
    tick();
    sceKernelDelayThread(microseconds);
}

static long film_read(void *file, void *buffer, size_t size)
{
    tick();
    if (film_stopped()) return -1;
    const long got = sceIoRead(*(const SceUID *)file, buffer, size);
    return film_stopped() ? -1 : got;
}

static unsigned free_picture(void)
{
    unsigned now = atomic_load_explicit(&slots, memory_order_acquire);
    for (;;) {
        const unsigned ready = now & READY, reading = (now & READING) >> 2;
        unsigned pick = 1;
        while (pick == ready || pick == reading) ++pick;
        if (pick <= 2) return pick;
        // One is being read, the other was never shown: take it back.
        if (atomic_compare_exchange_weak_explicit(&slots, &now, now & ~(unsigned)READY, memory_order_acquire, memory_order_acquire)) {
            ++replaced;
            return ready;
        }
    }
}

// Copies the picture and goes on at once: a render thread that is busy never holds up the film and its sound.
static bool film_show(const uint16_t *pixels, unsigned width, unsigned height)
{
    tick();
    if (failed || film_stopped()) return false;
    const unsigned shown = atomic_load_explicit(&seen, memory_order_relaxed);
    unseen = shown == seen_before ? unseen + 1 : 0;
    seen_before = shown;
    failed = unseen > MOST_UNSEEN || atomic_load_explicit(&refused, memory_order_relaxed);
    if (failed) return false;
    const unsigned pick = free_picture();
    const size_t bytes = (size_t)width * height * sizeof(*pixels);
    if (pictures[pick - 1].bytes < bytes) {
        free(pictures[pick - 1].pixels);
        pictures[pick - 1].pixels = malloc(bytes);
        pictures[pick - 1].bytes = pictures[pick - 1].pixels ? bytes : 0;
        failed = !pictures[pick - 1].pixels;
        if (failed) return false;
    }
    memcpy(pictures[pick - 1].pixels, pixels, bytes);
    pictures[pick - 1].width = width;
    pictures[pick - 1].height = height;
    unsigned now = atomic_load_explicit(&slots, memory_order_relaxed);
    while (!atomic_compare_exchange_weak_explicit(&slots, &now, (now & ~(unsigned)READY) | pick, memory_order_release,
        memory_order_relaxed)) {}
    replaced += (now & READY) != 0;
    ++offered;
    return true;
}

static int film_main(SceSize size, void *unused)
{
    (void)size;
    (void)unused;
    static const MoviePlatform platform = {.now = film_now, .wait = film_wait, .show = film_show, .buttons = movie_player_buttons,
        .stopped = film_stopped, .beside_game = true};
    for (unsigned i = 0; i < FILMS && !failed && !film_stopped(); ++i) {
        tick();
        SceUID file = films[i].file = movie_player_file(folder, names[i]);
        if (file < 0) continue;
        films[i].report = movie_play(&platform, film_read, &file, 1.0f);  // SmushSetVolume(127), as the game asks for these three
        sceIoClose(file);
        while (hang && !film_stopped()) sceKernelDelayThread(100000);  // no sign of life: the way into the menu without the thread
    }
    // The last picture is a black one. Let it be seen before the render thread stops looking.
    for (unsigned i = 0; i < LAST_PICTURE_STEPS && !film_stopped() && (atomic_load_explicit(&slots, memory_order_relaxed) & READY); ++i)
        film_wait(STEP_US);
    ended_us = sceKernelGetSystemTimeWide();
    atomic_store_explicit(&showing, false, memory_order_release);
    atomic_store_explicit(&over, true, memory_order_release);
    return 0;
}

static bool old_order(FILE *log, const char *reason, int status)
{
    fprintf(log, "movie_start=after_loading reason=%s status=0x%08x\n", reason, (unsigned)status);
    return false;
}

static bool sync_render_thread(void)
{
    return render_thread_run((RenderCommand){.operation = RENDER_SYNC});
}

// Core 3 belongs to the system without the plugin CapUnlocker. Whether creating or starting the thread fails then is not documented.
static int start_thread(FILE *log)
{
    static const struct { unsigned core; int mask; } places[] = {{3, CORE3_MASK}, {2, CORE2_MASK}};
    const bool refused_for_test = sceIoRemove("ux0:/data/SW_RACER/movies-core2.txt") >= 0;
    int status = -1;
    for (unsigned i = 0; i < sizeof(places) / sizeof(places[0]); ++i) {
        core = places[i].core;
        if (refused_for_test && core == 3) continue;
        const char *call = "create";
        status = thread = sceKernelCreateThread("RacerFilm", film_main, FILM_PRIORITY, FILM_STACK, 0, places[i].mask, NULL);
        if (thread >= 0) {
            call = "start";
            status = sceKernelStartThread(thread, 0, NULL);
        }
        if (status >= 0) return status;
        fprintf(log, "movie_start_refused core=%u call=%s status=0x%08x\n", core, call, (unsigned)status);
        if (thread >= 0) sceKernelDeleteThread(thread);
        thread = -1;
    }
    return status;
}

bool movie_start_begin(VitaGraphics *graphics, FILE *log, const char *root)
{
    if (begun || !movie_player_enabled()) return false;
    begun = true;
    if (sceIoRemove("ux0:/data/SW_RACER/movies-after-loading.txt") >= 0) return old_order(log, "marker", 0);
    if (!render_thread_producer()) return old_order(log, "no_render_thread", 0);
    const int length = snprintf(folder, sizeof(folder), "%s", root);
    if (length < 0 || (size_t)length >= sizeof(folder)) return old_order(log, "path", length);
    hang = sceIoRemove("ux0:/data/SW_RACER/movies-hang.txt") >= 0;
    screen = graphics;
    report_log = log;
    began_us = sceKernelGetSystemTimeWide();
    process_us = sceKernelGetProcessTimeWide();
    vita_audio_films_only(true);
    atomic_store_explicit(&cover, true, memory_order_release);
    atomic_store_explicit(&showing, true, memory_order_release);
    // The render thread sleeps without a limit until its next batch. This empty one makes it look for pictures.
    const bool woken = sync_render_thread();
    const int status = woken ? start_thread(log) : -1;
    if (status < 0) {
        atomic_store_explicit(&showing, false, memory_order_release);
        atomic_store_explicit(&cover, false, memory_order_release);
        vita_audio_films_only(false);
        return old_order(log, woken ? "thread" : "render_thread", status);
    }
    state = RUNS;
    fprintf(log, "movie_start=beside_loading core=%u hang=%u\n", core, hang);
    fflush(log);
    return true;
}

// The game's pictures and its sound come back.
static void uncover(bool show_again)
{
    if (state == RUNS) ran_us += sceKernelGetProcessTimeWide() - process_us;
    atomic_store_explicit(&cover, false, memory_order_release);
    vita_audio_films_only(false);
    repaint = show_again && atomic_load_explicit(&missed, memory_order_relaxed);
    state = DONE;
}

static void report(const char *end)
{
    for (unsigned i = 0; i < FILMS && !lost; ++i) {
        if (films[i].file < 0) fprintf(report_log, "movie_skipped=file name=%s status=0x%08x\n", names[i], (unsigned)films[i].file);
        else if (films[i].file > 0) movie_player_report(report_log, names[i], &films[i].report, 1.0f);
    }
    fprintf(report_log, "movie_start_end=%s core=%u films_us=%" PRIu64 " waited_us=%" PRIu64 " offered=%u seen=%u replaced=%u"
        " game_pictures=%s\n", end, core, lost ? 0 : ended_us - began_us, waited_us, lost ? 0 : offered,
        atomic_load_explicit(&seen, memory_order_relaxed), lost ? 0 : replaced,
        atomic_load_explicit(&missed, memory_order_relaxed) ? "left_out" : "none");
}

// `over` is set: the thread is at its end and touches nothing any more.
static void join(void)
{
    SceUInt limit = END_US;
    if (sceKernelWaitThreadEnd(thread, NULL, &limit) >= 0) sceKernelDeleteThread(thread);
    thread = -1;
    // After this empty batch the render thread has seen that nothing is to be shown any more, and reads neither picture.
    if (!sync_render_thread()) return;
    for (unsigned i = 0; i < 2; ++i) {
        free(pictures[i].pixels);
        pictures[i].pixels = NULL;
        pictures[i].bytes = 0;
    }
}

// The film thread hangs. It keeps everything it may still touch; `stop` ends it as soon as it comes back.
static void abandon(void)
{
    lost = true;
    vita_audio_keep();
    atomic_store_explicit(&stop, true, memory_order_release);
    atomic_store_explicit(&showing, false, memory_order_release);
}

static bool wait_for_films(unsigned silent_steps)
{
    const uint64_t began = sceKernelGetProcessTimeWide();
    unsigned last = atomic_load_explicit(&alive, memory_order_relaxed), silent = 0;
    while (!atomic_load_explicit(&over, memory_order_acquire) && silent < silent_steps) {
        sceKernelDelayThread(STEP_US);
        const unsigned now = atomic_load_explicit(&alive, memory_order_relaxed);
        silent = now == last ? silent + 1 : 0;
        last = now;
    }
    waited_us += sceKernelGetProcessTimeWide() - began;
    return atomic_load_explicit(&over, memory_order_acquire);
}

static void finish(void)
{
    if (!atomic_load_explicit(&over, memory_order_acquire)) {
        fprintf(report_log, "movie_start_wait=begin at_us=%" PRIu64 "\n", sceKernelGetSystemTimeWide() - began_us);
        fflush(report_log);  // the game may wait here for minutes; if it is closed meanwhile, the report says why it ends here
    }
    if (wait_for_films(SILENT_STEPS)) {
        join();
        report("over");
        ran_us += sceKernelGetProcessTimeWide() - process_us;
        state = HOLDS;
        held_us = 0;
        looked_us = sceKernelGetProcessTimeWide();
    } else {
        abandon();
        report("abandoned");
        uncover(false);
    }
    fflush(report_log);
}

bool movie_start_poll(void)
{
    if (state == RUNS && atomic_load_explicit(&over, memory_order_acquire)) {
        finish();
        uncover(true);
    } else if (state == HOLDS) {
        // The menu should come within a second or so. Whatever happens, never leave the game dark and silent.
        const uint64_t now = sceKernelGetProcessTimeWide(), step = now - looked_us;
        looked_us = now;
        held_us += step < HOLD_STEP_US ? step : HOLD_STEP_US;  // standby does not count
        if (held_us > HOLD_US) uncover(true);
    }
    return repaint;
}

void movie_start_repainted(void) { repaint = false; }

// Later scenes also come from CPU2 (view_method in gog_start.c). Then the state is DONE for good, and nothing is written here.
void movie_start_before_scene(void)
{
    if (state == RUNS && render_thread_producer()) finish();
    if (repaint) repaint = false;
}

void movie_start_before_present(void)
{
    if (state == RUNS) finish();
    if (state == HOLDS) uncover(false);
}

MovieStartFilm movie_start_take(const char *name)
{
    if (state == OFF) return MOVIE_START_UNKNOWN;
    if (state == RUNS) finish();
    unsigned i = 0;
    while (i < FILMS && (strcasecmp(name, names[i]) || (taken & 1u << i))) ++i;
    if (i == FILMS) {
        if (state == HOLDS) uncover(false);
        return MOVIE_START_UNKNOWN;
    }
    taken |= 1u << i;
    // The menu comes next. A button that is still down from skipping does not choose there (win32_input_menu_shown).
    if (i == FILMS - 1 && state == HOLDS) uncover(false);
    return !lost && films[i].file > 0 && films[i].report.end != MOVIE_NOT_OPENED ? MOVIE_START_SHOWN : MOVIE_START_NOT_SHOWN;
}

uint64_t movie_start_us(void) { return ran_us + (state == RUNS ? sceKernelGetProcessTimeWide() - process_us : 0); }

void movie_start_close(void)
{
    if (state == RUNS) {
        atomic_store_explicit(&stop, true, memory_order_release);
        if (wait_for_films(CLOSE_STEPS)) join();
        else abandon();
        report(lost ? "abandoned_at_close" : "closed");
    }
    if (state != OFF) uncover(false);
}

bool movie_start_next_batch(int ready, bool target_open)
{
    static unsigned failures;  // in a row; a single one may be an old error of another drawing
    unsigned errors = 0;
    while (atomic_load_explicit(&showing, memory_order_acquire)) {
        unsigned now = atomic_load_explicit(&slots, memory_order_relaxed);
        if (!target_open && (now & READY)
            && atomic_compare_exchange_strong_explicit(&slots, &now, (now & READY) << 2, memory_order_acquire, memory_order_relaxed)) {
            const unsigned pick = (now & READY) - 1;
            if (vita_graphics_present(screen, NULL, pictures[pick].pixels, pictures[pick].width, pictures[pick].height)) {
                failures = 0;
                atomic_fetch_add_explicit(&seen, 1, memory_order_relaxed);
            } else if (++failures == MOST_FAILURES) {
                atomic_store_explicit(&refused, true, memory_order_relaxed);
            }
            atomic_fetch_and_explicit(&slots, READY, memory_order_release);
        }
        SceUInt wait = PICTURE_WAIT_US;
        const int result = sceKernelWaitSema(ready, 1, &wait);
        if (result >= 0) return true;
        errors = (unsigned)result == SCE_KERNEL_ERROR_WAIT_TIMEOUT ? 0 : errors + 1;
        if (errors > MOST_ERRORS) break;  // unexpected: rather no pictures than no render thread
    }
    return sceKernelWaitSema(ready, 1, NULL) >= 0;
}

bool movie_start_covers_game(void)
{
    if (!atomic_load_explicit(&cover, memory_order_acquire)) return false;
    atomic_store_explicit(&missed, true, memory_order_relaxed);
    return true;
}
