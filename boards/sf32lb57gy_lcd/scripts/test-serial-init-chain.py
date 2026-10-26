#!/usr/bin/env python3
# ##############################################################################
# vendor/sifli/boards/sf32lb57gy_lcd/scripts/test-serial-init-chain.py
#
# Host-side failure-injection test for the console initialization chain
# (review issue R1 follow-up, round 3).
#
# The C harness is generated from the *actual* function bodies in
# chips/sf32/sf32_serial.c: the script extracts sf32_console_init(),
# arm_earlyserialinit() and arm_serialinit() by brace matching, so a hand
# maintained copy cannot drift from the shipped code.  If a function cannot be
# found the test fails instead of silently testing nothing.
#
# Scenarios (each runs in its own process so a crash cannot hide the others):
#   normal            - full chain succeeds, console registered
#   badptr            - priv is a non-NULL foreign pointer: must not deref
#   badstate          - priv valid but base/clock wrong
#   pinmux-fail       - pinmux fails every time
#   setup-fail        - USART setup fails every time
#   pinmux-retry      - pinmux fails early, succeeds on the retry: the retry
#                       must call pinmux again (full chain, not a bare setup)
#
# Usage: test-serial-init-chain.py [--keep] [--source PATH]
#
# --source points the extractor at a different sf32_serial.c.  It exists so the
# test can be run against the *old* (defective) code as a negative control: a
# test that only ever passes proves nothing.  See the R1 section of
# docs/validation/M1D.md for the recorded negative-control result.
#
# Exit: 0 when every scenario matches its expectation.
# ##############################################################################

import os
import re
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SRC = os.path.normpath(os.path.join(HERE, "..", "..", "..",
                                            "chips", "sf32", "sf32_serial.c"))
SRC = DEFAULT_SRC


def extract_function(text, signature):
    """Return the full text of a function, from its signature to the matching
    closing brace."""
    start = text.find(signature)
    if start < 0:
        raise SystemExit("FAIL: cannot find %r in %s" % (signature, SRC))
    brace = text.find("{", start)
    if brace < 0:
        raise SystemExit("FAIL: no body for %r" % signature)
    depth = 0
    for i in range(brace, len(text)):
        if text[i] == "{":
            depth += 1
        elif text[i] == "}":
            depth -= 1
            if depth == 0:
                return text[start:i + 1]
    raise SystemExit("FAIL: unbalanced braces for %r" % signature)


def build_harness(path):
    src = open(SRC, encoding="utf-8").read()

    console_init = extract_function(src, "static int sf32_console_init(void)")
    early = extract_function(src, "void arm_earlyserialinit(void)")
    serial = extract_function(src, "void arm_serialinit(void)")

    prelude = r"""
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- minimal stand-ins for the NuttX / driver environment ------------- */

#define OK 0
#define CONFIG_SF32_EARLY_DEBUG 0
#define LOG_WARNING 4
#define USE_EARLYSERIALINIT 1
#define HAVE_SERIAL_CONSOLE 1

#define SF32LB57_USART1_BASE 0x50084000u
#define BOARD_CONSOLE_CLOCK  48000000u

struct sf32_usart_s
{
  unsigned int base;
  unsigned int clock;
  unsigned int baud;
};

struct uart_dev_s
{
  void *priv;
};

static struct sf32_usart_s g_usart1_priv =
{
  SF32LB57_USART1_BASE, BOARD_CONSOLE_CLOCK, 1000000u
};

static struct uart_dev_s g_usart1_dev = { &g_usart1_priv };
#define CONSOLE_DEV g_usart1_dev
#define TTYS0_DEV   g_usart1_dev
#define SF32_USART1 (&g_usart1_priv)

static bool g_usart1_early_ok;
static char scenario[64];

/* ---- injectable behaviour -------------------------------------------- */

static int  g_pinmux_fail_times;
static int  g_pinmux_calls;
static int  g_setup_fail_times;
static int  g_setup_calls;
static int  g_registered;
static int  g_panicked;

static int sf32_pinmux_console_init(void)
{
  g_pinmux_calls++;
  if (g_pinmux_fail_times != 0)
    {
      g_pinmux_fail_times--;
      return -EIO;
    }
  return OK;
}

static int sf32_setup(struct uart_dev_s *dev)
{
  struct sf32_usart_s *priv = (struct sf32_usart_s *)dev->priv;

  /* Keep the real setup's first access: this is what crashes when priv is a
   * foreign pointer and the identity check was skipped.
   */

  g_setup_calls++;
  if (priv->clock == 0u)
    {
      return -EINVAL;
    }
  if (g_setup_fail_times != 0)
    {
      g_setup_fail_times--;
      return -EINVAL;
    }
  return OK;
}

static void arm_lowputs(const char *s) { (void)s; }
static void syslog(int p, const char *f, ...) { (void)p; (void)f; }
static void _err(const char *f, ...) { (void)f; }
static void PANIC(void) { g_panicked = 1; }
static void uart_register(const char *path, struct uart_dev_s *dev)
{
  (void)path; (void)dev; g_registered++;
}

/* ---- extracted real code --------------------------------------------- */

"""

    epilogue = r"""

int main(int argc, char **argv)
{
  if (argc < 2)
    {
      fprintf(stderr, "usage: %s <scenario>\n", argv[0]);
      return 2;
    }

  snprintf(scenario, sizeof(scenario), "%s", argv[1]);

  if (strcmp(scenario, "normal") == 0)
    {
      /* nothing injected */
    }
  else if (strcmp(scenario, "badptr") == 0)
    {
      CONSOLE_DEV.priv = (void *)1;      /* foreign, non-NULL */
    }
  else if (strcmp(scenario, "badstate") == 0)
    {
      g_usart1_priv.base = 0xdead0000u;
    }
  else if (strcmp(scenario, "pinmux-fail") == 0)
    {
      g_pinmux_fail_times = 99;
    }
  else if (strcmp(scenario, "setup-fail") == 0)
    {
      g_setup_fail_times = 99;
    }
  else if (strcmp(scenario, "pinmux-retry") == 0)
    {
      g_pinmux_fail_times = 1;           /* fail early, succeed on retry */
    }
  else
    {
      fprintf(stderr, "unknown scenario %s\n", scenario);
      return 2;
    }

  arm_earlyserialinit();
  arm_serialinit();

  printf("scenario=%s registered=%d panicked=%d pinmux_calls=%d "
         "setup_calls=%d early_ok=%d\n",
         scenario, g_registered, g_panicked, g_pinmux_calls,
         g_setup_calls, (int)g_usart1_early_ok);
  return 0;
}
"""

    with open(path, "w", encoding="utf-8") as f:
        f.write(prelude + console_init + "\n\n" + early + "\n\n" + serial +
                "\n" + epilogue)


# Expectation table: registered, panicked, and minimum pinmux calls.
EXPECT = {
    "normal":        dict(registered=2, panicked=0, pinmux_min=1),
    "badptr":        dict(registered=0, panicked=1, pinmux_min=0),
    "badstate":      dict(registered=0, panicked=1, pinmux_min=0),
    "pinmux-fail":   dict(registered=0, panicked=1, pinmux_min=1),
    "setup-fail":    dict(registered=0, panicked=1, pinmux_min=1),
    # early failure + successful retry => pinmux must have been called twice
    "pinmux-retry":  dict(registered=2, panicked=0, pinmux_min=2),
}


def main():
    global SRC

    keep = "--keep" in sys.argv
    for i, arg in enumerate(sys.argv):
        if arg == "--source":
            SRC = os.path.abspath(sys.argv[i + 1])
        elif arg.startswith("--source="):
            SRC = os.path.abspath(arg.split("=", 1)[1])

    if not os.path.isfile(SRC):
        print("FAIL: source file does not exist: %s" % SRC)
        return 1

    tmpdir = tempfile.mkdtemp(prefix="sf32-init-chain-")
    harness = os.path.join(tmpdir, "harness.c")
    binary = os.path.join(tmpdir, "harness")

    build_harness(harness)

    cc = os.environ.get("CC", "cc")
    cmd = [cc, "-std=c99", "-O0", "-g", "-o", binary, harness]
    rc = subprocess.run(cmd, capture_output=True, text=True)
    if rc.returncode != 0:
        print("FAIL: harness does not compile")
        print(rc.stdout)
        print(rc.stderr)
        return 1

    print("source under test : %s" % SRC)
    print("harness           : %s" % harness)
    print()

    failures = 0
    for name, want in EXPECT.items():
        rc = subprocess.run([binary, name], capture_output=True, text=True,
                            timeout=20)
        out = (rc.stdout or "").strip()
        if rc.returncode != 0:
            print("FAIL  %-13s crashed (exit %d) - the chain dereferenced an"
                  " untrusted pointer?" % (name, rc.returncode))
            failures += 1
            continue

        fields = dict(re.findall(r"(\w+)=(-?\d+)", out))
        got = {k: int(v) for k, v in fields.items()}
        ok = (got["registered"] == want["registered"] and
              got["panicked"] == want["panicked"] and
              got["pinmux_calls"] >= want["pinmux_min"])
        print("%s  %-13s registered=%d panicked=%d pinmux_calls=%d "
              "setup_calls=%d"
              % ("PASS" if ok else "FAIL", name, got["registered"],
                 got["panicked"], got["pinmux_calls"], got["setup_calls"]))
        if not ok:
            print("      expected: %s" % want)
            failures += 1

    print()
    print("RESULT: %s" % ("PASS" if failures == 0 else "FAIL"))
    if not keep and failures == 0:
        subprocess.run(["rm", "-rf", tmpdir])
    else:
        print("harness kept in %s" % tmpdir)
    return 0 if failures == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
