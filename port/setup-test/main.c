/* The first launch without a Switch (test-setup.sh): the pages are printed, the keys come from the command line, a letter each:
 * A, + or H (closed from the HOME Menu); with none left the test has failed. Ends with 0 when the game would start */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <switch.h>
#include "setup.h"
#include "system/language.h"

static const char *keys;
static char last[4096];

void page_show(const char *title, const char *text, const char *k, const char *says, double done)
{
    if (done >= 0 || !strcmp(last, text))
        return;
    snprintf(last, sizeof last, "%s", text);
    printf("[%s] %s {%s} (%s)\n", title, text, k, says);
}
u64 page_pressed(void) { return *keys == 'h' ? BIT(63) : 0; }     /* h: closed while it works */
u64 page_wait(u64 want)
{
    const char k = *keys ? *keys++ : 0;
    const u64 key = k == 'A' ? HidNpadButton_A : k == '+' ? HidNpadButton_Plus : k == 'H' ? BIT(63) : 0;
    if (!key || (key != BIT(63) && !(key & want))) { printf("TEST: key '%c' does not fit the page\n", k ? k : '-'); exit(9); }
    return key;
}
int main(int argc, char **argv)
{
    keys = argc > 1 ? argv[1] : "";
    if (argc > 2)
        setup_more_wanted(0);
    if (!setup_first_launch()) { printf("-> not started\n"); return 1; }
    printf("-> the game starts\n");
    return *keys && *keys != 'h' ? 8 : 0;
}
