#!/usr/bin/env python3
"""Compare actual SDK OOB/BBT definitions with CNC + current MTD helpers.

Runs the real current MTD get/set bodies on in-memory buffers. It cannot
validate NAND electrical timing, flash discovery, ECC hardware or persistence.
"""
import ctypes as C
import hashlib
import json
from pathlib import Path
import re
import subprocess
import tempfile

ROOT = Path('/work')


def function(source, signature):
    start = source.index(signature)
    return source[start:source.index('\n}', start) + 3]


def run():
    report_path = ROOT / 'runtime/reports/nand-layout-comparison.json'
    report_path.unlink(missing_ok=True)
    sources = [Path(__file__), ROOT / 'modern/versions.json']
    manifest = {e['path']: e['sha256'] for e in json.loads(
        (ROOT / 'modern/vendor-source-manifest.json').read_text())['files']}

    def read(relative, original=False):
        path = ROOT / relative
        data = path.read_bytes()
        if original:
            assert hashlib.sha256(data).hexdigest() == manifest[str(path.relative_to(ROOT / 'modern/vendor-original'))]
        sources.append(path)
        return data.decode()

    base = 'kernel/linux-' + json.loads((ROOT / 'modern/versions.json').read_text())['kernel']
    old_base = read('modern/vendor-original/drivers/mtd/nand/nand_base.c', True)
    old_bbt = read('modern/vendor-original/drivers/mtd/nand/nand_bbt.c', True)
    old_header = read('modern/vendor-original/include/linux/mtd/nand.h', True)
    new_bbt = read(base + '/drivers/mtd/nand/raw/nand_bbt.c')
    new_header = read(base + '/include/linux/mtd/bbm.h')
    mtd_core = read(base + '/drivers/mtd/mtdcore.c')
    # Exercise the saved kernel tree used by Kbuild, not only its overlay.
    port = read(base + '/drivers/mtd/nand/raw/cnc1800l.c')
    read('modern/overlay/drivers/mtd/nand/raw/cnc1800l.c')
    common = '''#include <stdint.h>
#include <string.h>
#include <errno.h>
typedef uint8_t u8;
#define ENOTSUPP 524
#define min_t(type,a,b) ((type)(a)<(type)(b) ? (type)(a) : (type)(b))
struct nand_bbt_descr {
 unsigned int options; int offs,len,veroffs,maxblocks; uint8_t *pattern;
};
void bbt_description(unsigned int mirror, unsigned int *result) {
 struct nand_bbt_descr *d=mirror ? &bbt_mirror_descr : &bbt_main_descr;
 result[0]=d->options & NAND_BBT_NRBITS_MSK;
 result[1]=!!(d->options & NAND_BBT_LASTBLOCK);
 result[2]=!!(d->options & NAND_BBT_CREATE);
 result[3]=!!(d->options & NAND_BBT_WRITE);
 result[4]=!!(d->options & NAND_BBT_VERSION);
 result[5]=!!(d->options & NAND_BBT_PERCHIP);
 result[6]=d->offs; result[7]=d->len; result[8]=d->veroffs; result[9]=d->maxblocks;
 for(int i=0;i<4;i++) result[10+i]=d->pattern[i];
}
'''
    # Put each kernel's actual descriptors before the common accessor, and
    # interpret flags using that kernel's definitions (WRITE changed value).
    def prelude(header, bbt):
        flags = '\n'.join(line for line in header.splitlines()
                          if re.match(r'#define\s+NAND_BBT_\w+\s+', line))
        begin = bbt.index('static uint8_t bbt_pattern[]')
        end = bbt.index('\n};', bbt.index('static struct nand_bbt_descr bbt_mirror_descr', begin)) + 4
        prefix, accessor = common.split('void bbt_description', 1)
        return prefix + flags + '\n' + bbt[begin:end] + '\nvoid bbt_description' + accessor

    old_source = prelude(old_header, old_bbt) + '''
struct nand_ecclayout {
 unsigned int eccbytes, eccpos[128];
 struct { unsigned int offset,length; } oobfree[8];
};
'''
    for size in (16, 64, 128):
        start = old_base.index('static struct nand_ecclayout nand_oob_%d = {' % size)
        old_source += old_base[start:old_base.index('\n};', start) + 4]
    old_source += '''
int transfer(unsigned int size, int free_bytes, int writing, int start, int count,
 unsigned char *buffer, unsigned char *oob) {
 struct nand_ecclayout *layout=size==16 ? &nand_oob_16 : size==64 ? &nand_oob_64 : &nand_oob_128;
 unsigned int positions[128], length=0;
 if(free_bytes) {
  for(unsigned int i=0;i<8;i++)
   for(unsigned int j=0;j<layout->oobfree[i].length;j++)
    positions[length++]=layout->oobfree[i].offset+j;
 } else {
  length=layout->eccbytes; memcpy(positions,layout->eccpos,length*sizeof(*positions));
 }
 if(start<0 || count<0 || (unsigned int)start>=length || (unsigned int)count>length-start) return -ERANGE;
 for(int i=0;i<count;i++) {
  if(writing) oob[positions[start+i]]=buffer[i]; else buffer[i]=oob[positions[start+i]];
 }
 return 0;
}
'''
    new_source = prelude(new_header, new_bbt) + '''
struct mtd_info;
struct mtd_oob_region { unsigned int offset,length; };
struct mtd_ooblayout_ops {
 int (*ecc)(struct mtd_info *,int,struct mtd_oob_region *);
 int (*free)(struct mtd_info *,int,struct mtd_oob_region *);
};
struct mtd_info { unsigned int oobsize; const struct mtd_ooblayout_ops *ooblayout; };
#define mtd_get_master(mtd) (mtd)
'''
    for signature in ('static int cnc_oob_ecc(', 'static int cnc_oob_free('):
        new_source += function(port, signature)
    for signature in ('int mtd_ooblayout_ecc(', 'int mtd_ooblayout_free(',
                      'static int mtd_ooblayout_find_region(', 'static int mtd_ooblayout_get_bytes(',
                      'static int mtd_ooblayout_set_bytes('):
        new_source += function(mtd_core, signature)
    new_source += '''
static const struct mtd_ooblayout_ops layout={.ecc=cnc_oob_ecc,.free=cnc_oob_free};
int transfer(unsigned int size, int free_bytes, int writing, int start, int count,
 unsigned char *buffer, unsigned char *oob) {
 struct mtd_info mtd={.oobsize=size,.ooblayout=&layout};
 if(writing) return mtd_ooblayout_set_bytes(&mtd,buffer,oob,start,count,
    free_bytes ? mtd_ooblayout_free : mtd_ooblayout_ecc);
 return mtd_ooblayout_get_bytes(&mtd,buffer,oob,start,count,
    free_bytes ? mtd_ooblayout_free : mtd_ooblayout_ecc);
}
'''
    cases = {'oob_subranges': 0, 'bbt_descriptors': 0}
    with tempfile.TemporaryDirectory() as temporary:
        directory = Path(temporary)
        libraries = []
        for name, text in [('original', old_source), ('current', new_source)]:
            source, library = directory / (name + '.c'), directory / (name + '.so')
            source.write_text(text)
            subprocess.run(['cc', '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                            '-Wno-sign-compare', str(source), '-o', str(library)], check=True)
            compiled = C.CDLL(str(library))
            compiled.transfer.argtypes = [C.c_uint] + [C.c_int] * 4 + [C.c_void_p] * 2
            compiled.transfer.restype = C.c_int
            compiled.bbt_description.argtypes = [C.c_uint, C.POINTER(C.c_uint)]
            compiled.bbt_description.restype = None
            libraries.append(compiled)
        for size, ecc_count, free_count in ((16, 6, 8), (64, 24, 38), (128, 48, 78)):
            for free_bytes, length in ((False, ecc_count), (True, free_count)):
                for writing in (False, True):
                    for start in range(length):
                        for count in range(1, length - start + 1):
                            results = []
                            for compiled in libraries:
                                buffer = C.create_string_buffer(bytes((i*37+11)&255 for i in range(128)))
                                oob = C.create_string_buffer(bytes((i*17+29)&255 for i in range(size)))
                                assert compiled.transfer(size, free_bytes, writing, start, count, buffer, oob) == 0
                                results.append((buffer.raw, oob.raw))
                            assert results[0] == results[1], (size, free_bytes, writing, start, count)
                            cases['oob_subranges'] += 1
        for mirror in (False, True):
            results = []
            for compiled in libraries:
                result = (C.c_uint * 14)()
                compiled.bbt_description(mirror, result)
                results.append(list(result))
            assert results[0] == results[1], results
            cases['bbt_descriptors'] += 1
    report = {'checks': cases, 'scope': 'SDK OOB/BBT definitions versus production CNC and actual current MTD get/set functions; in-memory buffers',
              'hardware_tested': False, 'flash_scan_read_write_tested': False,
              'sources_sha256': {str(p.relative_to(ROOT)): hashlib.sha256(p.read_bytes()).hexdigest() for p in sources}}
    report_path.parent.mkdir(parents=True, exist_ok=True)
    report_path.write_text(json.dumps(report, indent=2) + '\n')
    print('PASS: NAND original/current OOB and BBT layout:', cases)


if __name__ == '__main__':
    run()
