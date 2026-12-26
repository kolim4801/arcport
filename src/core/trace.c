/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "core/trace.h"
#include <inttypes.h>
#include <string.h>

int arc_trace_open(arc_trace *t, const char *path)
{
    t->f = NULL;
    t->owned = 0;
    if (path && strcmp(path, "-") == 0) {
        t->f = stdout;
    } else if (path) {
        t->f = fopen(path, "wb"); /* binary mode: never translate LF */
        t->owned = (t->f != NULL);
    }
    if (!t->f) return -1;
    fputs("tick,sim_ms,event,value\n", t->f);
    return 0;
}

void arc_trace_event(arc_trace *t, uint64_t tick, uint64_t sim_ms,
                     const char *event, int64_t value)
{
    if (!t->f) return;
    fprintf(t->f, "%" PRIu64 ",%" PRIu64 ",%s,%" PRId64 "\n",
            tick, sim_ms, event, value);
}

int arc_trace_close(arc_trace *t)
{
    int rc = 0;
    if (!t->f) return -1;
    if (fflush(t->f) != 0 || ferror(t->f)) rc = -1;
    if (t->owned) {
        if (fclose(t->f) != 0) rc = -1;
    }
    t->f = NULL;
    t->owned = 0;
    return rc;
}
