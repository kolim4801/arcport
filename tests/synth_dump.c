/* SPDX-License-Identifier: GPL-3.0-or-later */
/* synth_dump: materialise the shared synthetic install fixture (B-103) on disk.
 *
 * Thin CLI wrapper around tests/synthetic_install.h so shell gates can build
 * the exact fixture the ctest suites use (B-119): tools/cross-determinism.sh
 * --mode realmap dumps it once into its scratch dir and then replays the same
 * --input-script against it with the x86_64 and the aarch64 (qemu) arcport.
 * Prints no paths or game names (LEGAL.md §3/§4); it is a test-support tool,
 * not shipped and not part of the arcport binary.
 */
#include <stdio.h>

#include "synthetic_install.h"

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: synth_dump <target-dir>\n");
        return 2;
    }
    if (build_synthetic_install(argv[1]) != 0) {
        fprintf(stderr, "synth_dump: fixture build failed\n");
        return 1;
    }
    return 0;
}
