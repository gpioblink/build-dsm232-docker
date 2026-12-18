"""Exact DF ENABLE/DISABLE cases, with four original board configurations."""
import hashlib,re

def prepare(root,kernel,native):
 manifest={x['path']:x['sha256'] for x in __import__('json').loads((root/'modern/vendor-source-manifest.json').read_text())['files']}
 rel='drivers/celestial/df/cnc1800l_df.c';original=root/'modern/vendor-original'/rel
 header='arch/arm/mach-celestial/include/mach/cnc1800l_df.h';original_header=root/'modern/vendor-original'/header
 for path,name in ((original,rel),(original_header,header)):
  assert hashlib.sha256(path.read_bytes()).hexdigest()==manifest[name]
 current=(kernel/header).read_text();old_header=original_header.read_text()
 constants=[]
 for name in ('CSTVE_IOC_MAGIC','CSTVE_IOC_ENABLE','CSTVE_IOC_DISABLE'):
  pattern=r'^#define\s+'+name+r'\s+([^\n]+)'
  line=re.search(pattern,current,re.M);old=re.search(pattern,old_header,re.M)
  assert line and old and line[1].strip()==old[1].strip(),name
  constants.append(line[0])
 def cases(source):
  a=source.index('case CSTVE_IOC_ENABLE:');b=source.index('case CSTVE_IOC_SET_MODE:',a)
  return source[a:b]
 text='\n'.join(constants)+'\n'
 variants=[]
 for sdk,source in ((False,native),(True,original.read_text())):
  body=cases(source)
  if sdk:body=re.sub(r'\b(clock_\w+)\b',r'sdk_\1',body)
  text+='#pragma push_macro("mdelay")\n#undef mdelay\n#define mdelay '+('reference_delay_ms' if sdk else 'delay_native_ms')+'\n'
  names=[]
  for mini,dual in ((True,False),(False,False),(True,True),(False,True)):
   name=('sdk_' if sdk else 'native_')+'tve_power_'+str(int(mini))+str(int(dual));names.append(name)
   for symbol,enabled in (('CONFIG_CELESTIAL_TIGA_MINI',mini),('CONFIG_HD2SD_ENABLE',dual)):
    text+='#pragma push_macro("'+symbol+'")\n#undef '+symbol+'\n'
    if enabled:text+='#define '+symbol+' 1\n'
   text+='static int '+name+'(int tveid,unsigned int cmd) { int ret __maybe_unused; switch(cmd) {\n'+body+'\ndefault: return -ENOTTY; } return 0; }\n'
   for symbol in ('CONFIG_HD2SD_ENABLE','CONFIG_CELESTIAL_TIGA_MINI'):text+='#pragma pop_macro("'+symbol+'")\n'
  text+='#pragma pop_macro("mdelay")\n'
  variants.append(names)
 text+='static int (* const native_tve_power[])(int,unsigned int)={'+','.join(variants[0])+'};\n'
 text+='static int (* const sdk_tve_power[])(int,unsigned int)={'+','.join(variants[1])+'};\n'
 return text,[original,original_header,kernel/header,root/'modern/overlay'/header]
