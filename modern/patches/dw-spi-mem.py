#!/usr/bin/env python3
"""Bound native-CS DW SPI memory FIFO stalls in pinned upstream sources."""
from pathlib import Path
import hashlib
import json
import sys

RELATIVE='drivers/spi/spi-dw-core.c'
ORIGINAL_SHA256={
 '7.3':'ab5af6d5d8bb9d212fe04695dcd2ab535e5fa44a5fdbd73df17ac8a99bd529cb',
 '6.18.59':'b1b7f5f6971314001d63fd5a592bbf9ddc6144636738e8f6630e0ae7df923fe5',
}
FIFO_REPLACEMENTS=(
 ('#include <linux/of.h>','#include <linux/of.h>\n#include <linux/timekeeping.h>'),
 ('static int dw_spi_write_then_read(struct dw_spi *dws, struct spi_device *spi)\n{\n\tu32 room, entries, sts;\n\tunsigned int len;\n\tu8 *buf;',
  '''static int dw_spi_write_then_read(struct dw_spi *dws, struct spi_device *spi)
{
	u32 room, entries, sts;
	unsigned int len;
	u8 *buf;
	u64 started, timeout_us;

	if (!dws->fifo_len || !dws->current_freq)
		return -EINVAL;
	/* IRQs are disabled here: jiffies and sleeping waits cannot bound a
	 * stalled FIFO. Allow twice the wire time plus 2 ms, using the actual
	 * divided clock. Read the clock only while no FIFO progress is made.
	 */
	timeout_us = DIV_ROUND_UP_ULL(((u64)dws->tx_len + dws->rx_len) *
				    BITS_PER_BYTE * USEC_PER_SEC,
				    dws->current_freq) * 2 + 2000;
	started = ktime_get_ns();'''),
 ('\t\tentries = readl_relaxed(dws->regs + DW_SPI_TXFLR);\n\t\tif (!entries) {',
  '\t\tentries = readl_relaxed(dws->regs + DW_SPI_TXFLR);\n\t\tif (entries > dws->fifo_len)\n\t\t\treturn -EIO;\n\t\tif (!entries) {'),
 ('\t\troom = min(dws->fifo_len - entries, len);\n\t\tfor (; room; --room, --len)',
  '''		room = min(dws->fifo_len - entries, len);
		if (!room && div_u64(ktime_get_ns() - started, NSEC_PER_USEC) >= timeout_us) {
			dev_err(&dws->ctlr->dev, "Timed out waiting for Tx FIFO\\n");
			return -ETIMEDOUT;
		}
		for (; room; --room, --len)'''),
 ('\t\tentries = readl_relaxed(dws->regs + DW_SPI_RXFLR);\n\t\tif (!entries) {',
  '\t\tentries = readl_relaxed(dws->regs + DW_SPI_RXFLR);\n\t\tif (entries > dws->fifo_len)\n\t\t\treturn -EIO;\n\t\tif (!entries) {'),
 ('\t\t\t\tdev_err(&dws->ctlr->dev, "FIFO overflow on Rx\\n");\n\t\t\t\treturn -EIO;\n\t\t\t}\n\t\t\tcontinue;',
  '''				dev_err(&dws->ctlr->dev, "FIFO overflow on Rx\\n");
				return -EIO;
			}
			if (div_u64(ktime_get_ns() - started, NSEC_PER_USEC) >= timeout_us) {
				dev_err(&dws->ctlr->dev, "Timed out waiting for Rx FIFO\\n");
				return -ETIMEDOUT;
			}
			continue;'''),
)

CONTROL_REPLACEMENTS=tuple(
 ('readl_relaxed(dws->regs + '+name+')', 'dw_readl_relaxed(dws, '+name+')')
 for name in ('DW_SPI_TXFLR','DW_SPI_RXFLR','DW_SPI_RISR'))
REPLACEMENTS=FIFO_REPLACEMENTS+CONTROL_REPLACEMENTS
RELATED_SHA256={
 '7.3': {
  'drivers/spi/spi-dw.h':'d67766d00855babe34f2270b8ef9cd95b32dd9509810e4320e585909f0190940',
  'drivers/spi/spi-dw-mmio.c':'c57d544ab305ba05809cae39c8ce5bcf69e799bf4aba30726efa53c4fedbdd09'},
 '6.18.59': {
  'drivers/spi/spi-dw.h':'b5478b86831ac7e46de455df86714f4a1f89a96ffb86b3a37dd4841978837043',
  'drivers/spi/spi-dw-mmio.c':'4925559b244d6dd498db424883fb6490f9bcf16b05b75f3d37e9b11b6f772952'}}
HEADER_REPLACEMENTS=(
 ('\tu32\t\t\treg_io_width;\t/* DR I/O width in bytes */',
  '\tu32\t\t\treg_io_width;\t/* DR I/O width in bytes */\n\tu8\t\t\treg_ctrl_width;\t/* control width: 2, otherwise 4 */'),
 ('\treturn __raw_readl(dws->regs + offset);',
  '\tif (dws->reg_ctrl_width == 2)\n\t\treturn __raw_readw(dws->regs + offset);\n\treturn __raw_readl(dws->regs + offset);'),
 ('\t__raw_writel(val, dws->regs + offset);',
  '\tif (dws->reg_ctrl_width == 2)\n\t\t__raw_writew(val, dws->regs + offset);\n\telse\n\t\t__raw_writel(val, dws->regs + offset);'),
 ('static inline u32 dw_read_io_reg(struct dw_spi *dws, u32 offset)',
  'static inline u32 dw_readl_relaxed(struct dw_spi *dws, u32 offset)\n{\n\tif (dws->reg_ctrl_width == 2)\n\t\treturn readw_relaxed(dws->regs + offset);\n\treturn readl_relaxed(dws->regs + offset);\n}\n\nstatic inline u32 dw_read_io_reg(struct dw_spi *dws, u32 offset)'),
)
CNC_GLUE="""/* CNC1800L's APB bridge replicates a halfword on 32-bit reads. Control
 * registers, including FIFO thresholds/levels, must use native halfwords;
 * otherwise FIFO-depth auto-detection sees 0x00010001 instead of 1.
 */
static int dw_spi_cnc1800l_init(struct platform_device *pdev,
                              struct dw_spi_mmio *dwsmmio)
{
\tdwsmmio->dws.reg_ctrl_width = 2;
\tdwsmmio->dws.reg_io_width = 2;
\tdw_spi_dma_setup_generic(&dwsmmio->dws);

\treturn 0;
}

"""
MMIO_REPLACEMENTS=(
 ('static int dw_spi_hssi_init(', CNC_GLUE+'static int dw_spi_hssi_init('),
 ('\t{ .compatible = "snps,dw-apb-ssi", .data = dw_spi_pssi_init},',
  '\t{ .compatible = "celestial,cnc1800l-spi", .data = dw_spi_cnc1800l_init},\n\t{ .compatible = "snps,dw-apb-ssi", .data = dw_spi_pssi_init},'),
)
def replacements(version, fifo_only=False):
 changes=FIFO_REPLACEMENTS if fifo_only else REPLACEMENTS
 return tuple((old.replace('dws->ctlr','dws->host'),new.replace('dws->ctlr','dws->host'))
              if version=='6.18.59' else (old,new) for old,new in changes)

def patch_bytes(original,version):
 assert hashlib.sha256(original).hexdigest()==ORIGINAL_SHA256[version],'Unreviewed DW SPI source'
 text=original.decode()
 for old,new in replacements(version):
  assert text.count(old)==1,'Changed DW SPI patch anchor'
  text=text.replace(old,new)
 patched=text.encode()
 return patched,{'kernel':version,'path':RELATIVE,'original_sha256':ORIGINAL_SHA256[version],
  'patched_sha256':hashlib.sha256(patched).hexdigest(),
  'patcher_sha256':hashlib.sha256(Path(__file__).read_bytes()).hexdigest(),
  'scope':'native-CS memory operations bound stalled FIFOs and reject impossible levels; CNC1800L glue selects native halfword control/data access, including FIFO auto-detection and memory polling, while other controllers retain their existing 32-bit control access. No flash model or FIFO depth is forced. This does not make flash writes atomic or prove physical SPI operation'}

def original(current,version):
 if hashlib.sha256(current).hexdigest()==ORIGINAL_SHA256[version]:return current
 # Accept exactly the previous FIFO-only patch when upgrading an existing tree.
 for fifo_only in (False,True):
  text=current.decode()
  for old,new in reversed(replacements(version,fifo_only)):
   if text.count(new)!=1:break
   text=text.replace(new,old)
  else:
   restored=text.encode()
   if hashlib.sha256(restored).hexdigest()==ORIGINAL_SHA256[version]:return restored
 raise AssertionError('Unknown local DW SPI edit')

def related(tree,version,write):
 records={}
 for relative,changes in (('drivers/spi/spi-dw.h',HEADER_REPLACEMENTS),
                          ('drivers/spi/spi-dw-mmio.c',MMIO_REPLACEMENTS)):
  path=Path(tree)/relative;current=path.read_bytes();text=current.decode()
  if hashlib.sha256(current).hexdigest()!=RELATED_SHA256[version][relative]:
   for old,new in reversed(changes):
    assert text.count(new)==1,'Unknown local DW SPI control-width edit: '+relative
    text=text.replace(new,old)
  assert hashlib.sha256(text.encode()).hexdigest()==RELATED_SHA256[version][relative]
  for old,new in changes:
   assert text.count(old)==1,'Changed DW SPI control-width anchor: '+relative
   text=text.replace(old,new)
  patched=text.encode()
  if write:
   if current!=patched:path.write_bytes(patched)
  else:assert current==patched,'CNC native halfword access missing: '+relative
  records[relative]={'original_sha256':RELATED_SHA256[version][relative],
                     'patched_sha256':hashlib.sha256(patched).hexdigest()}
 return records

def prepare(tree,version):
 path=Path(tree)/RELATIVE;current=path.read_bytes()
 patched,record=patch_bytes(original(current,version),version)
 if current!=patched:path.write_bytes(patched)
 record['related_files']=related(tree,version,True)
 (Path(tree)/'.dsm232-dw-spi-mem.json').write_text(json.dumps(record,indent=2)+'\n')
 return record

def verify(tree,version):
 current=(Path(tree)/RELATIVE).read_bytes()
 patched,record=patch_bytes(original(current,version),version)
 assert current==patched,'DW SPI FIFO bounds missing'
 record['related_files']=related(tree,version,False)
 assert record==json.loads((Path(tree)/'.dsm232-dw-spi-mem.json').read_text()),'Stale DW SPI patch record'
 return record

if __name__=='__main__':print(json.dumps(prepare(sys.argv[1],sys.argv[2]),indent=2))
