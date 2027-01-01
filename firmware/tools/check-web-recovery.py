#!/usr/bin/env python3
"""Read-only HTTP load check, optionally reconnecting via the local serial ! command.

Never starts radio/audio. Writes measurements, not response bodies or credentials.
Example: python3 firmware/tools/check-web-recovery.py --host 192.168.31.171 --rounds 30
Add --serial PORT --reconnect-cycles 5 to exercise stop/reconnect on an idle device.
"""
import argparse
import json
import os
from pathlib import Path
import time
import urllib.request


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--host', required=True)
    p.add_argument('--rounds', type=int, default=30)
    p.add_argument('--serial')
    p.add_argument('--reconnect-cycles', type=int, default=0)
    p.add_argument('--output', type=Path, default=Path('firmware/build/hardware-validation/web-recovery.json'))
    args = p.parse_args()
    if args.rounds < 0 or args.reconnect_cycles < 0:
        p.error('round and reconnect counts must be nonnegative')
    if args.reconnect_cycles and not args.serial:
        p.error('--reconnect-cycles requires --serial')
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    results = {'host': args.host, 'samples': [], 'requests': [], 'reconnects': []}

    def get(path):
        start = time.monotonic()
        measurement = {'path': path}
        try:
            with opener.open('http://' + args.host + path, timeout=3) as response:
                data = response.read()
                measurement.update(status=response.status, bytes=len(data))
                return data
        except Exception as exc:
            measurement['error'] = str(exc)
            raise
        finally:
            measurement['seconds'] = round(time.monotonic()-start, 3)
            results['requests'].append(measurement)

    def sample(label):
        data = json.loads(get('/api/diagnostics'))
        results['samples'].append({'label': label, **data})
        print(label, json.dumps(data), flush=True)
        assert data['webListening'] and data['routeRegistrations'] == 1
        if len(results['samples']) > 1:
            assert data['uptimeMs'] >= results['samples'][-2]['uptimeMs'], 'Device reset during check'
        return data

    args.output.parent.mkdir(parents=True, exist_ok=True)
    serial_port = None

    def serial_sample(label):
        serial_port.read(serial_port.in_waiting)
        serial_port.write(b'?')
        deadline = time.monotonic() + 2
        data = bytearray()
        while time.monotonic() < deadline:
            data.extend(serial_port.read(serial_port.in_waiting or 1))
            for line in data.splitlines():
                try:
                    snapshot = json.loads(line)
                except (ValueError, UnicodeDecodeError):
                    continue
                if isinstance(snapshot, dict) and 'networkInits' in snapshot:
                    results.setdefault('serialSamples', []).append({'label': label, **snapshot})
                    print('serial-' + label, json.dumps(snapshot), flush=True)
                    return snapshot
        raise RuntimeError('No USB diagnostic response within 2 seconds')

    try:
        if args.serial:
            import serial
            serial_port = serial.Serial(port=None, baudrate=115200, timeout=.2)
            serial_port.dtr = False
            serial_port.rts = False
            serial_port.port = args.serial
            serial_port.open()
            if os.name == 'posix':
                import termios
                attributes = termios.tcgetattr(serial_port.fileno())
                attributes[2] &= ~termios.HUPCL
                termios.tcsetattr(serial_port.fileno(), termios.TCSANOW, attributes)
            # Opening USB Serial/JTAG can reset some hosts/devices. Establish the
            # baseline after boot, and keep this one connection for all cycles.
            deadline = time.monotonic() + 40
            while True:
                serial_port.read(serial_port.in_waiting)
                try:
                    initial = sample('initial')
                    if not initial['reconnecting'] and not initial['ntpSyncing']:
                        break
                    if time.monotonic() > deadline:
                        raise RuntimeError('Network did not settle after boot')
                    time.sleep(1)
                except Exception:
                    if time.monotonic() > deadline:
                        raise
                    time.sleep(1)
        else:
            initial = sample('initial')
        if serial_port:
            serial_sample('initial')
        for n in range(args.rounds):
            for path in ('/', '/style.css', '/app.js', '/api/status'):
                get(path)
            if n % 10 == 9:
                assert get('/api/screenshot').startswith(b'BM')
                sample('load-' + str(n+1))
        if args.reconnect_cycles:
            for cycle in range(args.reconnect_cycles):
                before = sample('before-reconnect-' + str(cycle+1))
                serial_port.write(b'!')
                start = time.monotonic()
                deadline = start + 30
                while time.monotonic() < deadline:
                    time.sleep(1)
                    serial_port.read(serial_port.in_waiting)
                    try:
                        after = json.loads(get('/api/diagnostics'))
                    except Exception:
                        continue
                    if (after['networkInits'] > before['networkInits'] and
                            after['webListening'] and not after['reconnecting'] and not after['ntpSyncing']):
                        assert after['routeRegistrations'] == 1
                        results['reconnects'].append({'cycle': cycle+1, 'seconds': round(time.monotonic()-start, 3)})
                        sample('after-reconnect-' + str(cycle+1))
                        break
                else:
                    raise RuntimeError('Reconnect did not settle within 30 seconds')
        time.sleep(2)
        final = sample('final')
        assert final['uptimeMs'] >= initial['uptimeMs'], 'Device reset during check'
        results['ok'] = True
        print('Completed', len(results['requests']), 'HTTP requests and', len(results['reconnects']), 'reconnects', flush=True)
    except Exception as exc:
        results['ok'] = False
        results['error'] = str(exc)
        if serial_port:
            try:
                serial_sample('failure')
            except Exception as serial_error:
                results['serialError'] = str(serial_error)
        raise
    finally:
        if serial_port:
            serial_port.close()
        args.output.write_text(json.dumps(results, indent=2) + '\n')

if __name__ == '__main__':
    main()
