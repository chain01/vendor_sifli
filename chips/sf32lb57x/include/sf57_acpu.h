/* SPDX-License-Identifier: Apache-2.0 */
#ifndef SF57_ACPU_H
#define SF57_ACPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Raw NuttX RPMsg clients bind to "acpu" with rpmsg_register_callback()
 * and use RPMSG_ADDR_ANY locally. Fixed endpoints need no name service.
 * The load endpoint computes CRC32 over 256 concatenated copies of the
 * payload and returns its CRC and measured ACPU cycles, both little-endian.
 */

#define SF57_ACPU_NAME       "acpu"
#define SF57_ACPU_ECHO       61u
#define SF57_ACPU_CRC32      62u
#define SF57_ACPU_LOAD       64u
#define SF57_ACPU_REPEAT     256u
#define SF57_ACPU_MAX_DATA   320u

struct sf57_acpu_load_s
{
  uint32_t crc;
  uint32_t cycles;
};

struct sf57_acpu_status_s
{
  uint32_t vtor;
  uint32_t cpuid;
  uint32_t tx;
  uint32_t accepted;
  uint32_t irqs_a;
  uint32_t irqs_h;
  uint32_t fault;
  uint32_t boots;
  uint32_t timeouts;
  bool running;
};

/* /dev/rpmsg/acpu is registered while the worker runs. Fixed remote
 * endpoint 61 echoes binary frames, 62 returns a little-endian CRC32.
 * Transfer up to 320 bytes per request. Address 60 is reserved on HCPU.
 * Call these synchronous helpers from task context outside RPMsg callbacks.
 */

int sf57_acpu_start(void);
int sf57_acpu_stop(void);
int sf57_acpu_status(struct sf57_acpu_status_s *status);
int sf57_acpu_ping(uint32_t token);
int sf57_acpu_crc32(const void *data, size_t len, uint32_t *crc);

/* Induce a real remote stall. A verified timeout leaves the core stopped. */

int sf57_acpu_timeout_test(void);

#endif
