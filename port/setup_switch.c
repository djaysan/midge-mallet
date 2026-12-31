/*
 * setup_switch.c: the first launch on the Switch. The game's data is made once from the player's own ROM, which is looked for
 * on the card; the ROM of each other language that is there adds it, then or later. The work is the author's, the same as on
 * the other systems (secretofmana/native/som/setup): this is his host_setup(), and the pages are pages_switch.c's.
 */
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <switch.h>

#include "app.h"
#include "setup.h"

#define HOME "/switch/" APP_ID          /* without "sdmc:", which files.c would take for a folder that is to be made */
#define PAGE_LEAVE BIT(63)
#define WHERE_TEXT "Put it on the SD card, in " HOME " or in /roms."
#define ASK_TEXT "The game's data is copyrighted, so it is not included. It is made once from the ROM of your own cartridge (.sfc or " \
                 ".smc). " WHERE_TEXT
#define DONE_TEXT "Your ROM is no longer needed, for playing or for updates. You can remove it from the card."
#define MORE_TEXT "The ROMs of the Japanese, French (Rev 1) and German versions each add their language, and the Japanese one the " \
                  "pictures that the US version changed. Add Language in the port menu, on the title screen, looks for them."

/* pages_switch.c */
void page_show(const char *title, const char *text, const char *keys, const char *says, double done);
u64 page_pressed(void);
u64 page_wait(u64 keys);

/* ---- where things are: the saves are the engine's (host_switch.c), the data is beside them ---- */
const char *setup_beside(void) { return NULL; }
const char *setup_home(void) { return HOME; }
int setup_old_saves(int i, char *out, size_t n) { (void)i, (void)out, (void)n; return 0; }
void setup_use_saves(const char *dir) { (void)dir; }

/* ---- the player's files on the card ---- */
enum { ROM_BYTES = 2 << 20, COPIER_BYTES = 512, DEEP = 2 };
static char rom[SETUP_ROMS][SETUP_LONG];
static char other[SETUP_LONG], other_note[256];         /* in the game's own folder, and none of them */

typedef struct Folder { const char *path; int deep; } Folder;

static void look_at(void *in, const char *name)
{
    const Folder *f = in;
    char path[SETUP_LONG];
    const char *end = strrchr(name, '.');
    uint64_t size;
    setup_check c;
    int i;

    if (name[0] == '.')                 /* "._name": what a Mac leaves beside each file it copies */
        return;
    setup_join(path, sizeof path, f->path, name);
    if (setup_is_dir(path)) {
        Folder inner = { path, f->deep - 1 };
        if (f->deep > 0)
            setup_each(path, look_at, &inner);
        return;
    }
    if (!end || (strcasecmp(end, ".sfc") && strcasecmp(end, ".smc") && strcasecmp(end, ".zip")))
        return;
    size = setup_file_size(path);
    if (size == ROM_BYTES || size == ROM_BYTES + COPIER_BYTES)
        for (i = 0; i < SETUP_ROMS; i++) {
            if (setup_check_rom(i, path, &c)) {
                snprintf(rom[i], sizeof rom[i], "%s", path);
                return;
            }
            if (size == ROM_BYTES && strcmp(c.md5, setup_roms[SETUP_US].md5) && strcmp(c.md5, setup_roms[SETUP_JP].md5)
                && strcmp(c.md5, setup_roms[SETUP_FR].md5) && strcmp(c.md5, setup_roms[SETUP_DE].md5))
                break;                  /* another game: it need not be read again */
        }
    if (!strcmp(f->path, HOME)) {
        setup_check_rom(SETUP_US, path, &c);
        snprintf(other, sizeof other, "%s", name);
        snprintf(other_note, sizeof other_note, "%s", c.note);
    }
}

static void look(void)
{
    Folder home = { HOME, 0 }, roms = { "/roms", DEEP };

    memset(rom, 0, sizeof rom);
    other[0] = 0;
    page_show("*" APP_NAME "*", "Looking for your ROM on the card.", "", "HELLO!", -1);
    setup_each(HOME, look_at, &home);
    setup_each("/roms", look_at, &roms);
}

/* "+ English" and so on, for those that are there or can be added now */
static size_t say_languages(char *say, size_t n)
{
    static const char *const adds[SETUP_ROMS] = { "English", "Japanese, and the original pictures", "French", "German" };
    size_t at = 0;
    int i;

    say[0] = 0;
    for (i = 0; i < SETUP_ROMS; i++)
        at += (size_t)snprintf(say + at, n - at, "%s %s%s\n", setup_have(i) || rom[i][0] ? "+" : "-", adds[i],
                               setup_have(i) ? "" : rom[i][0] ? ": found" : i ? ": not found (not needed)" : ": not found yet");
    return at;
}

/* false: the player leaves */
static bool find_rom(void)
{
    static char say[3072], languages[512];
    size_t n;

    for (;;) {
        look();
        if (rom[SETUP_US][0])
            return true;
        say_languages(languages, sizeof languages);
        n = (size_t)snprintf(say, sizeof say, ASK_TEXT "\n\n%s", languages);
        if (other[0])
            snprintf(say + n, sizeof say - n, "\n%s: %s", other, other_note);
        page_show("Your *copy* of the game", say, "A:Look again|+:Leave", "GOT A ROM?", -1);
        if (page_wait(HidNpadButton_A | HidNpadButton_Plus) != HidNpadButton_A)
            return false;
    }
}

/* ---- the work, on a core of its own ---- */
static struct {
    int why;
    bool ok, left;                      /* left: closed from the HOME Menu */
    volatile bool over;
    volatile int cancel;
    volatile double done;
    const char *volatile status;
    char error[1024];
} job;

static void progress(void *unused, double done, const char *status)
{
    (void)unused;
    job.done = done;
    if (status)
        job.status = status;
}

static void work_main(void *unused)
{
    const char *files[SETUP_ROMS];
    int i;

    (void)unused;
    for (i = 0; i < SETUP_ROMS; i++)
        files[i] = rom[i][0] ? rom[i] : NULL;
    job.ok = setup_work(job.why, files, progress, NULL, &job.cancel, job.error, sizeof job.error);
    job.over = true;
}

static bool work(int why)
{
    static char say[256];
    const char *title = why == SETUP_ADD ? "*Adding* to your game" : why == SETUP_ASK ? "Setting up *" APP_NAME "*" : "Updating *" APP_NAME "*";
    u64 from = armGetSystemTick();
    Thread t;

    memset(&job, 0, sizeof job);
    job.why = why;
    job.status = "";
    if (R_FAILED(threadCreate(&t, work_main, NULL, NULL, SETUP_STACK, 0x2C, 1)) || R_FAILED(threadStart(&t))) {
        snprintf(job.error, sizeof job.error, "There is not enough memory. Start the game from its icon on the HOME Menu.");
        return false;
    }
    appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    while (!job.over) {
        snprintf(say, sizeof say, "%s.\nThis is done once.", job.status);
        page_show(title, say, "", "COOKING!", job.done);
        if (page_pressed() & PAGE_LEAVE) {
            job.left = true;
            job.cancel = 1;
        }
        svcSleepThread(4000000);
    }
    threadWaitForExit(&t);
    threadClose(&t);
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    fprintf(stderr, "setup: %s after %u ms%s%s\n", job.ok ? "done" : "not done",
            (unsigned)(armTicksToNs(armGetSystemTick() - from) / 1000000), job.ok ? "" : ": ", job.ok ? "" : job.error);
    return job.ok;
}

/* The player chose Add Language in the port menu. Whatever goes wrong, the game is as it was. false: the player leaves */
static bool add_languages(void)
{
    static char say[3072], languages[512];
    bool found;
    u64 key;
    int i;

    for (;;) {
        look();
        for (found = false, i = 0; i < SETUP_ROMS; i++) {
            if (setup_have(i))
                rom[i][0] = 0;
            found |= rom[i][0] != 0;
        }
        say_languages(languages, sizeof languages);
        snprintf(say, sizeof say, "Each language comes from the ROM of its own cartridge (.sfc or .smc), in " HOME " or in /roms.\n\n%s", languages);
        page_show("*Add* a language", say, found ? "A:Add|+:Not now" : "A:Look again|+:Play", found ? "OOH!" : "GOT MORE?", -1);
        key = page_wait(HidNpadButton_A | HidNpadButton_Plus);
        if (key & PAGE_LEAVE)
            return false;
        if (key & HidNpadButton_Plus)
            return true;
        if (!found)
            continue;
        if (work(SETUP_ADD)) {
            page_show("*Added* to your game", "The ROMs are no longer needed. Language in the port menu changes the language at any time.",
                      "A:Play", "LET'S GO!", -1);
            return !(page_wait(HidNpadButton_A) & PAGE_LEAVE);
        }
        if (job.left)
            return false;
        snprintf(say, sizeof say, "%s\n\nThe game you have is as it was, and so are your saved games.", job.error);
        page_show("That did *not work*", say, "A:Go on", "OOPS!", -1);
        if (page_wait(HidNpadButton_A) & PAGE_LEAVE)
            return false;
    }
}

/* 1: play; 0: the player leaves */
int host_setup(int why)
{
    if (why == SETUP_ADD)
        return add_languages();
    for (;;) {
        if (why == SETUP_ASK && !find_rom())
            return 0;
        if (work(why))
            break;
        if (job.left)
            return 0;
        page_show("The setup did *not finish*", job.error, "A:Try again|+:Leave", "OOPS!", -1);
        if (page_wait(HidNpadButton_A | HidNpadButton_Plus) != HidNpadButton_A)
            return 0;
    }
    if (why != SETUP_ASK)
        return 1;
    page_show(APP_NAME " is *ready*", DONE_TEXT "\n\n" MORE_TEXT, "A:Play", "LET'S GO!", -1);
    return !(page_wait(HidNpadButton_A) & PAGE_LEAVE);
}
