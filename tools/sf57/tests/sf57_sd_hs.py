"""Exercise NuttX SD initialization, CMD6 negotiation and fallback on a mock host."""
import os
from pathlib import Path
import re
import subprocess
import tempfile

nuttx = Path(__file__).resolve().parents[5] / "nuttx"
mmcsd = nuttx / "drivers/mmcsd"
source = (mmcsd / "mmcsd_sdio.c").read_text()


def header(path):
    return re.sub(r"^#\s*include.*$", "", path.read_text(), flags=re.M)


def function(name):
    return re.search(r"^static (?:inline )?(?:int|void) mmcsd_" + name +
                     r"\(.*?^}", source, re.M | re.S)[0]


preamble = r"""
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#define CONFIG_SCHED_WORKQUEUE 1
#define CONFIG_SCHED_HPWORK 1
#define CONFIG_SDIO_BLOCKSETUP 1
#define FAR
#define CODE
#define OK 0
#define DEBUGASSERT assert
#define finfo(...) ((void)0)
#define fwarn(...) ((void)0)
#define ferr(...) ((void)0)
#define MMCSD_CLK_DELAY 5000
#define MMCSD_BLOCK_RDATADELAY 100
#define MMCSD_SCR_DATADELAY 100
#define MMCSD_USLEEP(us) assert((us) == 5000)
#define mmcsd_decode_cid(priv,cid)
typedef int mutex_t;
typedef void (*worker_t)(void *);
"""

model = r"""
enum fault {
    NONE, SETUP, SEND, WAIT, RESPONSE, ILLEGAL, R1_LOCKED, CRC, TIMEOUT, EMPTY,
    NO_HS, REJECT, BUSY, RESERVED, CORRUPT
};
enum recovery {
    READY, REMOVED, CANCEL_FAIL, CMD_FAIL, WAIT_FAIL, RESP_FAIL,
    CARD_ERR, LOCKED, NOT_READY, WRONG_STATE
};
static struct {
    enum fault fault;
    enum recovery recovery;
    int at, attempts, cancels, recoveries, raises, lowers;
    bool wide, armed, version0, reject_width;
    unsigned blocklen, sd_spec, widths, ccc;
    uint32_t last;
    uint8_t *rx;
    enum sdio_clock_e rate;
} m;
static struct mmcsd_state_s card;

static bool fail(enum fault f) {
    return m.at == m.attempts && m.fault == f;
}
static sdio_statset_t status(struct sdio_dev_s *dev) {
    return m.recovery == REMOVED ? 0 : SDIO_STATUS_PRESENT;
}
static void widebus(struct sdio_dev_s *dev, bool enable) {
    m.wide = enable;
}
static void set_clock(struct sdio_dev_s *dev, enum sdio_clock_e rate) {
    assert(!m.rx && !m.armed);
    if (rate == CLOCK_SD_TRANSFER_4BIT_HS) {
        assert(m.wide && m.rate == CLOCK_SD_TRANSFER_4BIT && m.attempts == 2);
        m.raises++;
    } else if (m.rate == CLOCK_SD_TRANSFER_4BIT_HS) {
        assert(rate == CLOCK_SD_TRANSFER_4BIT && m.attempts == 3);
        m.lowers++;
    }
    m.rate = rate;
}
static void blocksetup(struct sdio_dev_s *dev, unsigned len, unsigned count) {
    assert(count == 1 && !m.rx && !m.armed);
    assert(len == 8 || len == 64 || len == 512);
    m.blocklen = len;
}
static void waitenable(struct sdio_dev_s *dev, sdio_eventset_t events,
                       uint32_t timeout) {
    assert(!m.armed && timeout == 100);
    assert(events == (SDIOWAIT_TRANSFERDONE | SDIOWAIT_TIMEOUT | SDIOWAIT_ERROR));
    m.armed = true;
}
static int recvsetup(struct sdio_dev_s *dev, uint8_t *buffer, size_t len) {
    assert(!m.rx && len == m.blocklen && !((uintptr_t)buffer & 3));
    m.rx = buffer;
    if (len == 8) return 0;
    assert(len == 64 && m.wide && m.attempts < 3);
    assert(m.rate == (m.attempts == 2 ? CLOCK_SD_TRANSFER_4BIT_HS
                                      : CLOCK_SD_TRANSFER_4BIT));
    m.attempts++;
    return fail(SETUP) ? -ENOMEM : 0;
}
static int sendcmd(struct sdio_dev_s *dev, uint32_t cmd, uint32_t arg) {
    m.last = cmd;
    switch (cmd) {
    case SD_CMD6:
        assert(m.rx && m.armed && m.blocklen == 64 && !fail(SETUP));
        assert(arg == (m.attempts == 2 ? 0x80fffff1u : 0x00fffff1u));
        return fail(SEND) ? -EIO : 0;
    case MMCSD_CMD13:
        assert(arg == 0x12340000 && !m.armed && !m.rx);
        if (m.attempts) {
            assert(m.rate == CLOCK_SD_TRANSFER_4BIT && m.blocklen == 512);
            m.recoveries++;
            if (m.recovery == CMD_FAIL) return -EBUSY;
        }
        break;
    case MMCSD_CMD16: assert(arg == 8); break;
    case SD_ACMD6: assert(arg == 2); break;
    case MMCSD_CMD2: case SD_CMD3: case MMCSD_CMD9: case MMCSD_CMD7S:
    case SD_CMD55: case SD_ACMD51: case SD_ACMD42: break;
    default: assert(0);
    }
    return 0;
}
static int waitresponse(struct sdio_dev_s *dev, uint32_t cmd) {
    assert(cmd == m.last);
    if (cmd == SD_CMD6 && fail(WAIT)) return -ETIMEDOUT;
    if (m.recoveries && m.recovery == WAIT_FAIL) return -ETIMEDOUT;
    return 0;
}
static int recv_r1(struct sdio_dev_s *dev, uint32_t cmd, uint32_t *r1) {
    assert(cmd == m.last);
    *r1 = MMCSD_R1_STATE_TRAN | MMCSD_R1_READYFORDATA;
    if (cmd == SD_ACMD6 && m.reject_width) return -EIO;
    if (cmd == SD_CMD6) {
        if (fail(RESPONSE)) return -EIO;
        if (fail(ILLEGAL)) *r1 |= MMCSD_R1_ILLEGALCOMMAND;
        if (fail(R1_LOCKED)) *r1 |= MMCSD_R1_CARDISLOCKED;
    } else if (cmd == MMCSD_CMD13) {
        if (!m.attempts) *r1 = MMCSD_R1_STATE_STBY;
        else switch (m.recovery) {
            case RESP_FAIL: return -EIO;
            case CARD_ERR: *r1 |= MMCSD_R1_ERROR; break;
            case LOCKED: *r1 |= MMCSD_R1_CARDISLOCKED; break;
            case NOT_READY: *r1 &= ~MMCSD_R1_READYFORDATA; break;
            case WRONG_STATE: *r1 = MMCSD_R1_STATE_DATA | MMCSD_R1_READYFORDATA; break;
            default: break;
        }
    }
    return 0;
}
static int recv_r2(struct sdio_dev_s *dev, uint32_t cmd, uint32_t *r2) {
    memset(r2, 0, 16);
    if (cmd == MMCSD_CMD9) r2[1] = (m.ccc << 20) | (9 << 16);
    return 0;
}
static int recv_r6(struct sdio_dev_s *dev, uint32_t cmd, uint32_t *r6) {
    *r6 = 0x12340000;
    return 0;
}
static sdio_eventset_t eventwait(struct sdio_dev_s *dev) {
    uint8_t *data = m.rx;
    assert(m.armed && data);
    memset(data, 0, m.blocklen);
    if (m.last == SD_ACMD51) {
        assert(m.blocklen == 8);
        data[0] = m.sd_spec;
        data[1] = m.widths;
    } else {
        assert(m.last == SD_CMD6 && m.blocklen == 64);
        if (fail(CRC)) return SDIOWAIT_TRANSFERDONE | SDIOWAIT_ERROR;
        if (fail(TIMEOUT)) return SDIOWAIT_TIMEOUT;
        if (fail(EMPTY)) return 0;
        data[13] = fail(NO_HS) ? 1 : 3;
        data[16] = fail(REJECT) ? 0x0f : 0x21;
        data[17] = fail(RESERVED) ? 2 : !m.version0;
        data[29] = fail(BUSY) || m.version0 ? 2 : 4;
        if (fail(CORRUPT)) memset(data, 0xff, 64);
    }
    m.armed = false;
    m.rx = NULL;
    return SDIOWAIT_TRANSFERDONE;
}
static int cancel(struct sdio_dev_s *dev) {
    assert(m.armed && m.rx);
    m.armed = false;
    m.rx = NULL;
    m.cancels++;
    return m.recovery == CANCEL_FAIL ? -EBUSY : 0;
}
static struct sdio_dev_s host = {
    .status = status, .widebus = widebus, .clock = set_clock,
    .blocksetup = blocksetup, .recvsetup = recvsetup, .cancel = cancel,
    .waitenable = waitenable, .eventwait = eventwait, .sendcmd = sendcmd,
    .waitresponse = waitresponse, .recv_r1 = recv_r1, .recv_r2 = recv_r2,
    .recv_r6 = recv_r6,
};
static void reset(void) {
    memset(&m, 0, sizeof(m));
    memset(&card, 0, sizeof(card));
    card.dev = &host;
    card.type = MMCSD_CARDTYPE_SDV2 | MMCSD_CARDTYPE_BLOCK;
    card.caps = SDIO_CAPS_4BIT | SDIO_CAPS_SD_HS_MODE;
    m.ccc = 1 << 10;
    m.sd_spec = 2;
    m.widths = 5;
}
static void skipped(void) {
    assert(mmcsd_sdinitialize(&card) == 0 && !m.attempts && !m.raises);
    assert(!m.armed && !m.rx && !m.recoveries && !m.cancels && !card.mode);
}
int main(void) {
    _Static_assert(SD_CMD6 == (MMCSD_CMDIDX6 | MMCSD_R1_RESPONSE |
                               MMCSD_RDDATAXFR), "SD SWITCH_FUNC");
    _Static_assert(SDIO_CAPS_SD_HS_MODE == 0x80, "SD High Speed capability");
    reset(); card.caps = SDIO_CAPS_4BIT | SDIO_CAPS_MMC_HS_MODE; skipped();
    reset(); card.caps = SDIO_CAPS_1BIT_ONLY | SDIO_CAPS_SD_HS_MODE; skipped();
    reset(); m.ccc = 0xbff; skipped();
    reset(); m.sd_spec = 0; skipped();
    reset(); m.widths = 1; skipped();
    reset(); m.reject_width = true; skipped();
#ifdef CONFIG_MMCSD_SD_HIGHSPEED
    reset(); card.mode = EXT_CSD_HS_TIMING_HS; m.reject_width = true; skipped();
    reset(); card.caps = SDIO_CAPS_SD_HS_MODE; card.widebus = true; skipped();
    reset(); card.type = MMCSD_CARDTYPE_MMC; skipped();
    for (int version = 0; version < 2; version++) {
        reset();
        m.version0 = !version;
        if (!version) { card.type = MMCSD_CARDTYPE_SDV1; m.sd_spec = 1; }
        assert(mmcsd_sdinitialize(&card) == 0);
        assert(m.attempts == 3 && m.raises == 1 && !m.lowers);
        assert(m.rate == CLOCK_SD_TRANSFER_4BIT_HS && !m.recoveries);
        assert(m.blocklen == 512 && !m.rx && !m.armed && !m.cancels);
        assert(card.mode == EXT_CSD_HS_TIMING_HS && card.selblocklen == 8);
    }
    for (int step = 1; step <= 3; step++) {
        for (int fault = SETUP; fault <= CORRUPT; fault++) {
            reset(); m.at = step; m.fault = fault;
            assert(mmcsd_sdinitialize(&card) == 0);
            assert(m.attempts == step && m.cancels == (fault <= EMPTY));
            assert(m.raises == (step == 3) && m.lowers == m.raises);
            assert(m.rate == CLOCK_SD_TRANSFER_4BIT && m.recoveries == 1);
            assert(m.blocklen == 512 && !m.rx && !m.armed);
            assert(card.mode == EXT_CSD_HS_TIMING_BC && card.selblocklen == 8);
        }
    }
    for (int recovery = REMOVED; recovery <= WRONG_STATE; recovery++) {
        reset(); m.at = 3; m.fault = TIMEOUT; m.recovery = recovery;
        int expected = recovery == REMOVED ? -ENODEV :
            recovery == CANCEL_FAIL || recovery == CMD_FAIL ? -EBUSY :
            recovery == WAIT_FAIL ? -ETIMEDOUT : -EIO;
        assert(mmcsd_sdinitialize(&card) == expected);
        assert(m.cancels == 1 && m.recoveries == (recovery >= CMD_FAIL));
        assert(m.rate == CLOCK_SD_TRANSFER_4BIT && !card.mode);
    }
    puts("PASS: SD CMD6 check/switch/verify, fallback, cancellation and CMD13");
#else
    reset(); skipped();
    assert(m.wide && m.rate == CLOCK_SD_TRANSFER_4BIT);
    puts("PASS: SD High Speed disabled, regular 4-bit initialization");
#endif
    return 0;
}
"""

functions = ("sendcmdpoll", "sendcmd4", "recv_r1", "recv_r6", "eventwait",
             "setblocklen", "get_scr", "decode_csd", "decode_scr", "get_r1",
             "verifystate", "widebus")
start = source.index("#ifdef CONFIG_MMCSD_SD_HIGHSPEED")
end = source.index("\n}", source.index("static int mmcsd_sdinitialize(", start))
code = "\n".join([preamble, header(nuttx / "include/nuttx/sdio.h"),
                  header(mmcsd / "mmcsd.h"), header(mmcsd / "mmcsd_sdio.h"),
                  *(function(name) for name in functions), source[start:end+2],
                  model])
with tempfile.TemporaryDirectory() as temp:
    path = Path(temp) / "hs.c"
    path.write_text(code)
    for flags in ([], ["-DCONFIG_MMCSD_SD_HIGHSPEED=1"]):
        exe = path.with_suffix("")
        subprocess.run([os.environ.get("CC", "cc"), "-std=c11", "-Wall",
                        "-Werror", *flags, str(path), "-o", str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
