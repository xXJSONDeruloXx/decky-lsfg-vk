// SPDX-License-Identifier: GPL-3.0-or-later
// Run as a child of probe --launch inside Steam Runtime 4.
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>

int fg_open(unsigned, unsigned, unsigned, unsigned);
int fg_ready(void);
int fg_batch(const void *, int, int);
void fg_output(void *, int, int);
void fg_close(void);

static int run(unsigned fw, unsigned fh) {
    const unsigned w = 1920, h = 1080;
    unsigned char *image = malloc(w * h * 4);
    if (!image || !getenv("DECKY_FG_SOCKET") || !fg_open(w, h, fw, fh)) return 1;
    int ready = 0, generated = 0;
    for (unsigned i = 0; !ready && i < 600; ++i) {
        ready = fg_ready();
        if (!ready) usleep(25000);
    }
    if (ready == 1) {
        for (unsigned n = 0; n < 9; ++n) {
            memset(image, 0x50, w * h * 4);
            for (unsigned y = 200; y < 400; ++y)
                memset(image + (y * w + 100 + n * 8) * 4, 0xd0, 200 * 4);
            // Exercise the history-only post used after a missed input.
            int want = n < 2 ? 1 : n == 5 ? 0 : 1 + (n - 2 - (n > 5)) % 3;
            int rc = fg_batch(image, 1, want);
            if (rc < 0 || (n >= 2 && rc != want)) break;
            unsigned previous = 0;
            for (int j = 0; j < rc; ++j) {
                fg_output(image, 1, j);
                unsigned sum = 0;
                for (unsigned x = 80; x < 200; ++x) sum += image[(300*w+x)*4];
                printf("%dx output %d left edge sum %u\n", want+1, j+1, sum);
                if (n>=2 && image[(300*w+200)*4] > image[0] && (!j || previous > sum)) ++generated;
                previous = sum;
            }
            usleep(200000);
        }
    }
    fg_close();
    free(image);
    printf("Verified %d interpolated frames in the runtime\n", generated);
    return generated == 12 ? 0 : 2;
}


int main(void) {
    int is4 = getenv("DECKY_FG_MODEL") && !strcmp(getenv("DECKY_FG_MODEL"), "4");
    int rc = is4 ? run(768, 432) : run(1920, 1080);
    if (rc) return rc;
    usleep(1000000);
    return is4 ? run(480, 270) : run(1440, 810);
}
