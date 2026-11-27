#!/usr/bin/env python3
"""Guarded standalone WBI invalidation for ZV-E10 Custom LUT (2.02 / 2.03).

Ported from ZV-E10-5GHz-WiFi-Unlock without any Wi-Fi library or Backup
property prerequisites, so LUT-only cameras can invalidate a stale factory
Warm Boot Image (nflasha5 / WBI1) and trigger a true cold boot.

Uses only the Sony ud_wbi_drop.elf utility tested on ZV-E10 2.02 and 2.03.
No general block writer or automatic restore is exposed.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import struct
import sys
import uuid

ROOT = Path(__file__).resolve().parent.parent
SIZE = 60 * 1024 * 1024
DEVICE = '/dev/nflasha5'
TOOL_HASH = 'f2a5b27a0c11d55a612d61e61e82c55278efb744052ecb8ec2cbbd8851d0ea6e'
CONFIG = (
    b'# start address,size,type,flag\n'
    b'0x00010000,0x007F0000,0x00000001,0xFFFFFFFF\n'
    b'0x00800000,0x01400000,0x00000001,0xFFFFFFFF\n'
    b'0x01C00000,0x03000000,0x00000001,0xFFFFFFFF\n'
    b'0x04C00000,0x00C00000,0x00000000,0xFFFFFFFF\n'
    b'0x05800000,0x03C00000,0x00000002,0xFFFFFFFF\n'
)
CONFIG_HASH = '9bb1cba13c10ce88bd88d054dc49a823b3b1409ce6dfbeaeaa180f31d22744a8'
SYSTEMS = {
    b'30110_05.2025031501': ('2.02', 21305456, 'bc0deb2f0e94218752e42ce6f5a3576d7456971eb63fbde705ffbd9b3a7fdeea'),
    b'30110_06.2026060501': ('2.03', 21305528, 'cfdc59b94fa56116e9d99154ca03a2c1aaf6039dd272679b78b0b76e21c722ac'),
}

common = None
jiritsu_read_file = None


def _ensure_toolkit(toolkit_dir=None):
    global common, jiritsu_read_file
    if common is not None and jiritsu_read_file is not None:
        return
    base = Path(toolkit_dir) if toolkit_dir else Path(os.environ.get('ZVE10_TOOLKIT', ROOT / 'vendor/zv-e10-toolkit'))
    host = base.resolve() / 'linux/host'
    if not (host / 'zve10_common.py').is_file():
        raise SystemExit('Set ZVE10_TOOLKIT (or --toolkit) to your zv-e10-toolkit checkout; see docs/wbi.md')
    if str(host) not in sys.path:
        sys.path.insert(0, str(host))
    import zve10_common as _common
    from zve10_read_file_jiritsu import read_file as _jiritsu_read_file
    common = _common
    jiritsu_read_file = _jiritsu_read_file


def sha(data):
    return hashlib.sha256(data).hexdigest()


def validate_tool(data):
    if len(data) != 6200 or sha(data) != TOOL_HASH:
        raise ValueError('Unknown Sony ud_wbi_drop.elf size/hash; STOP')


def validate_partition(partitions, geometry, node=None):
    rows = [r.split() for r in partitions.splitlines() if r.split() and r.split()[-1] == 'nflasha5']
    if len(rows) != 1 or len(rows[0]) != 4 or rows[0][2] != '61440':
        raise ValueError('WBI partition missing, ambiguous or wrong size; STOP')
    major, minor = rows[0][:2]
    if geometry.split() != [major + ':' + minor, '180224', '122880']:
        raise ValueError('WBI device identity/start/size mismatch; STOP')
    if node is not None and not re.search(
        r'^b\S*\s+.*\s' + re.escape(major) + r',\s*' + re.escape(minor) + r'\s.* /dev/nflasha5\s*$',
        node.strip(),
    ):
        raise ValueError('WBI block node major/minor mismatch; STOP')
    return {'device': DEVICE, 'dev': major + ':' + minor, 'start': 0x05800000, 'bytes': SIZE}


def validate_state(data):
    if len(data) != SIZE:
        raise ValueError('Wrong full WBI size; STOP')
    if data[:512] == bytes(512):
        return 'already-invalid'
    if data[:4] != b'WBI1':
        raise ValueError('Unknown WBI header; no write')
    return 'valid'


def validate_backups(first, second):
    if len(first) != SIZE or len(second) != SIZE:
        raise ValueError('Wrong full WBI backup size; STOP')
    if sha(first) != sha(second) or first != second:
        raise ValueError('Double WBI backups differ; no write')
    return validate_state(first)


def validate_after(before, after):
    if len(before) != SIZE or len(after) != SIZE:
        raise RuntimeError('Wrong WBI readback size; STOP, preserve evidence')
    if after[:512] != bytes(512) or after[512:] != before[512:]:
        raise RuntimeError('WBI write differs outside expected first 512 bytes or header is not zero; STOP, no automatic restore')


def run(camera, cmd):
    result = common.command(camera.dev, 'wbi', cmd, 60)
    if result['exit_code'] != 0:
        raise RuntimeError(str(result))
    return result['output']


def read_file(camera, path):
    common.set_terminal_timeout(camera, 30000)
    status, data = common.read_path(camera, path)
    if status not in (0, 1) or data is None:
        raise RuntimeError('FileControl read failed: ' + path)
    return bytes(data)


def check_firmware(camera):
    versions = [read_file(camera, '/version.txt') for _ in range(2)]
    if versions[0] not in SYSTEMS or versions[0] != versions[1]:
        raise ValueError('Require two matching known ZV-E10 2.02/2.03 system versions; STOP: ' + repr(versions))
    if versions[0] == b'30110_06.2026060501' and not hasattr(camera, '_jiritsu_backend'):
        raise ValueError('System 2.03 requires the toolkit Jiritsu backend')
    return versions[0]


def upload_verified(camera, path, data, readback=None):
    if not path.startswith('/tmp/jiritsu/zve10-wbi-') or '..' in path or '\0' in path:
        raise ValueError('Upload is restricted to WBI temporary files')
    if not data or len(data) > 65536:
        raise ValueError('Only small helpers/configuration files may be uploaded')
    for code, payload in ((15, b'\0' + path.encode('ascii') + b'\0'),
                          (16, b'\0\xff\0' + data)):
        response = camera._sendAdjustControlPacket(0x1001, code, payload)
        if len(response) < 4:
            raise RuntimeError('Short Jiritsu upload response; STOP')
        status = struct.unpack_from('<I', response)[0]
        if status:
            raise RuntimeError('Jiritsu command %d failed: 0x%08x; STOP' % (code, status))
    reader = readback or jiritsu_read_file
    if reader(camera, path, 65536) != data:
        raise RuntimeError('Helper upload mismatch; STOP before execution')


def save_private(folder, name, data):
    fd = os.open(folder / name, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(fd, 'wb') as f:
        f.write(data)
        f.flush()
        os.fsync(f.fileno())
    (folder / name).chmod(0o600)
    if common is not None:
        common.restore_owner(folder / name)


def boot_check(camera):
    log = common.command(
        camera.dev,
        'wbi_boot_log',
        'busybox dmesg | busybox grep -i -E "WARMBOOT|liro resume"',
        60,
    )
    if log['exit_code'] not in (0, 1) or (log['exit_code'] == 1 and log['output'].strip()):
        raise RuntimeError('Boot-log check failed; STOP: ' + str(log))
    markers = [line.strip() for line in log['output'].splitlines() if line.strip()]
    warm = any('WARMBOOT' in line.upper() for line in markers)
    return {
        'warm_resume': warm,
        'warm_resume_markers': markers,
        'assessment': (
            'WARMBOOT line present; camera resumed from the warm boot image (WBI)'
            if warm
            else 'no WARMBOOT line; cold boot'
        ),
    }


def identity(camera, folder):
    """Verify ZV-E10 2.02/2.03 system, libObj.so fingerprint, and nflasha5 geometry."""
    evidence = {}
    try:
        system = check_firmware(camera)
        label, model_size, model_hash = SYSTEMS[system]
        evidence['system'] = system.decode('ascii')
        model_library = read_file(camera, '/usr/lib/libObj.so')
        evidence['libObj'] = {'bytes': len(model_library), 'sha256': sha(model_library)}
        if len(model_library) != model_size or sha(model_library) != model_hash:
            raise ValueError('ZV-E10 model/system library fingerprint mismatch; STOP')
        evidence['partitions'] = run(camera, 'busybox cat /proc/partitions')
        evidence['geometry'] = run(
            camera,
            'busybox cat /sys/class/block/nflasha5/dev /sys/class/block/nflasha5/start /sys/class/block/nflasha5/size',
        )
        run(camera, 'test -b /dev/nflasha5 && test ! -L /dev/nflasha5')
        evidence['node'] = run(camera, 'busybox ls -l /dev/nflasha5')
        return dict(validate_partition(evidence['partitions'], evidence['geometry'], evidence['node']),
                    displayed_firmware=label)
    except Exception as exc:
        evidence['error'] = repr(exc)
        raise
    finally:
        save_private(
            folder,
            'wbi-identity-' + uuid.uuid4().hex + '.json',
            (json.dumps(evidence, indent=2) + '\n').encode(),
        )


def read_partition(camera, folder, name):
    """Bounded streaming toolkit backend read, preserving partial data on failure."""
    path = folder / name

    class Sink:
        size = 0

        def write(self, data):
            if self.size + len(data) > SIZE:
                raise RuntimeError('WBI read exceeds capacity; STOP')
            output.write(data)
            self.size += len(data)

    with path.open('xb') as output:
        path.chmod(0o600)
        if common is not None:
            common.restore_owner(path)
        sink = Sink()
        common.set_terminal_timeout(camera, 30000)
        status, _ = common.read_path(camera, DEVICE, sink)
        output.flush()
        os.fsync(output.fileno())
    if status not in (0, 1) or sink.size != SIZE:
        raise RuntimeError('Incomplete WBI read; saved partial evidence: ' + str(path))
    return path.read_bytes()


def dispatch(camera, req, folder, allow_write):
    action = req.get('action')
    if action == 'boot-check':
        check_firmware(camera)
        return boot_check(camera)
    if action not in ('wbi-status', 'wbi-prepare', 'wbi-drop'):
        raise ValueError('Unknown action: ' + repr(action))

    token = uuid.uuid4().hex
    report = {'action': action, 'token': token, 'write_attempted': False}
    prefix = 'wbi-' + token

    def record():
        save_private(folder, prefix + '-result.json', (json.dumps(report, indent=2) + '\n').encode())

    try:
        if action == 'wbi-status':
            report['read_only'] = True
            report['identity'] = identity(camera, folder)
            data = read_partition(camera, folder, prefix + '-status.bin')
            report['wbi_sha256'] = sha(data)
            report['status'] = validate_state(data)
            report['boot'] = boot_check(camera)
            record()
            return report

        if action == 'wbi-prepare':
            if req.get('model') != 'ZV-E10' or req.get('displayed_firmware') not in ('2.02', '2.03'):
                raise ValueError('Owner must confirm first-generation ZV-E10 and displayed system 2.02/2.03')
            tool = Path(req['sony_tool']).read_bytes()
            validate_tool(tool)
            report['identity'] = identity(camera, folder)
            if report['identity'].get('displayed_firmware', req['displayed_firmware']) != req['displayed_firmware']:
                raise ValueError('Displayed firmware differs from the checked system')
            first = read_partition(camera, folder, prefix + '-read1.bin')
            second = read_partition(camera, folder, prefix + '-read2.bin')
            report['backup_sha256'] = [sha(first), sha(second)]
            report['status'] = validate_backups(first, second)
            report['warning'] = (
                'Next action writes eMMC: invalidate ONLY the first 512 bytes of nflasha5. '
                'Keep both full backups; recovery is not automatic.'
            )
            report['confirmation'] = 'INVALIDATE WBI ' + sha(first)
            record()
            return report

        if not allow_write:
            raise ValueError('WBI write requires --owner-authorized-write and separate explicit confirmation')
        prepared = req.get('prepared', '')
        if not re.fullmatch(r'[0-9a-f]{32}', prepared):
            raise ValueError('Invalid WBI preparation token')
        base = 'wbi-' + prepared
        previous = json.loads((folder / (base + '-result.json')).read_text(encoding='utf-8'))
        if previous.get('action') != 'wbi-prepare' or previous.get('status') != 'valid':
            raise ValueError('Preparation not valid or WBI already invalid; no write')
        if req.get('confirm_emmc_write') != previous['confirmation'] or req.get('recovery_ready') is not True:
            raise ValueError('Explain eMMC risk, obtain owner confirmation and verify recovery readiness first')
        tool = Path(req['sony_tool']).read_bytes()
        validate_tool(tool)
        report['identity'] = identity(camera, folder)
        if report['identity'] != previous['identity']:
            raise ValueError('Device identity changed since preparation; STOP')
        first = (folder / (base + '-read1.bin')).read_bytes()
        second = (folder / (base + '-read2.bin')).read_bytes()
        if validate_backups(first, second) != 'valid' or [sha(first), sha(second)] != previous['backup_sha256']:
            raise ValueError('Prepared backups changed or WBI already invalid; no write')
        current = read_partition(camera, folder, prefix + '-prewrite.bin')
        if current != first:
            raise ValueError('WBI changed since double backup; no write')
        # Exclusive marker prevents retries after ANY possibly completed write.
        save_private(folder, base + '-consumed.json', json.dumps({'attempt': token}).encode())
        remote = '/tmp/jiritsu/zve10-wbi-' + token
        run(camera, 'busybox mkdir -p /tmp/jiritsu')
        run(camera, 'busybox mkdir ' + remote)
        try:
            upload_verified(camera, remote + '/ud_wbi_drop.elf', tool)
            if sha(CONFIG) != CONFIG_HASH:
                raise RuntimeError('Internal WBI configuration hash mismatch; no execution')
            upload_verified(camera, remote + '/partinf.conf', CONFIG)
            if identity(camera, folder) != report['identity']:
                raise ValueError('Device identity changed before execution; no write')
            run(camera, 'busybox chmod 700 ' + remote + '/ud_wbi_drop.elf')
            report['write_attempted'] = True
            execution_error = None
            try:
                report['sony_output'] = run(camera, 'cd ' + remote + ' && ./ud_wbi_drop.elf partinf.conf')
            except Exception as exc:
                execution_error = exc
                report['execution_error'] = repr(exc)
            after = read_partition(camera, folder, prefix + '-after.bin')
            report['after_sha256'] = sha(after)
            validate_after(first, after)
            if execution_error:
                raise RuntimeError(
                    'Sony command failed despite expected readback; review evidence before continuing'
                ) from execution_error
            if report['sony_output'].strip() != '[UD_WBI_DROP] /dev/nflasha5 wbi_drop':
                raise RuntimeError('Unexpected Sony output; readback saved, STOP')
            report['status'] = 'invalidated; full readback verified, only first 512 bytes zeroed'
        finally:
            cleanup_errors = []
            for command in (
                'busybox rm -f ' + remote + '/ud_wbi_drop.elf ' + remote + '/partinf.conf',
                'busybox rmdir ' + remote,
            ):
                try:
                    run(camera, command)
                except Exception as exc:
                    cleanup_errors.append(repr(exc))
            if cleanup_errors:
                report['cleanup_errors'] = cleanup_errors
                if sys.exc_info()[0] is None:
                    raise RuntimeError('Temporary WBI files could not be cleaned; STOP')
        record()
        return report
    except Exception as exc:
        report['error'] = repr(exc)
        record()
        raise


def main():
    if len(sys.argv) > 1 and sys.argv[1] == 'serve':
        toolkit = None
        if '--toolkit' in sys.argv:
            idx = sys.argv.index('--toolkit')
            if idx + 1 >= len(sys.argv):
                raise SystemExit('--toolkit requires a directory path')
            toolkit = sys.argv[idx + 1]
            del sys.argv[idx:idx + 2]
        _ensure_toolkit(toolkit)
        import zve10_terminal_server as server
        if not hasattr(server, 'REQUEST_HANDLER'):
            raise SystemExit('Update zv-e10-toolkit to a build with REQUEST_HANDLER support; see docs/wbi.md')
        server.REQUEST_HANDLER = dispatch
        server.main()
        return

    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('mode', choices=('request',))
    parser.add_argument('--toolkit', type=Path, help='path to zv-e10-toolkit checkout (or set ZVE10_TOOLKIT)')
    parser.add_argument('--session', type=Path, required=True)
    parser.add_argument('--timeout', type=float, default=360,
                        help='seconds to wait for the response; 60 MiB WBI reads need a few minutes')
    parser.add_argument('json_request', nargs='?', help='inline JSON request (exclusive with --request-file)')
    parser.add_argument('--request-file', type=Path, help='read one UTF-8 JSON request file')
    args = parser.parse_intermixed_args()
    _ensure_toolkit(args.toolkit)
    import zve10_terminal_client as client
    if not hasattr(client, 'load_request'):
        raise SystemExit('Update zv-e10-toolkit main for JSON request-file support; see docs/wbi.md')
    try:
        payload = client.load_request(args.json_request, args.request_file)
    except (OSError, ValueError) as exc:
        parser.error('Invalid request: ' + str(exc))
    folder = args.session.resolve()
    if client.read_state(folder).get('state') != 'ready':
        raise SystemExit('Session is not ready')
    answer = client.submit(folder, payload, timeout=args.timeout)
    print(json.dumps(answer, indent=2))
    if 'error' in answer or 'refused' in answer:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
