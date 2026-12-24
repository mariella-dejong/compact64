// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the settings reader (c64set.h) and the card-detect debounce
// (c64sd_detect.h).

#include <string.h>

#include "c64sd_detect.h"
#include "c64set.h"
#include "check.h"

static c64set_video_t video(const char *text, c64set_video_source_t *src) {
    return c64set_video(text, text ? strlen(text) : 0, src);
}

static void test_video(void) {
    c64set_video_source_t src;
    CHECK_EQ(video(NULL, &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    CHECK_EQ(video("", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    CHECK_EQ(video("# nothing here\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    CHECK_EQ(video("video = NTSC\n", &src), C64SET_NTSC);
    CHECK_EQ(src, C64SET_VIDEO_SET);
    CHECK_EQ(video("video=pal", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_SET);
    CHECK_EQ(video("  VIDEO\t=\tNtsc  \r\n", &src), C64SET_NTSC);
    CHECK_EQ(video("\xef\xbb\xbfvideo = ntsc\r\n", &src), C64SET_NTSC);  // byte order mark, CR LF
    CHECK_EQ(video("video = NTSC\nvideo = PAL\n", &src), C64SET_PAL);    // the last one counts
    CHECK_EQ(video("# video = NTSC\n; video = NTSC\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    // Wrong values: PAL, and reported.
    CHECK_EQ(video("video = SECAM\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_INVALID);
    CHECK_EQ(video("video =\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_INVALID);
    CHECK_EQ(video("video = NTSC NTSC NTSC\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_INVALID);
    CHECK_EQ(video("video = PALX\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_INVALID);
    // A similar key is not the key.
    CHECK_EQ(video("videos = NTSC\nvide = NTSC\n", &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    CHECK(!strcmp(c64set_video_name(C64SET_NTSC), "NTSC"));
    CHECK(!strcmp(c64set_video_name(C64SET_PAL), "PAL"));
}

static void test_find(void) {
    char v[16];
    c64set_check_t chk;
    const char *t = "a = 1\nthis line is wrong\n\nb=  two words  \nalso wrong\nlong = 0123456789abcdefXYZ\n";
    CHECK_EQ(c64set_find(t, strlen(t), "b", v, sizeof(v), &chk), C64SET_OK);
    CHECK(!strcmp(v, "two words"));
    CHECK_EQ(chk.bad_lines, 2);
    CHECK_EQ(chk.first_bad, 2);
    CHECK_EQ(c64set_find(t, strlen(t), "A", v, sizeof(v), NULL), C64SET_OK);
    CHECK(!strcmp(v, "1"));
    CHECK_EQ(c64set_find(t, strlen(t), "long", v, sizeof(v), NULL), C64SET_TOO_LONG);
    CHECK_EQ(c64set_find(t, strlen(t), "c", v, sizeof(v), NULL), C64SET_NOT_FOUND);
    // No final newline, and text that stops in the middle (len shorter than the string).
    CHECK_EQ(c64set_find("k = abc", 7, "k", v, sizeof(v), NULL), C64SET_OK);
    CHECK(!strcmp(v, "abc"));
    CHECK_EQ(c64set_find("k = abcdef", 6, "k", v, sizeof(v), NULL), C64SET_OK);
    CHECK(!strcmp(v, "ab"));
    // A NUL in the text does not end it early or crash.
    const char nul[] = "x = 1\0\nk = 2\n";
    CHECK_EQ(c64set_find(nul, sizeof(nul) - 1, "k", v, sizeof(v), NULL), C64SET_OK);
}

static void test_detect(void) {
    c64sd_detect_t d;
    c64sd_detect_init(&d, 50);
    // Card in at power-up: reported at once.
    CHECK_EQ(c64sd_detect_update(&d, true, 1000), C64SD_DETECT_INSERTED);
    CHECK_EQ(c64sd_detect_update(&d, true, 1001), C64SD_DETECT_NONE);
    // Bounces while it is pushed out: nothing until it stays out for 50 ms.
    uint32_t t = 2000;
    for (unsigned i = 0; i < 10; i++) {
        CHECK_EQ(c64sd_detect_update(&d, i & 1, t), C64SD_DETECT_NONE);
        t += 3;
    }
    CHECK_EQ(c64sd_detect_update(&d, false, t + 10), C64SD_DETECT_NONE);
    CHECK_EQ(c64sd_detect_update(&d, false, t + 49), C64SD_DETECT_NONE);
    CHECK_EQ(c64sd_detect_update(&d, false, t + 60), C64SD_DETECT_REMOVED);
    CHECK_EQ(c64sd_detect_update(&d, false, t + 200), C64SD_DETECT_NONE);
    CHECK(!d.present);
    // A short glitch is ignored.
    CHECK_EQ(c64sd_detect_update(&d, true, 3000), C64SD_DETECT_NONE);
    CHECK_EQ(c64sd_detect_update(&d, false, 3010), C64SD_DETECT_NONE);
    CHECK_EQ(c64sd_detect_update(&d, false, 3100), C64SD_DETECT_NONE);
    // Across the wrap of the millisecond counter.
    CHECK_EQ(c64sd_detect_update(&d, true, 0xfffffff0u), C64SD_DETECT_NONE);
    CHECK_EQ(c64sd_detect_update(&d, true, 0x30u), C64SD_DETECT_INSERTED);
    // No card at power-up: no event.
    c64sd_detect_init(&d, 50);
    CHECK_EQ(c64sd_detect_update(&d, false, 0), C64SD_DETECT_NONE);
}

int main(void) {
    test_video();
    test_find();
    test_detect();
    return check_report("test_set");
}
