/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SF57_TFBENCH_H
#define SF57_TFBENCH_H

#include <stdbool.h>
#include <stdint.h>

/* All commands run under tfctl's command mutex. */
bool tfctl_unchanged(uint32_t generation);
int tfctl_mount(void);
int tfbench_run(int argc, char **argv, uint32_t generation);

#endif
