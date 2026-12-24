from pathlib import Path
import tempfile, subprocess, os, select
exe=Path('relay-host').resolve()
with tempfile.TemporaryDirectory() as d:
 p=subprocess.Popen([exe,'--plugged'],cwd=d,stderr=subprocess.PIPE)
 try:
  assert p.stderr.readline()==b'Relay ready\n'
  def fifo(name): return os.open(d+'/'+name+'_pipe',os.O_NONBLOCK|os.O_RDWR)
  fr,fa,tw,ta=[fifo(x) for x in ('wfd_to_nethd','avdp_to_nethd','nethd_to_wfd','nethd_to_avdp')]
  def check(f,val):
   got=b''
   while len(got)<len(val):
    assert select.select([f],[],[],1)[0]
    got+=os.read(f,1024)
   assert got==val, got
  check(ta,b'set controlMsgs 6\n')
  check(tw,b'PLUGGED VALUE=1 \nDATAFLOW VALUE=START \ncommand,cavmhpd,plugged\n')
  os.write(fr,b'WFD_START\nset video_type 2\nset st')
  check(ta,b'set video_type 2\n')
  os.write(fr,b'art_dst 1\n')
  check(ta,b'set start_dst 1\n')
  os.write(fa,b'DATAFLOW VALUE=ACTIVE\nset numAudioChannels 2\nset IDR 1\n')
  check(tw,b'set IDR 1\n')
  os.write(fr,b'set hdcp_server_start 1\n')
  assert p.wait(timeout=1)==3
  assert not select.select([ta],[],[],0)[0]
  print('PASS IPC initialization, command split, status, reverse signal, protected stop')
 finally:
  p.kill();p.wait()
