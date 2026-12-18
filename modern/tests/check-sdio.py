#!/usr/bin/env python3
"""Run the actual SDK and current MMC set_ios bodies with synthetic MMIO.

The current path includes upstream dw_mci_set_ios and its real CNC callback.
Regulator, reset and clock helpers are substitutes, not simulated silicon.
"""
import ctypes as C
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path('/work')


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]


def definitions(source, prefix):
    return '\n'.join(line for line in source.splitlines()
                     if line.startswith('#define ' + prefix) or line.startswith('#define\t' + prefix)) + '\n'


def run():
    report_path = ROOT / 'runtime/reports/sdio-ios-comparison.json'
    report_path.unlink(missing_ok=True)
    manifest = {e['path']: e['sha256'] for e in json.loads(
        (ROOT / 'modern/vendor-source-manifest.json').read_text())['files']}
    sources = []

    def read(relative, original=False):
        path = ROOT / relative
        data = path.read_bytes()
        if original:
            assert hashlib.sha256(data).hexdigest() == manifest[str(path.relative_to(ROOT / 'modern/vendor-original'))]
        sources.append(path)
        return data.decode()

    old = read('modern/vendor-original/drivers/mmc/host/mshci.c', True)
    old_host = read('modern/vendor-original/include/linux/mmc/host.h', True)
    old_regs = read('modern/vendor-original/drivers/mmc/host/mshci.h', True)
    version = json.loads((ROOT / 'modern/versions.json').read_text())['kernel']
    base = 'kernel/linux-' + version
    current = read(base + '/drivers/mmc/host/dw_mmc.c')
    current_host = read(base + '/include/linux/mmc/host.h')
    current_regs = read(base + '/drivers/mmc/host/dw_mmc.h')
    # Exercise the saved kernel tree used by Kbuild, not only its overlay.
    port = read(base + '/drivers/mmc/host/dw_mmc-cnc1800l.c')
    read('modern/overlay/drivers/mmc/host/dw_mmc-cnc1800l.c')
    assert '.set_ios = cnc_dw_set_ios,' in port, 'CNC timing callback is not installed'
    common = '''#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
typedef uint32_t u32;
#define BIT(n) (1U << (n))
struct mmc_ios { unsigned int clock, bus_width, timing, power_mode, vdd; };
struct mmc_host { struct { void *vmmc, *vqmmc; } supply; };
static struct mmc_host mmc;
static u32 registers[64], writes;
static void store(u32 value, void *address) {
 if (address == &registers[0x9c/4]) writes++;
 *(u32 *)address = value;
}
static void finish(u32 *result, u32 ctype) {
 result[0]=registers[0x9c/4]; result[1]=registers[0x74/4] & BIT(16);
 result[2]=ctype; result[3]=writes;
}
'''
    def mmc_definitions(header):
        return ''.join(definitions(header, 'MMC_' + suffix) for suffix in ('BUS_WIDTH_', 'TIMING_', 'POWER_'))

    old_source = common + mmc_definitions(old_host) + definitions(old_regs, 'MSHCI_') + '''
struct mshci_host;
struct mshci_ops { void (*set_ios)(struct mshci_host *, struct mmc_ios *); };
struct mshci_host { unsigned long lock, flags; const struct mshci_ops *ops; };
static const struct mshci_ops ops;
static struct mshci_host test_host = { .ops=&ops };
#define mmc_priv(mmc) (&test_host)
#define spin_lock_irqsave(lock,flags) do { (flags)=0; } while (0)
#define spin_unlock_irqrestore(lock,flags) ((void)(flags))
#define mmiowb() ((void)0)
#define mshci_reinit(host) ((void)0)
#define mshci_set_clock(host,clock) ((void)0)
#define mshci_set_power(host,power) ((void)0)
#define mshci_writel(host,value,reg) store(value,&registers[(reg)/4])
''' + function(old, 'static void mshci_set_ios(') + '''
void test(unsigned int width, unsigned int timing, unsigned int clock,
 unsigned int power, u32 seed, u32 *result) {
 struct mmc_ios ios={.bus_width=width,.timing=timing,.clock=clock,.power_mode=power};
 if(timing==7 || timing==8)
  ios.bus_width=width==MMC_BUS_WIDTH_4 ? MMC_BUS_WIDTH_4_DDR : MMC_BUS_WIDTH_8_DDR;
 for(unsigned int i=0;i<64;i++) registers[i]=seed;
 writes=0; mshci_set_ios(&mmc,&ios); finish(result,registers[MSHCI_CTYPE/4]);
}
'''
    current_source = common + mmc_definitions(current_host) + definitions(current_regs, 'SDMMC_CTYPE_') + '''
#define SDMMC_UHS_REG 0x74
#define SDMMC_PWREN 0x04
#define SDMMC_CTRL_ALL_RESET_FLAGS 7
#define DW_MMC_CARD_NEED_INIT 0
#define STATE_WAITING_CMD11_DONE 1
#define STATE_IDLE 0
struct dw_mci;
struct dw_mci_drv_data { void (*set_ios)(struct dw_mci *,struct mmc_ios *); };
struct dw_mci {
 void *regs; const struct dw_mci_drv_data *drv_data;
 u32 ctype, timing, clock, state; unsigned long flags;
};
static struct dw_mci test_host;
#define mmc_priv(mmc) (&test_host)
#define writel(value,address) store(value,address)
#define mci_readl(host,reg) registers[SDMMC_##reg/4]
#define mci_writel(host,reg,value) store(value,&registers[SDMMC_##reg/4])
static int mmc_regulator_set_ocr(struct mmc_host *mmc, void *supply, unsigned int vdd) { return 0; }
#define mmc_regulator_enable_vqmmc(mmc) ((void)0)
#define mmc_regulator_disable_vqmmc(mmc) ((void)0)
#define IS_ERR(pointer) true
#define set_bit(bit,address) (*(address)|=BIT(bit))
#define dev_err(...) ((void)0)
#define dw_mci_setup_bus(host,force) store((host)->ctype,&registers[0x18/4])
#define dw_mci_ctrl_reset(host,flags) ((void)0)
''' + definitions(port, 'CNC_CLKSEL') + function(port, 'static void cnc_dw_set_ios(') + '''
static const struct dw_mci_drv_data data={.set_ios=cnc_dw_set_ios};
''' + function(current, 'static void dw_mci_set_ios(') + '''
void test(unsigned int width, unsigned int timing, unsigned int clock,
 unsigned int power, u32 seed, u32 *result) {
 struct mmc_ios ios={.bus_width=width,.timing=timing,.clock=clock,.power_mode=power};
 for(unsigned int i=0;i<64;i++) registers[i]=seed;
 test_host=(struct dw_mci){.regs=registers,.drv_data=&data};
 writes=0; dw_mci_set_ios(&mmc,&ios); finish(result,test_host.ctype);
}
'''
    cases = 0
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        libraries = []
        for name, text in [('original', old_source), ('current', current_source)]:
            source, library = directory / (name + '.c'), directory / (name + '.so')
            source.write_text(text)
            subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-Wno-unused-parameter', str(source), '-o', str(library)], check=True)
            compiled = C.CDLL(str(library))
            compiled.test.argtypes = [C.c_uint] * 5 + [C.POINTER(C.c_uint32)]
            compiled.test.restype = None
            libraries.append(compiled)
        for width in (0, 2, 3):
            for timing in range(9):
                if width == 0 and timing in (7, 8):
                    continue  # The SDK never had a 1-bit DDR mode.
                for clock in (0, 400000, 25000000, 47250000):
                    for power in range(3):
                        for seed in (0, 0xa5a5a5a5):
                            results = []
                            for compiled in libraries:
                                result = (C.c_uint32 * 4)()
                                compiled.test(width, timing, clock, power, seed, result)
                                results.append(list(result))
                            assert results[0] == results[1], (width, timing, clock, power, seed, results)
                            assert results[1][0] != seed and results[1][3] == 1
                            cases += 1
    sources += [Path(__file__), ROOT / 'modern/versions.json']
    report = {'cases': cases, 'scope': 'verbatim SDK versus upstream set_ios plus production CNC callback; synthetic MMIO/helpers',
              'hardware_tested': False, 'wifi_association_tested': False,
              'sources_sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources}}
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: SDIO clock phase/bus width/DDR: %d SDK/current-code comparisons' % cases)


if __name__ == '__main__':
    run()
