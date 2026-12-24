#!/usr/bin/env python3
"""Single authorized Wi-Fi Display sink, synthetic silent MPEG-TS only."""
import argparse
import ipaddress
from pathlib import Path
import re
import secrets
import select
import socket
import struct
import time

RATE = 4_200_000
MTU = 7 * 188
PATTERN = Path(__file__).with_name('fhd.ts')

def log(*args):
    print(time.strftime('%H:%M:%S'), *args, flush=True)

def parse(buffer):
    head, delim, tail = buffer.partition(b'\r\n\r\n')
    if not delim:
        if len(head) > 16384: raise ValueError('RTSP header too large')
        return None
    lines = head.decode('ascii').split('\r\n')
    headers = {}
    for line in lines[1:]:
        k, v = line.split(':', 1)
        headers[k.strip().lower()] = v.strip()
    size = int(headers.get('content-length', 0))
    if not 0 <= size <= 65536: raise ValueError('RTSP length')
    if len(tail) < size: return None
    return lines[0], headers, tail[:size].decode('ascii'), tail[size:]

class Source:
    def __init__(self, conn, udp, args):
        self.c, self.u, self.args = conn, udp, args
        self.session = secrets.token_hex(4)
        self.id = 0
        self.base = 'rtsp://' + args.bind + '/wfd1.0'
        self.pending = {}
        self.got1 = self.got2 = self.sent3 = False
        self.playing = self.done = False
        self.server_port = self.u.getsockname()[1]
        self.port = self.proposed = None
        self.ssrc = secrets.randbits(32)
        self.seq, self.ts = secrets.randbits(16), secrets.randbits(32)
        self.sent = 0
        self.began = self.keep = self.start = None

    def send(self, first, seq, extra=(), body=''):
        lines = [first, 'CSeq: ' + str(seq), *extra]
        if body:
            lines += ['Content-Type: text/parameters', 'Content-Length: ' + str(len(body.encode('ascii')))]
        self.c.sendall(('\r\n'.join(lines) + '\r\n\r\n' + body).encode('ascii'))
        log('>', first, 'CSeq', seq)
        if body: log('>', body.rstrip().replace('\r\n', ' | '))

    def req(self, stage, method, body='', extra=()):
        self.id += 1
        self.pending[self.id] = stage
        uri = '*' if method == 'OPTIONS' else self.base
        self.send(method + ' ' + uri + ' RTSP/1.0', self.id, extra, body)

    def hello(self):
        self.req(1, 'OPTIONS', extra=('Require: org.wfa.wfd1.0',))

    def handle(self, first, h, body):
        seq = int(h['cseq'])
        log('<', first[:200], 'CSeq', seq)
        for line in body.splitlines():
            if line.startswith(('wfd_video_formats:', 'wfd_audio_codecs:', 'wfd_client_rtp_ports:', 'wfd_idr_request')):
                log('<', line[:400])
        sess = 'Session: ' + self.session
        if first.startswith('RTSP/'):
            stage = self.pending.pop(seq)
            if first.split()[1] != '200':
                raise RuntimeError(f'M{stage} rejected: {first}')
            if stage == 1:
                self.got1 = True
            elif stage == 3:
                m = re.search(r'wfd_client_rtp_ports:\s*RTP/AVP/UDP;unicast\s+(\d+)', body, re.I)
                if not m: raise ValueError('missing UDP unicast RTP port')
                self.proposed = int(m[1])
                if not 1024 <= self.proposed <= 65535: raise ValueError('invalid proposed port')
                video = re.search(r'wfd_video_formats:\s*([^\r\n]+)', body)
                if not video: raise ValueError('no video')
                caps = video[1].split(None, 2)[2].split(',')
                if not any(int(x.split()[0],16) & 1 and int(x.split()[2],16) & 128 for x in caps):
                    raise ValueError('sink does not offer CBP 1080p30')
                config = ('wfd_video_formats: 38 00 01 02 00000080 00000000 00000000 00 0000 0000 00 none none\r\n'
                          'wfd_presentation_URL: ' + self.base + '/streamid=0 none\r\n'
                          f'wfd_client_rtp_ports: RTP/AVP/UDP;unicast {self.proposed} 0 mode=play\r\n')
                config = 'wfd_audio_codecs: AAC 00000001 00\r\n' + config
                self.req(4, 'SET_PARAMETER', config)
            elif stage == 4:
                self.req(5, 'SET_PARAMETER', 'wfd_trigger_method: SETUP\r\n')
            return self.maybe3()
        method = first.split()[0]
        def ok(*extra):
            self.send('RTSP/1.0 200 OK', seq, extra)
        if method == 'OPTIONS':
            ok('Public: org.wfa.wfd1.0, GET_PARAMETER, SET_PARAMETER, SETUP, PLAY, PAUSE, TEARDOWN')
            self.got2 = True
            self.maybe3()
        elif method == 'SETUP' and self.proposed:
            t = h['transport']
            m = re.search(r'client_port=(\d+)', t, re.I)
            if not m or int(m[1]) != self.proposed or 'TCP' in t.upper():
                raise ValueError('unexpected transport ' + t)
            self.port = int(m[1])
            ok(sess + ';timeout=30', f'Transport: RTP/AVP/UDP;unicast;client_port={self.port};server_port={self.server_port}')
            log('M6 RTP port', self.port)
        elif method == 'PLAY' and self.port:
            ok(sess)
            now = time.monotonic()
            if not self.began: self.began = now
            self.start = now + .2 - self.sent*8/RATE
            self.keep = now + 12
            self.playing = True
            log('M7 PLAY, synthetic 1080p30 MPEG-TS')
        elif method == 'PAUSE':
            self.playing = False
            ok(sess)
        elif method == 'TEARDOWN':
            ok(sess)
            self.done = True
        elif method in ('GET_PARAMETER', 'SET_PARAMETER'):
            if body.strip() and 'wfd_idr_request' not in body:
                self.send('RTSP/1.0 451 Parameter Not Understood', seq)
            else:
                ok(sess)
        else:
            self.send('RTSP/1.0 405 Method Not Allowed', seq)

    def maybe3(self):
        if self.got1 and self.got2 and not self.sent3:
            self.sent3 = True
            self.req(3, 'GET_PARAMETER', 'wfd_audio_codecs\r\nwfd_video_formats\r\nwfd_client_rtp_ports\r\n')

    def packet(self, data):
        ts = (self.ts + self.sent*8*90000//RATE) & 0xffffffff
        head = struct.pack('!BBHII', 0x80, 33, self.seq, ts, self.ssrc)
        self.u.sendto(head + data, (self.args.sink, self.port))
        self.sent += len(data)
        self.seq = (self.seq+1) & 0xffff

    def run(self):
        self.hello()
        buf = b''
        until = time.monotonic() + 45
        next_log = 0
        with PATTERN.open('rb') as f:
            while not self.done:
                now = time.monotonic()
                if not self.began and now > until: raise TimeoutError('no PLAY within 45s')
                if self.began and now - self.began >= self.args.seconds:
                    self.req(8, 'SET_PARAMETER', 'wfd_trigger_method: TEARDOWN\r\n')
                    break
                if self.began and now >= self.keep:
                    self.req(16, 'GET_PARAMETER', extra=('Session: '+self.session,))
                    self.keep = now + 12
                wait = .2
                if self.playing:
                    wait = min(.2, max(0, self.start+self.sent*8/RATE-now))
                if select.select([self.c], [], [], wait)[0]:
                    chunk = self.c.recv(8192)
                    if not chunk: raise ConnectionError('sink disconnected')
                    buf += chunk
                    while True:
                        msg = parse(buf)
                        if not msg: break
                        first,h,body,buf = msg
                        self.handle(first,h,body)
                if self.playing and not self.done and time.monotonic() >= self.start+self.sent*8/RATE:
                    data = f.read(MTU)
                    if not data: break
                    self.packet(data)
                    if now>=next_log:
                        log('RTP TS bytes',self.sent)
                        next_log = now+5
        if not self.done:
            deadline = time.monotonic()+3
            while not self.done and time.monotonic()<deadline and select.select([self.c], [], [], .5)[0]:
                chunk = self.c.recv(8192)
                if not chunk: break
                buf += chunk
                while (msg := parse(buf)):
                    first,h,body,buf = msg
                    self.handle(first,h,body)
        log('finished',self.sent)

def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--bind', required=True)
    p.add_argument('--sink', required=True)
    p.add_argument('--port', type=int, default=7236)
    p.add_argument('--seconds', type=int, default=90, choices=range(1,120), metavar='1..119')
    p.add_argument('--audio-none', action='store_true', help='include explicit wfd_audio_codecs: none')
    args = p.parse_args()
    for addr in (args.sink,args.bind):
        if not ipaddress.IPv4Address(addr).is_private or addr == '0.0.0.0': p.error('private unicast address required')
    with socket.socket() as sock, socket.socket(type=socket.SOCK_DGRAM) as udp:
        udp.bind((args.bind,0))
        sock.setsockopt(socket.SOL_SOCKET,socket.SO_REUSEADDR,1)
        sock.bind((args.bind,args.port))
        sock.settimeout(180)
        sock.listen(1)
        log('ready',args.bind,args.port,'expecting',args.sink)
        conn,peer=sock.accept()
        with conn:
            if peer[0]!=args.sink: raise ValueError('wrong peer')
            conn.settimeout(4)
            conn.setsockopt(socket.IPPROTO_TCP,socket.TCP_NODELAY,1)
            Source(conn,udp,args).run()

if __name__ == '__main__': main()
