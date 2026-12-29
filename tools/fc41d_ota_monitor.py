#!/usr/bin/env python3
"""Monitor or start an FC41D update on a bench LAN.

    pip install bleak aioesphomeapi
    python tools/fc41d_ota_monitor.py module.rbl
    python tools/fc41d_ota_monitor.py module.rbl --serve-to MODULE_IP
    python tools/fc41d_ota_monitor.py module.rbl --serve-to MODULE_IP --trigger
    python tools/fc41d_ota_monitor.py image_bk7231n_app.ota.rbl --serve-to MODULE_IP --marsmod
    python tools/fc41d_ota_monitor.py image_bk7231n_app.ota.rbl --serve-to MODULE_IP --marsmod --trigger

--marsmod serves a LibreTiny OTA package. After transfer it checks the module's
ESPHome API on port 6053 against the compilation time in the matching sibling
raw_firmware.bin, or --api-build-time. Set ESPHOME_API_KEY for an encrypted API.
Exit 0 for a matching running build, 2 for transferred but unverified (including
non-ESPHome builds), 1 for a failed transfer. This is not a flash readback.
Use a build with disposable credentials and check the printed SHA-256 against it.

By default the update must be started externally. --trigger requests the update
over BLE on an HMA-1 with MCU V226.5. Without --marsmod, it requires the pinned
stock 202409090159 image. The installed FC41D version is not restricted by this
tool, but the module may reject the image (for example, if it requires a vendor
signature). Have wired recovery available and keep power on. Use a trusted,
isolated LAN: the module downloads over plain HTTP. Close the phone app before
BLE checks. A changed version is not a flash readback.
"""

import argparse
import asyncio
import hashlib
import ipaddress
import os
import re
import secrets
import socket
import struct
import sys
import threading
import time
import zlib
from contextlib import asynccontextmanager, contextmanager
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

from b2500_ble_cmd import FF01, FF02, BleakClient, BleakScanner, frame
from bleak.exc import BleakError

# The stock RBL header identifies the build family, not the BLE version.
STOCK_RELEASES = {
    '0d10d2a4d467a7edf791e35caa3ca6d4de69581f344fdaefa57e4e9ef7adb3a9': '202409090159',
}
HEADER = struct.Struct('<4sII16s24s24sIIIII')


def read_rbl(path, *, marsmod=False):
    # LibreTiny reserves the last 32 KiB of the stock download slot for settings.
    limit = 0xA6000 if marsmod else 0xAE000
    with path.open('rb') as f:
        data = f.read(limit + 1)
    if not HEADER.size < len(data) <= limit:
        raise ValueError('Empty, truncated or oversized FC41D package')
    if data.startswith(b'QLSECFOTA!!!'):
        raise ValueError('Signed packages require the vendor updater; do not strip the signature')
    magic, flags, _, part, build, _, crc, _, raw_size, size, hcrc = HEADER.unpack_from(data)
    if magic != b'RBL\0' or part.split(b'\0', 1)[0] != b'app':
        raise ValueError('Expected an app .rbl, not an MCU image, UF2 or flash dump')
    if not size or len(data) != HEADER.size + size or zlib.crc32(data[:HEADER.size - 4]) != hcrc:
        raise ValueError('Invalid RBL length or header CRC')
    if zlib.crc32(memoryview(data)[HEADER.size:]) != crc:
        raise ValueError('Invalid RBL payload CRC')
    if marsmod:
        if flags != 0x102 or not build.split(b'\0', 1)[0].endswith(b'-bk7231n'):
            raise ValueError('Expected a LibreTiny image_bk7231n_app.ota.rbl')
        if not 0 < raw_size <= 0x108700:  # generic-bk7231n-qfn32 linker limit
            raise ValueError('Unpacked application does not fit the BK7231N app partition')
    elif not build.startswith(b'FC41D'):
        raise ValueError('Expected stock FC41D firmware. Use --marsmod to serve a LibreTiny build.')
    digest = hashlib.sha256(data).hexdigest()
    print(f'{len(data)} bytes, SHA-256 {digest}')
    return data, digest


def load_image(path, expected, *, trigger=False):
    data, digest = read_rbl(path)
    known = STOCK_RELEASES.get(digest)
    if trigger and known != '202409090159':
        raise ValueError('--trigger for a stock image requires the pinned 202409090159 SHA-256')
    if expected and known and expected != known:
        raise ValueError(f'This package is {known}, not {expected}')
    if not known and not (expected and re.fullmatch(r'[0-9]{12}', expected)):
        raise ValueError('Unknown release. Check its SHA-256 with the vendor and specify --expect YYYYMMDDhhmm')
    return data, known or expected


def select_device(discovered):
    choices = []
    for device, adv in discovered.values():
        name = adv.local_name or device.name or ''
        if re.fullmatch(r'HM_B2500_[0-9a-f]{4}', name, re.I):
            choices.append(device)
            print(f'  {len(choices)}. {name}  ({adv.rssi} dBm)')
    if not choices:
        raise ValueError('No B2500 advertising. Disconnect the phone app and try again.')
    answer = input('Select your B2500 by number (Enter cancels): ').strip()
    if not answer:
        return None
    if not answer.isdecimal() or not 1 <= int(answer) <= len(choices):
        raise ValueError('Invalid selection')
    return choices[int(answer) - 1]


@asynccontextmanager
async def connection(device):
    async with BleakClient(device, timeout=12) as client:
        write = client.services.get_characteristic(FF01)
        notify = client.services.get_characteristic(FF02)
        if not write or not notify or write.service_uuid != notify.service_uuid or not write.service_uuid.startswith('0000ff00'):
            raise ValueError('Not a B2500 BLE service')
        replies = asyncio.Queue()
        await client.start_notify(notify, lambda _, data: replies.put_nowait(bytes(data)))
        await asyncio.sleep(1)

        async def request(command, payload, *, attempts=1):
            packet = frame(command, payload)
            for _ in range(attempts):
                await client.write_gatt_char(write, packet, response='write-without-response' not in write.properties)
                deadline = time.monotonic() + 4
                while time.monotonic() < deadline:
                    try:
                        msg = await asyncio.wait_for(replies.get(), deadline - time.monotonic())
                    except asyncio.TimeoutError:
                        break
                    if 5 <= len(msg) <= 255 and msg[3] == command and msg == frame(command, msg[4:-1]):
                        return msg[4:-1]
            raise TimeoutError(f'No valid reply to device command {command:#x}')

        yield request


async def read_versions(request):
    # The first read after connecting may be lost. Never retry a flash request.
    info = await request(0x04, b'\x01', attempts=2)
    version = await request(0x23, b'\x01', attempts=2)
    fields = dict(re.findall(rb'(?:^|[,;])\s*(\w+)=([^,;\x00]+)', info))
    if not fields.get(b'id') or not re.fullmatch(rb'HM[ABFJK]-\d+', fields.get(b'type', b'')):
        raise ValueError('Cannot identify the selected B2500')
    match = re.search(rb'(?<!\d)([0-9]{12})(?!\d)', version)
    if not match:
        raise ValueError('Missing FC41D version in BLE reply')
    return (fields[b'type'], fields[b'id']), match[1].decode(), fields.get(b'version')


async def snapshot(device):
    async with connection(device) as request:
        return await read_versions(request)


async def select_target(expected, *, trigger):
    print('Scanning for B2500 devices...')
    device = select_device(await BleakScanner.discover(timeout=15, return_adv=True))
    if device is None:
        return None
    selected = await snapshot(device)
    identity, before, mcu = selected
    print(f'{identity[0].decode()} reports FC41D {before}. BLE disconnected.')
    if before == expected:
        raise ValueError('Already reports the expected version. BLE cannot verify a same-version reinstall.')
    if trigger:
        if (identity[0], mcu) != (b'HMA-1', b'226.5'):
            raise ValueError('--trigger only supports HMA-1 with MCU V226.5')
        target = expected or 'marsmod'
        print('Experimental update over plain HTTP. Use an isolated LAN. Failure can need wired recovery.')
        if input(f'Type UPDATE {target} to flash the selected module: ').strip() != f'UPDATE {target}':
            print('Cancelled. No update requested.')
            return None
    return device, selected


async def trigger_update(device, selected, endpoint):
    host, port, path = endpoint
    sent = False
    try:
        async with connection(device) as request:
            if await read_versions(request) != selected:
                raise ValueError('Device identity or firmware changed since confirmation; update cancelled')
            # V226.5 forwards this address to QWLANOTA, which takes its port
            # after the URL, not in the HTTP authority.
            payload = b'\xaa' + f'http://{host}{path},{port}'.encode('ascii')
            if len(payload) > 128:
                raise ValueError('FC41D download address too long')
            sent = True
            result = await asyncio.wait_for(request(0x24, payload), 10)
            if result == b'\x00':
                raise ValueError('B2500 rejected the update. Check that the module is connected to Wi-Fi.')
            if result == b'\x01':
                print('B2500 accepted the request. Installation is not yet confirmed.')
                return
    except (BleakError, OSError, asyncio.TimeoutError):
        if not sent:
            raise
    print('No definite acknowledgement. Keeping the server up and monitoring without resending.')


@contextmanager
def serve(image, peer, port, *, sent=None):
    if peer is None:
        yield
        return
    if not peer.is_private or peer.is_unspecified or peer.is_multicast:
        raise ValueError('--serve-to must be a private LAN address')
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as route:
        route.connect((str(peer), port))
        local = route.getsockname()[0]
    path = '/' + secrets.token_hex(12) + '.rbl'

    class ImageHandler(BaseHTTPRequestHandler):
        protocol_version = 'HTTP/1.1'
        timeout = 90

        def log_message(self, *args):
            pass  # Don't put peer addresses or URLs in logs.

        def do_GET(self):
            if self.path != path:
                self.send_error(404)
                return
            self.send_response(200)
            self.send_header('Content-Type', 'application/octet-stream')
            self.send_header('Content-Length', str(len(image)))
            self.send_header('Connection', 'keep-alive')
            self.end_headers()
            view = memoryview(image)
            try:
                for offset in range(0, len(view), 4096):
                    chunk = view[offset:offset + 4096]
                    self.wfile.write(chunk)
                    print(f'\rHTTP sent: {offset + len(chunk)}/{len(view)} bytes', end='', flush=True)
            except OSError:
                print('\nTransfer interrupted. Installation not confirmed.')
                return
            print('\nHTTP response sent. This does not confirm installation.')
            if sent is not None:
                self.close_connection = True
                sent.set()

    class BenchServer(ThreadingHTTPServer):
        def verify_request(self, request, address):
            return address[0] == str(peer)

    with BenchServer((local, port), ImageHandler) as server:
        thread = threading.Thread(target=server.serve_forever, daemon=True)
        thread.start()
        try:
            yield local, server.server_port, path
        finally:
            server.shutdown()
            thread.join()


async def trigger_marsmod(endpoint):
    target = await select_target(None, trigger=True)
    if target is None:
        return False
    await trigger_update(*target, endpoint)
    return True


def build_time(path, image):
    """Match LibreTiny's raw build output to this RBL before trusting its timestamp."""
    raw = path.with_name('raw_firmware.bin')
    digest, size = HEADER.unpack_from(image)[7:9]
    try:
        if raw.stat().st_size != size:
            return None
        data = raw.read_bytes()
    except FileNotFoundError:
        return None
    # The RBL raw-image checksum is FNV-1a, not the packed payload CRC.
    checksum = 2166136261
    for byte in data:
        checksum = ((checksum ^ byte) * 16777619) & 0xFFFFFFFF
    if checksum != digest:
        return None
    times = set(re.findall(rb'20\d\d-\d\d-\d\d \d\d:\d\d:\d\d [+-]\d{4}\x00', data))
    if len(times) == 1:
        return times.pop()[:-1].decode()
    return None


async def verify_boot(peer, expected, deadline):
    from aioesphomeapi import (
        APIClient, APIConnectionError, InvalidAuthAPIError, InvalidEncryptionKeyAPIError, RequiresEncryptionAPIError,
    )

    async def probe():
        client = APIClient(str(peer), 6053, None, noise_psk=os.environ.get('ESPHOME_API_KEY'))
        try:
            await client.connect(login=True, log_errors=False)
            return await client.device_info()
        finally:
            client.force_disconnect()

    print(f'Waiting for ESPHome build {expected} on the download peer...')
    while (remaining := deadline - time.monotonic()) > 0:
        try:
            info = await asyncio.wait_for(probe(), min(remaining, 8))
        except (InvalidAuthAPIError, InvalidEncryptionKeyAPIError, RequiresEncryptionAPIError, ValueError):
            print('ESPHome authentication failed. Check ESPHOME_API_KEY.')
            return False
        except (APIConnectionError, OSError, asyncio.TimeoutError):
            pass  # The module may still be rebooting or reconnecting to Wi-Fi.
        else:
            if info.compilation_time == expected:
                print(f'ESPHome API confirmed the running build: {expected}.')
                return True
        await asyncio.sleep(min(3, max(0, deadline - time.monotonic())))
    print('No matching ESPHome build confirmed before timeout.')
    return False


def serve_marsmod(args):
    image, _ = read_rbl(args.image, marsmod=True)
    expected = args.api_build_time or build_time(args.image, image)
    if not expected:
        print('No matching ESPHome build metadata. Transfer only; verification will be unavailable.')
    print('Plain HTTP: only serve a trusted bench build with disposable credentials.')
    sent = threading.Event()
    with serve(image, args.serve_to, args.port, sent=sent) as endpoint:
        if args.trigger:
            if not asyncio.run(trigger_marsmod(endpoint)):
                return 1
        else:
            host, port, path = endpoint
            print(f'Bench download: http://{host}:{port}{path}', flush=True)
        deadline = time.monotonic() + args.timeout
        if not sent.wait(args.timeout):
            print('Timed out without a complete HTTP response. Installation not confirmed.')
            return 1
    if expected:
        try:
            if asyncio.run(verify_boot(args.serve_to, expected, deadline)):
                return 0
        except ImportError:
            print('Install aioesphomeapi to verify the running build.')
    print('Transferred but unverified. Do not interrupt a possible update.')
    return 2


async def monitor(device, identity, before, expected, timeout):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            found, current, _ = await asyncio.wait_for(snapshot(device), deadline - time.monotonic())
        except (BleakError, OSError, asyncio.TimeoutError):
            print('Waiting for BLE to return. Leave the module powered.')
        else:
            if found != identity:
                raise ValueError('Device identity changed; refusing to attribute this result to the selected battery')
            if current == expected and current != before:
                print(f'Confirmed FC41D version change: {before} -> {current}')
                return 0
            if current != before:
                raise ValueError(f'Unexpected FC41D version {current}; expected {expected}')
            print(f'Still reporting {current}.')
        await asyncio.sleep(min(5, max(0, deadline - time.monotonic())))
    print('Timed out. No version change confirmed. Do not interrupt a possible update.')
    return 1


async def main(args):
    image, expected = load_image(args.image, args.expect, trigger=args.trigger)
    print(f'Expected FC41D release: {expected}.')
    target = await select_target(expected, trigger=args.trigger)
    if target is None:
        return 0
    device, selected = target
    identity, before, _ = selected
    with serve(image, args.serve_to, args.port) as endpoint:
        if args.trigger:
            await trigger_update(device, selected, endpoint)
            await asyncio.sleep(10)  # Leave BLE idle during the handoff to Wi-Fi.
        else:
            if endpoint:
                host, port, path = endpoint
                print(f'Bench download: http://{host}:{port}{path}', flush=True)
            input('Start the update externally. Release the app BLE connection, then press Enter to monitor: ')
        return await monitor(device, identity, before, expected, args.timeout)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('image', type=Path)
    parser.add_argument('--expect', help='expected 12-digit FC41D release for an unrecognized stock image')
    parser.add_argument('--serve-to', type=ipaddress.IPv4Address, help='serve to this module IP on an isolated LAN')
    parser.add_argument('--trigger', action='store_true', help='request the update over BLE after confirmation')
    parser.add_argument('--marsmod', action='store_true', help='serve a LibreTiny OTA image and verify ESPHome boot when possible')
    parser.add_argument('--api-build-time', help='expected ESPHome compilation time if raw_firmware.bin is unavailable')
    parser.add_argument('--port', type=int, default=8080, help='HTTP port (default: 8080)')
    parser.add_argument('--timeout', type=int, default=240, help='seconds to wait for transfer and boot verification')
    args = parser.parse_args()
    if (args.trigger or args.marsmod) and not args.serve_to:
        parser.error('--trigger and --marsmod each require --serve-to MODULE_IP')
    if args.api_build_time and not args.marsmod:
        parser.error('--api-build-time requires --marsmod')
    if args.marsmod and args.expect:
        parser.error('--expect is for stock firmware only')
    if args.trigger and args.timeout < 180:
        parser.error('--trigger requires at least 180 seconds for download and reboot')
    if args.timeout <= 0 or not 1 <= args.port <= 65535:
        parser.error('timeout must be positive and port must be 1..65535')
    try:
        sys.exit(serve_marsmod(args) if args.marsmod else asyncio.run(main(args)))
    except (BleakError, OSError, ValueError, asyncio.TimeoutError) as exc:
        sys.exit(f'Monitor stopped: {exc}')
    except (EOFError, KeyboardInterrupt):
        sys.exit('Monitor stopped. Stopping this script does not cancel an update.')
