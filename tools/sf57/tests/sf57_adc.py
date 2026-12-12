"""Host fault injection for the SF32LB57x GPADC lower half and RF handoff."""

import os
from pathlib import Path
import re
import subprocess
import tempfile


src = Path(__file__).resolve().parents[5]
chip = src / "vendor/sifli/chips/sf32lb57x"


def body(path):
    return re.sub(r"^#\s*include .*$", "", path.read_text(), flags=re.M)


pre = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#define OK 0
#define FAR
#define CODE
#define begin_packed_struct
#define end_packed_struct __attribute__((packed))
#define ANIOC_TRIGGER 1
#define ANIOC_GET_NCHANNELS 4
#define NXMUTEX_INITIALIZER 0
#define __IO volatile
typedef int mutex_t;
typedef int spinlock_t;
typedef int irqstate_t;
typedef int sem_t;
struct spi_dev_s;
struct i2c_master_s;
static int nxmutex_lock(mutex_t *m) {
    if (*m) return -EBUSY;
    *m = 1;
    return 0;
}
static int nxmutex_unlock(mutex_t *m) { assert(*m); *m = 0; return 0; }
#ifdef CONFIG_ADC
static irqstate_t spin_lock_irqsave(spinlock_t *s) {
    assert(!*s); *s = 1; return 20;
}
static void spin_unlock_irqrestore(spinlock_t *s, irqstate_t flags) {
    assert(*s && flags == 20); *s = 0;
}
#endif
static void putreg32(uint32_t val, uintptr_t addr);
static void modifyreg32(uintptr_t addr, uint32_t clear, uint32_t set);
"""

model = r"""
static GPADC_TypeDef adc_hw;
static HPSYS_CFG_TypeDef hp_hw;
static uint32_t pads[58], drive[2], irqs[2], ate[3];
static bool fuse_ready, fuse_timeout;
static int timeout_ch = -1;
static unsigned samples[12];
static uint32_t getreg32(uintptr_t addr) {
    if (addr == 0x5000c008) return fuse_ready;
    if (addr >= 0x5000c050 && addr <= 0x5000c058) return ate[(addr - 0x5000c050)/4];
    if (addr == (uintptr_t)&hp_hw.ANAU_CR) return hp_hw.ANAU_CR;
    if (addr >= SF57_PIN_PA(0) && addr < SF57_PIN_PA(58))
        return pads[(addr - SF57_PIN_PA(0))/4];
    for (unsigned i = 0; i < 2; i++) {
        if (addr == sf57_bank(i * 32) + 0x10) return drive[i];
        if (addr == sf57_bank(i * 32) + 0x1c) return irqs[i];
    }
    assert(0); return 0;
}
static void putreg32(uint32_t val, uintptr_t addr) {
    if (addr == SF57_RCC_ESR1 || addr == SF57_RCC_ESR2) return;
    if (addr == 0x5000c008) { assert(val == 1); fuse_ready = false; return; }
    if (addr == 0x5000c000) {
        assert(val == 4 || val == 5); /* read-only bank 1 */
        if (val == 5 && !fuse_timeout) fuse_ready = true;
        return;
    }
    if (addr == (uintptr_t)&hp_hw.ANAU_CR) { hp_hw.ANAU_CR = val; return; }
    if (addr >= SF57_PIN_PA(0) && addr < SF57_PIN_PA(58)) {
        pads[(addr - SF57_PIN_PA(0))/4] = val; return;
    }
    if (addr == sf57_bank(34) + 0x18) { drive[1] &= ~val; return; }
    assert(addr >= (uintptr_t)&adc_hw.ADC_SLOT1_REG &&
           addr <= (uintptr_t)&adc_hw.ADC_SLOT11_REG);
    *(volatile uint32_t *)addr = val;
}
static void modifyreg32(uintptr_t addr, uint32_t clear, uint32_t set) {
    putreg32((getreg32(addr) & ~clear) | set, addr);
}
static void up_udelay(unsigned us) {
    if (us != 2) return;
    assert(adc_hw.ADC_CTRL_REG & GPADC_ADC_CTRL_REG_ADC_START);
    assert(adc_hw.ADC_CTRL_REG & GPADC_ADC_CTRL_REG_FRC_EN_ADC);
    assert(adc_hw.ADC_SLOT0_REG & GPADC_ADC_SLOT0_REG_SLOT_EN);
    assert(hp_hw.ANAU_CR & HPSYS_CFG_ANAU_CR_EN_BG);
    unsigned ch = (adc_hw.ADC_SLOT0_REG >> GPADC_ADC_SLOT0_REG_PCHNL_SEL_Pos) & 15;
    assert(ch <= 11);
    if (ch == 11) assert(hp_hw.ANAU_CR & HPSYS_CFG_ANAU_CR_EN_VBAT_MON);
    else assert((pads[28 + ch] & 0x7ff) == 15);
    if ((int)ch == timeout_ch) return;
    /* First reading after switching is stale. RDATA upper bits are unrelated. */
    adc_hw.ADC_RDATA0 = 0xa5a50000u | ((++samples[ch] & 1) ? 99 : 2800 + ch);
    adc_hw.ADC_CTRL_REG &= ~GPADC_ADC_CTRL_REG_ADC_START;
    adc_hw.GPADC_IRQ = GPADC_GPADC_IRQ_GPADC_IRSR;
}
"""

checks = r"""
#ifdef CONFIG_SF57_GPADC
static int batches;
static bool full;
static int receive(struct adc_dev_s *dev, const uint8_t *ch,
                   const uint32_t *values, size_t n) {
    assert(g_lock && dev->ad_spinlock);
    assert(n == (size_t)__builtin_popcount(ADC_MASK));
    for (unsigned i = 0, k = 0; i < 12; i++) {
        if (ADC_MASK & (1 << i)) {
            assert(ch[k] == i && values[k] == 2800 + i);
            k++;
        }
    }
    if (full) return -ENOMEM;
    batches++;
    return 0;
}
int adc_register(const char *path, struct adc_dev_s *dev) {
    static const struct adc_callback_s callbacks = {.au_receive_batch = receive};
    assert(!strcmp(path, "/dev/adc0") && dev == &g_dev);
    assert(dev->ad_recv.af_fifosize > __builtin_popcount(ADC_MASK));
    assert(!g_lock);
    assert(dev->ad_ops->ao_bind(dev, NULL) == -EINVAL);
    return dev->ad_ops->ao_bind(dev, &callbacks);
}
static void calibration(void) {
    assert(sf57_adc_raw_to_mv(12, 1) == -EINVAL);
    assert(sf57_adc_raw_to_mv(0, 4096) == -EINVAL);
    fuse_timeout = true;
    read_calibration();
    assert(!sf57_adc_calibrated(6));
    fuse_timeout = false;
    ate[0] = ate[1] = ate[2] = UINT32_MAX;
    read_calibration();
    assert(!sf57_adc_calibrated(11));
    assert(sf57_adc_raw_to_mv(6, 1822) == 1068);
    assert(sf57_adc_raw_to_mv(11, 1822) == 2147);
    ate[0] = 0;
    ate[1] = 1690u | (10u << 12) | (3190u << 17) | ((25u & 7) << 29);
    ate[2] = (25u >> 3) | (2490u << 2) | (36u << 14);
    read_calibration();
    assert(!sf57_adc_calibrated(6));
    ate[0] = 1;
    assert(sf57_adc_initialize() == 0);
    assert(sf57_adc_calibrated(6) && sf57_adc_calibrated(11));
    assert(!sf57_adc_calibrated(12));
    assert(sf57_adc_raw_to_mv(6, 1690) == 1000);
    assert(sf57_adc_raw_to_mv(6, 3190) == 2500);
    assert(sf57_adc_raw_to_mv(6, 690) == 0);
    assert(sf57_adc_raw_to_mv(11, 2490) == 3600);
    assert(sf57_adc_raw_to_mv(11, 4095) == 6810);
}
#define TRIGGER() ADC_IOCTL(&g_dev, ANIOC_TRIGGER, 0)
static void scans(void) {
    uint32_t before[58];
    memcpy(before, pads, sizeof(pads));
    assert(ADC_SETUP(&g_dev) == 0);
    assert(ADC_IOCTL(&g_dev, -1, 0) == -ENOTTY);
    assert(ADC_IOCTL(&g_dev, ANIOC_GET_NCHANNELS, 0) == __builtin_popcount(ADC_MASK));
#if defined(CONFIG_SF57_USBDEV) && (ADC_MASK & 0x180)
    assert(TRIGGER() == -EBUSY && !batches && !g_lock);
    assert(!memcmp(before, pads, sizeof(pads)));
    return;
#endif
    assert(TRIGGER() == 0 && batches == 1 && !g_lock);
    assert(!memcmp(before, pads, sizeof(pads)));
    assert(g_powered == g_keys && hp_hw.ANAU_CR == 0x101);
    for (unsigned i = 0; i < 12; i++) {
        if (i == 6 && g_keys) continue;
        assert(samples[i] == ((ADC_MASK & (1 << i)) ? 2 : 0));
    }
    hp_hw.ANAU_CR |= HPSYS_CFG_ANAU_CR_EN_VBAT_MON;
    full = true;
    assert(TRIGGER() == -ENOMEM && batches == 1 && !g_lock && !g_dev.ad_spinlock);
    assert(hp_hw.ANAU_CR == 0x103);
    full = false;
    hp_hw.ANAU_CR &= ~HPSYS_CFG_ANAU_CR_EN_VBAT_MON;
    for (int ch = 0; ch < 12; ch++) {
        if (!(ADC_MASK & (1 << ch))) continue;
        timeout_ch = ch;
        assert(TRIGGER() == -ETIMEDOUT && batches == 1 && !g_lock && !g_powered);
        assert(hp_hw.ANAU_CR == 0x101 && !memcmp(before, pads, sizeof(pads)));
        timeout_ch = -1;
#ifdef SF57_ADC_KEYS
        assert(sf57_gpadc_key_read() == 2806);
#endif
        if (ch == 11) continue;
        unsigned pin = 28 + ch;
        pads[pin] = 0x401;
        assert(TRIGGER() == -EBUSY && pads[pin] == 0x401);
        pads[pin] = before[pin];
        drive[pin >> 5] = sf57_bit(pin);
        assert(TRIGGER() == -EBUSY);
        drive[pin >> 5] = 0;
        irqs[pin >> 5] = sf57_bit(pin);
        assert(TRIGGER() == -EBUSY);
        irqs[pin >> 5] = 0;
    }
    assert(TRIGGER() == 0 && batches == 2);
    ADC_SHUTDOWN(&g_dev);
    assert(!g_lock && g_keys == g_powered && !memcmp(before, pads, sizeof(pads)));
}
#endif

#ifdef SF57_ADC_SHARED_RF
static int boot_error;
static int sf57_radio_boot(void) {
    assert(g_lock && !adc_hw.ADC_SLOT0_REG && !adc_hw.ADC_CTRL_REG);
#ifdef SF57_ADC_KEYS
    assert(sf57_gpadc_key_read() == -EBUSY);
#endif
#ifdef CONFIG_SF57_GPADC
    assert(TRIGGER() == -EBUSY);
#endif
    adc_hw.ADC_SLOT0_REG = adc_hw.ADC_CTRL_REG = UINT32_MAX;
    adc_hw.ADC_CTRL_REG2 = adc_hw.ADC_CFG_REG1 = adc_hw.ADC_CFG_REG2 = 1234;
    return boot_error;
}
RF_PREPARE
static void handoff(void) {
    GPADC_TypeDef before = adc_hw;
    for (int i = 0; i < 2; i++) {
        boot_error = i ? -ETIMEDOUT : 0;
        assert(sf57_radio_prepare() == boot_error && !g_lock);
        assert(adc_hw.ADC_CFG_REG1 == before.ADC_CFG_REG1);
        assert(adc_hw.ADC_CFG_REG2 == before.ADC_CFG_REG2);
        assert(adc_hw.ADC_CTRL_REG2 == before.ADC_CTRL_REG2);
        assert(adc_hw.ADC_CTRL_REG == (before.ADC_CTRL_REG & ~GPADC_ADC_CTRL_REG_ADC_STOP));
        assert(adc_hw.ADC_SLOT0_REG == before.ADC_SLOT0_REG);
    }
}
#endif

int main(void) {
    for (unsigned i = 0; i < 58; i++) pads[i] = 0x1700;
    hp_hw.ANAU_CR = 0x100;
#ifdef SF57_ADC_KEYS
    drive[1] = sf57_bit(34);
    sf57_gpadc_key_init();
    assert(!drive[1] && pads[34] == 0x100f && sf57_gpadc_key_read() == 2806);
    timeout_ch = 6;
    assert(sf57_gpadc_key_read() == -ETIMEDOUT && !g_lock && !g_powered);
    timeout_ch = -1;
    assert(sf57_gpadc_key_read() == 2806);
#endif
#ifdef CONFIG_SF57_GPADC
    calibration();
    scans();
#endif
#ifdef SF57_ADC_SHARED_RF
    handoff();
#endif
#ifdef SF57_ADC_KEYS
    assert(sf57_gpadc_key_read() == 2806);
#endif
    return 0;
}
"""

driver = body(chip / "sf57_gpadc.c")
driver = re.sub(r"^#define GPADC +.*$", "#define GPADC (&adc_hw)", driver, flags=re.M)
driver = re.sub(r"^#define HPSYS_CFG +.*$", "#define HPSYS_CFG (&hp_hw)", driver, flags=re.M)
radio = body(chip / "sf57_radio.c")
prepare = radio[radio.index("int sf57_radio_prepare(void)"):radio.index("void sf57_radio_release(void)")]
program = "\n".join([pre, body(src / "nuttx/include/nuttx/analog/adc.h"),
                     body(chip / "radio/gpadc.h"), body(chip / "radio/hpsys_cfg.h"),
                     body(chip / "sf57_regs.h"), body(chip / "sf57_iochip.h"),
                     body(chip / "include/sf57_adc.h"), model, driver,
                     checks.replace("RF_PREPARE", prepare)])
with tempfile.TemporaryDirectory() as tmp:
    test = Path(tmp) / "adc.c"
    binary = Path(tmp) / "adc"
    test.write_text(program)
    for mask, flags in [(0x840, ["SF57_BOARD_INPUT", "SF57_BLUETOOTH", "SF57_USBDEV", "USBDEV"]),
                        (0x840, ["SF57_EPD_INPUT"]), (0xfff, []), (0x800, ["SF57_BLUETOOTH"]),
                        (0x180, ["SF57_USBDEV", "USBDEV"]), (0, ["SF57_BOARD_INPUT"]),
                        (0, ["SF57_EPD_INPUT", "SF57_BLUETOOTH"])]:
        if mask:
            flags += ["ADC", "SF57_GPADC", f"SF57_GPADC_CHANMASK={mask}"]
        subprocess.run([os.getenv("CC", "cc"), "-std=c11", "-Wall", "-Wextra",
                        "-Werror", "-Wno-unused-parameter", "-Wno-unused-function",
                        *["-DCONFIG_" + f for f in flags], test, "-o", binary], check=True)
        subprocess.run([binary], check=True)
print("SF57 GPADC: 7 configurations, channel order, calibration, pin conflicts, RF and timeouts OK")
