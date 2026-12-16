/* SPDX-License-Identifier: MIT */
/* PC tests for the goggles menu and HUD. argv[1] names the suite. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;
#define CHECK(x) do { checks++; if (!(x)) { failures++; printf("line %d: %s\n", __LINE__, #x); } } while (0)

#ifdef _WIN32
/* Windows has no replacing rename(), and text mode would add CRs. */
#include <fcntl.h>
#define O_NOFOLLOW 0
#define O_CLOEXEC _O_BINARY
static int test_rename(const char *from, const char *to) { remove(to); return (rename)(from, to); }
#define rename(a, b) test_rename(a, b)
#endif
#include "n3_conf.h"

static const char CONF[] = "ui_test.conf";
static void conf_put(const char *text)
{
    remove(CONF);
    if (!text) return;
    FILE *f = fopen(CONF, "wb");
    fwrite(text, 1, strlen(text), f);
    fclose(f);
}
static const char *conf_text(void)
{
    static char buf[8192];
    FILE *f = fopen(CONF, "rb");
    size_t n = f ? fread(buf, 1, sizeof buf - 1, f) : 0;
    if (f) fclose(f);
    buf[n] = 0;
    return buf;
}
static void suite_conf(void)
{
    conf_put("conf_v=2\nosd=1\nfuture=9\n");
    CHECK(conf_set_int(CONF, "osd", 0));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=0\nfuture=9\n"));
    CHECK(conf_set_int(CONF, "dvr_mode", 2)); /* key absent: added at the end */
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=0\nfuture=9\ndvr_mode=2\n"));
    conf_put("conf_v=2\nosd=1"); /* last line without a line end */
    CHECK(conf_set_int(CONF, "aspect169", 1));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=1\naspect169=1\n"));
    CHECK(conf_set_int(CONF, "osd", 12));
    CHECK(!strcmp(conf_text(), "conf_v=2\nosd=12\naspect169=1\n"));
    conf_put("xosd=5\nosdx=6\n"); /* only the whole key counts */
    CHECK(conf_get_int(CONF, "osd", 7) == 7);
    CHECK(conf_set_int(CONF, "osd", 1));
    CHECK(!strcmp(conf_text(), "xosd=5\nosdx=6\nosd=1\n"));
    conf_put(NULL);
    CHECK(conf_get_int(CONF, "osd", 1) == 1);
    CHECK(conf_set_int(CONF, "osd", 0) && !strcmp(conf_text(), "osd=0\n"));
    conf_put("");
    CHECK(conf_set_int(CONF, "osd", 0) && !strcmp(conf_text(), "osd=0\n"));
    conf_put("osd=abc\nband=R\n");
    CHECK(conf_get_int(CONF, "osd", 1) == 1);
    conf_put("osd=0\n");
    CHECK(conf_get_int(CONF, "osd", 1) == 0);
    /* Too big to be ours: the old file stays. */
    static char big[6000];
    memset(big, 'a', sizeof big - 1);
    conf_put(big);
    CHECK(!conf_set_int(CONF, "osd", 0));
    CHECK(!strcmp(conf_text(), big));
    conf_put(NULL);
}

int main(int argc, char **argv)
{
    const char *suite = argc > 1 ? argv[1] : "";
    if (!strcmp(suite, "conf")) suite_conf();
    printf("%s: %d checks, %d failed\n", suite, checks, failures);
    return !checks || failures;
}
