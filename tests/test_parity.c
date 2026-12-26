/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Unit tests for the parity-compare building blocks: metrics, CSV comparison,
 * and a PNG writer/reader round-trip. Uses generated data only (never a game
 * capture), per parity.md. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parity_metrics.h"
#include "parity_png.h"
#include "core/png.h"
#include "core/scene.h"

static int fails;
#define EXPECT(c) do { if (!(c)) { printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void write_csv(const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f) { fputs(text, f); fclose(f); }
}

int main(void)
{
    /* --- image metrics --- */
    int w = 16, h = 16;
    size_t n = (size_t)w * h * 4;
    unsigned char *a = malloc(n), *b = malloc(n);
    for (size_t i = 0; i < n; i += 4) {
        a[i] = b[i] = (unsigned char)(i & 0xff);
        a[i+1] = b[i+1] = 100; a[i+2] = b[i+2] = 150; a[i+3] = b[i+3] = 255;
    }
    arc_metrics m;
    EXPECT(arc_image_metrics(a, b, w, h, 2, &m) == 0);
    EXPECT(m.max_delta == 0 && m.pct_over == 0.0);
    EXPECT(m.ssim > 0.99999);

    /* Perturb one 8x8 window. */
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++)
            b[((size_t)y * w + x) * 4 + 1] = 200; /* +100 on green */
    EXPECT(arc_image_metrics(a, b, w, h, 2, &m) == 0);
    EXPECT(m.max_delta == 100);
    EXPECT(m.pct_over > 0.0 && m.pct_over <= 25.0 + 1e-9); /* 1 of 4 windows */
    EXPECT(m.ssim < 0.999);
    free(a); free(b);

    /* --- CSV compare --- */
    char msg[256];
    write_csv("pc_a.csv", "tick,sim_ms,event,value\n0,0,start,0\n1,10,tick,0\n");
    write_csv("pc_b.csv", "tick,sim_ms,event,value\n0,0,start,0\n1,10,tick,0\n");
    EXPECT(arc_csv_compare("pc_a.csv", "pc_b.csv", 17.0, msg, sizeof msg) == 0);

    write_csv("pc_c.csv", "tick,sim_ms,event,value\n0,0,start,0\n2,10,tick,0\n");
    EXPECT(arc_csv_compare("pc_a.csv", "pc_c.csv", 17.0, msg, sizeof msg) != 0); /* logic differs */

    /* Wall column within tolerance passes, beyond fails. */
    write_csv("pc_wa.csv", "tick,wall_ms,event\n0,100,x\n");
    write_csv("pc_wb.csv", "tick,wall_ms,event\n0,110,x\n");
    EXPECT(arc_csv_compare("pc_wa.csv", "pc_wb.csv", 17.0, msg, sizeof msg) == 0);
    EXPECT(arc_csv_compare("pc_wa.csv", "pc_wb.csv", 5.0, msg, sizeof msg) != 0);
    /* A non-numeric wall value must fail, not silently parse as 0. */
    write_csv("pc_wn.csv", "tick,wall_ms,event\n0,abc,x\n");
    EXPECT(arc_csv_compare("pc_wa.csv", "pc_wn.csv", 17.0, msg, sizeof msg) != 0);
    /* An embedded NUL must be rejected, not silently truncate the trace: pc_nul
     * has the same visible rows as pc_a but extra rows hidden past a NUL byte.
     * Reading it must fail (so it never spuriously "matches" the shorter file). */
    {
        const char head[] = "tick,sim_ms,event,value\n0,0,start,0\n1,10,tick,0\n";
        const char tail[] = "2,20,tick,0\n";
        FILE *f = fopen("pc_nul.csv", "wb");
        if (f) {
            fwrite(head, 1, sizeof head - 1, f);
            fputc('\0', f);
            fwrite(tail, 1, sizeof tail - 1, f);
            fclose(f);
        }
        EXPECT(arc_csv_compare("pc_a.csv", "pc_nul.csv", 17.0, msg, sizeof msg) != 0);
    }
    remove("pc_a.csv"); remove("pc_b.csv"); remove("pc_c.csv");
    remove("pc_wa.csv"); remove("pc_wb.csv"); remove("pc_wn.csv"); remove("pc_nul.csv");

    /* --- PNG writer (core, libc) + reader (tool, zlib) round-trip --- */
    int pw = 40, ph = 24;
    uint32_t *px = malloc((size_t)pw * ph * sizeof(uint32_t));
    arc_scene_render(px, pw, ph, 3);
    EXPECT(arc_png_write_argb("pc.png", px, pw, ph) == 0);
    arc_image img;
    const char *err = NULL;
    EXPECT(arc_png_read("pc.png", &img, &err) == 0);
    if (!err) {
        EXPECT(img.w == pw && img.h == ph);
        int mismatch = 0;
        for (size_t i = 0; i < (size_t)pw * ph; i++) {
            uint32_t p = px[i];
            if (img.rgba[i*4+0] != (unsigned char)(p >> 16) ||
                img.rgba[i*4+1] != (unsigned char)(p >> 8)  ||
                img.rgba[i*4+2] != (unsigned char)(p)       ||
                img.rgba[i*4+3] != (unsigned char)(p >> 24)) { mismatch = 1; break; }
        }
        EXPECT(mismatch == 0);
        arc_image_free(&img);
    } else {
        printf("FAIL png read: %s\n", err); fails++;
    }
    remove("pc.png");
    free(px);

    if (!fails) puts("parity: OK");
    return fails != 0;
}
