#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Run the local graphic checks inside accelp-wayland with a fresh Chromium."""
import argparse
from collections import Counter
import fcntl
import http.server
import json
import os
import re
from pathlib import Path
import socket
import subprocess
import tempfile
import threading
import time

HERE = Path(__file__).resolve().parent
PAGES = {'/iris.html': HERE / 'iris.html', '/webcodecs.html': HERE.parent / 'webcodecs.html'}


class Pages(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        page = PAGES.get(self.path)
        if not page:
            self.send_error(404)
            return
        data = page.read_bytes()
        self.send_response(200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def log_message(self, *args):
        pass


class Pipe:
    """One browser we own, on a private pipe. No debugging TCP listener."""
    def __init__(self, profile, log, opts):
        self.socket, child = socket.socketpair()
        self.number = 0
        self.buf = b''
        self.media = set()
        self.crashed = False
        flags = ['--remote-debugging-pipe', '--user-data-dir=' + profile, '--no-first-run',
                 '--no-default-browser-check', '--disable-background-networking',
                 '--enable-logging=stderr', '--vmodule=media_log=2,vaapi_video_encode_accelerator=1']
        if not opts.default:
            flags += ['--use-webgpu-adapter=vulkan',
                      '--enable-features=ForceEnableWebGpuInterop,AcceleratedVideoEncoder']
        with child:
            fd = fcntl.fcntl(child, fcntl.F_DUPFD_CLOEXEC, 5)
            try:
                self.proc = subprocess.Popen(
                    ['bash', '-c', 'exec 3<&"$1" 4>&"$1"; shift; exec "$@"', 'pipe', str(fd),
                     opts.browser, *flags, 'about:blank'], pass_fds=(fd,),
                    stdout=log, stderr=log, stdin=subprocess.DEVNULL)
            finally:
                os.close(fd)

    def call(self, method, tab=None, **args):
        cmd = {'id': self.number + 1, 'method': method, 'params': args}
        if tab is not None:
            cmd['sessionId'] = tab
        self.number += 1
        self.socket.sendall(json.dumps(cmd).encode() + b'\0')
        limit = time.monotonic() + 25
        while True:
            while b'\0' not in self.buf:
                left = limit - time.monotonic()
                if left <= 0:
                    raise TimeoutError(method)
                self.socket.settimeout(left)
                part = self.socket.recv(65536)
                if not part:
                    raise RuntimeError('browser pipe closed')
                self.buf += part
            raw, self.buf = self.buf.split(b'\0', 1)
            message = json.loads(raw)
            event = message.get('method', '')
            if event in ('Inspector.targetCrashed', 'Target.targetCrashed'):
                self.crashed = True
            if event.startswith('Media.'):
                for driver in ('VaapiVideoEncodeAccelerator', 'VaapiVideoDecoder', 'VpxVideoDecoder',
                               'FFmpegVideoDecoder', 'Dav1dVideoDecoder', 'GpuVideoDecoder'):
                    if driver.encode() in raw:
                        self.media.add(driver)
            if message.get('id') == self.number:
                if 'error' in message:
                    raise RuntimeError((method, message['error'].get('code')))
                return message['result']

    def run(self, port, page, var):
        target = self.call('Target.createTarget', url='about:blank')['targetId']
        tab = self.call('Target.attachToTarget', targetId=target, flatten=True)['sessionId']
        self.call('Media.enable', tab)
        self.call('Page.navigate', tab, url=f'http://127.0.0.1:{port}/{page}')
        limit = time.monotonic() + 90
        while time.monotonic() < limit:
            data = self.call('Runtime.evaluate', tab, expression='window.' + var,
                             returnByValue=True)['result'].get('value') or {}
            if data.get('done'):
                self.call('Target.closeTarget', targetId=target)
                return data
            time.sleep(0.15)
        raise TimeoutError(page)

    def close(self):
        try:
            if self.proc.poll() is None:
                self.call('Browser.close')
        except (OSError, RuntimeError):
            pass
        finally:
            self.socket.close()
            try:
                self.proc.wait(10)
            except subprocess.TimeoutExpired:
                self.proc.terminate()
                self.proc.wait(5)


def run(opts):
    if os.geteuid() == 0 or not os.environ.get('WAYLAND_DISPLAY'):
        raise RuntimeError('Use accelp-wayland with an ordinary render-group account')
    log = Path('chrome.log')
    with http.server.HTTPServer(('127.0.0.1', 0), Pages) as httpd, \
            tempfile.TemporaryDirectory(dir=os.environ['TMPDIR']) as profile, log.open('wb') as out:
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        pipe = Pipe(profile, out, opts)
        try:
            port = httpd.server_port
            graphics = pipe.run(port, 'iris.html', 'conclusion')
            gpu = pipe.call('SystemInfo.getInfo')['gpu']
            states = {k: gpu['featureStatus'].get(k) for k in
                      ('gpu_compositing', 'rasterization', 'webgl', 'webgpu',
                       'video_decode', 'video_encode')}
            print('browser graphics', json.dumps(graphics), flush=True)
            print('browser acceleration', json.dumps(states), flush=True)
            video = {}
            if opts.video:
                video = pipe.run(port, 'webcodecs.html', 'gpupResults')['codecs']
                print('browser video', json.dumps(video), flush=True)
        finally:
            pipe.close()
            httpd.shutdown()

    lines = log.read_text(errors='replace')
    for name in ('VaapiVideoEncodeAccelerator', 'VaapiVideoDecoder'):
        if name in lines:
            pipe.media.add(name)
    print('browser media', sorted(pipe.media))
    if pipe.crashed or any(s in lines for s in ['GPU process exited', 'GPU process crashed', 'FATAL:']):
        raise RuntimeError('Chromium process failure')
    if not (graphics.get('glSamples', 0) >= 4 and graphics.get('stencilDraws') == 32 and graphics.get('webglPixel') == [51,102,204,255]
            and graphics.get('webgpu') and graphics.get('webgpuDraw')
            and graphics.get('canvasPixel') == [0,255,0,255] and not graphics['gpu'][2]
            and 'intel' in graphics['gpu'][0].lower() and (opts.default or graphics.get('core'))
            and (not graphics.get('core') or graphics.get('peer'))):
        raise RuntimeError('GPU pixel or adapter check failed')
    if any(not (states[k] or '').startswith('enabled') for k in
           ('gpu_compositing', 'rasterization', 'webgl')):
        raise RuntimeError('hardware compositing or rendering unavailable')
    if opts.video:
        codecs = {'avc1': 'AVC', 'av01': 'AV1', 'vp09': 'VP9'}
        expected = Counter()
        decoded = []
        if len(video) != 7 or 'VaapiVideoEncodeAccelerator' not in pipe.media:
            raise RuntimeError('missing WebCodecs case or VA encoder')
        for key, result in video.items():
            if result['status'] != 'pass' or not result['decoded']:
                raise RuntimeError('WebCodecs mismatch for ' + key)
            expected[codecs[key[:4]]] += result['decoded']
            if 'software decode' not in key:
                decoded.append(result['decoded'])
        actual = Counter()
        for name, count in re.findall(r'native-VA (AVC|AV1|VP9) encoded=(\d+)', lines):
            actual[name] += int(count)
        counts = [int(n) for n in re.findall(r'native-video completed=(\d+) .*? downloads=0\b', lines)]
        print('browser hardware', dict(actual), 'VA decode counts', counts)
        if expected != actual or len(decoded) != 3 or sorted(counts) != sorted(decoded):
            raise RuntimeError('missing hardware codec frames or unexpected readback')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--browser', default='chromium')
    parser.add_argument('--default', action='store_true', help='Use the distribution startup defaults')
    parser.add_argument('--video', action='store_true', help='Also test WebCodecs round trips')
    run(parser.parse_args())
