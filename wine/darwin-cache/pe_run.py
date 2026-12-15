#!/usr/bin/env python3
"""Run one trusted PE image with the Darwin Box64 Wine cache."""
import argparse
from contextlib import contextmanager
import fcntl
import math
import mmap
import signal
import hashlib
import hmac
import json
import os
from pathlib import Path
import secrets
import stat
import struct
import subprocess
import tempfile
import time

LIMIT = 32 * 1024**2
HEADER = struct.Struct('<4I2Q12IQ')
RECORD = struct.Struct('<12I')
MAGIC = 0x43445042
ABI = 2
assert HEADER.size == 88


def winpath(path):
    name = 'Z:' + str(path.resolve()).replace('/', '\\')
    if not name.isascii() or len(name) > 950:
        raise ValueError('This test runner requires short ASCII paths')
    return name


def fingerprint(path):
    with path.open('rb') as f:
        return hashlib.file_digest(f, 'sha256').digest()


def machine(path):
    with path.open('rb') as f:
        dos = f.read(64)
        if len(dos) != 64 or dos[:2] != b'MZ':
            raise ValueError('Expected a PE executable')
        f.seek(struct.unpack_from('<I', dos, 60)[0])
        if f.read(4) != b'PE\0\0':
            raise ValueError('Missing PE signature')
        bits = {b'\x4c\x01': 32, b'\x64\x86': 64}.get(f.read(2))
        if not bits:
            raise ValueError('Expected an x86 or x64 PE image')
        return bits


@contextmanager
def private_file(path, limit):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as f:
        s = os.fstat(f.fileno())
        if (s.st_uid != os.getuid() or s.st_mode & 0o077 or not stat.S_ISREG(s.st_mode)
                or s.st_nlink != 1 or s.st_size > limit):
            raise ValueError('Unexpected permissions, type or size for cache file')
        yield f


def owned(path, limit):
    with private_file(path, limit) as f:
        s = os.fstat(f.fileno())
        data = f.read(limit + 1)
        if len(data) != s.st_size:
            raise ValueError('Cache changed while reading')
        return data


def private(path):
    path.mkdir(mode=0o700, parents=True, exist_ok=True)
    s = path.lstat()
    if not stat.S_ISDIR(s.st_mode) or s.st_mode & 0o077 or s.st_uid != os.getuid():
        raise ValueError('Use an owner-only private cache directory')


def signing_key(root):
    keyfile = root / '.auth'
    try:
        with os.fdopen(os.open(keyfile, os.O_CREAT | os.O_WRONLY | os.O_EXCL, 0o600), 'wb') as f:
            f.write(secrets.token_bytes(32))
    except FileExistsError:
        pass
    key = owned(keyfile, 32)
    if len(key) != 32:
        raise ValueError('Incomplete cache authentication key')
    return key


def inspect(data, bits):
    if len(data) < HEADER.size:
        raise ValueError('Missing cache header')
    magic, version, arch, pages, cpu, opts, size, first, last, reserved, used, count, hits, misses, changed, skipped, full, invalid, base = HEADER.unpack_from(data)
    if (magic, version, arch) != (MAGIC, ABI, bits) or pages not in (4096, 16384) or reserved:
        raise ValueError('Cache header or provider mismatch')
    if not 0 < first < last <= size or not HEADER.size <= used <= LIMIT or count > 65536:
        raise ValueError('Invalid cache bounds')
    return dict(bits=arch, pages=pages, used=used, stored=count, hits=hits, misses=misses,
                changed=changed, skipped=skipped, full=full, invalid=invalid, base=hex(base))


def validate(data, bits):
    report = inspect(data, bits)
    if report['used'] != len(data) or not report['stored']:
        raise ValueError('Empty or incomplete cache generation')
    first, last = HEADER.unpack_from(data)[7:9]
    seen = set()
    off = HEADER.size
    for _ in range(report['stored']):
        if off + RECORD.size > len(data):
            raise ValueError('Short record')
        total, rva, guest, native, prefix, n, literal, lengths, arch, ret, reloc, check = RECORD.unpack_from(data, off)
        pad = lambda k: (k + 7) & ~7
        expected = pad(RECORD.size + pad(guest) + native + literal*8 + lengths + pad(arch) + ret*4 + reloc*4)
        if (total != expected or off + total > len(data) or rva in seen
                or not first <= rva < rva + guest <= last or guest > 65536
                or not 0 < native <= 1048576 or native % 8 or prefix > native or prefix % 4
                or not 0 < n <= 32760 or not 0 < lengths <= 1048576 or lengths % 8
                or literal > 256 or arch > 1048576 or ret > 32760 or reloc > 512):
            raise ValueError('Invalid or duplicate block')
        seen.add(rva)
        off += total
    if off != len(data):
        raise ValueError('Trailing bytes')
    return report


def publish(dest, key, payload):
    tag = hmac.digest(key, payload, 'sha256')
    with tempfile.NamedTemporaryFile(dir=dest.parent, delete=False) as out:
        tmp = Path(out.name)
        try:
            out.write(tag)
            out.write(payload)
            out.flush()
            os.fsync(out.fileno())
            os.replace(tmp, dest)
        finally:
            tmp.unlink(missing_ok=True)


def page_namespace(env):
    # Box64EC uses a 4 KiB guest granule even if Wine runs on 16 KiB host pages.
    # A forced page mode must never reuse the default or the other forced mode.
    mode = env.get('WINE_DARWIN_NATIVE_4K')
    return {'0': b'PE2-16K', '1': b'PE2-4K'}.get(mode, b'PE2')


def launch(cmd, env, stdout, timeout):
    if timeout is not None and (not math.isfinite(timeout) or timeout <= 0):
        raise ValueError('Timeout must be finite and positive')
    # A timed command can be a measurement wrapper with Wine as its child.
    # Limit cleanup to this invocation, never a shared wineserver or prefix.
    with subprocess.Popen(cmd, env=env, stdout=stdout, stderr=subprocess.STDOUT,
                          start_new_session=timeout is not None) as proc:
        try:
            code = proc.wait(timeout)
        except subprocess.TimeoutExpired:
            try:
                os.killpg(proc.pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
            raise
        if code:
            raise subprocess.CalledProcessError(code, cmd)


def stage_input(cache, key, bits, source):
    # Bound host memory use as well. Only a verified private snapshot goes to Wine.
    with private_file(cache, LIMIT + 32) as f:
        tag = f.read(32)
        mac = hmac.new(key, digestmod='sha256')
        pin = hashlib.sha1()
        with source.open('xb+') as tmp:
            while chunk := f.read(128 * 1024):
                mac.update(chunk)
                pin.update(chunk)
                tmp.write(chunk)
            if not hmac.compare_digest(tag, mac.digest()) or not 0 < tmp.tell() <= LIMIT:
                raise ValueError('Cache authentication failed')
            tmp.flush()
            with mmap.mmap(tmp.fileno(), 0, access=mmap.ACCESS_READ) as data:
                validate(data, bits)
        return pin.hexdigest()


def finish(path, cache, key, state, bits, module):
    with path.open('rb') as f:
        header = f.read(HEADER.size)
        report = dict(cache=cache.name, input=state, published=False)
        if module:
            report.update(module=module.name)
        if header == bytes(HEADER.size):
            if module:
                return dict(report, status='unbound')
            raise ValueError('No PE cache session. Check BOX64_DYNACACHE, the provider and image.')
        report.update(inspect(header, bits))
        if not int(report['base'], 16):
            raise ValueError('Missing image address')
        if report['stored']:
            with mmap.mmap(f.fileno(), report['used'], access=mmap.ACCESS_COPY) as data:
                validate(data, bits)
                # Counters and process-specific base do not belong on disk.
                data[56:HEADER.size] = bytes(HEADER.size - 56)
                publish(cache, key, data)
                report.update(published=True)
        return report


def run(wine, exe, args, folder, env, *, command_prefix=(), stdout=None, timeout=None,
        verify=None, modules=()):
    """Use only with trusted images and a dedicated prefix with a Z: drive."""
    start = time.monotonic()
    exe, wine = exe.resolve(strict=True), wine.resolve(strict=True)
    env = {k:v for k,v in env.items() if not k.startswith('BOX64_PE_')}
    bits = machine(exe)
    cmd = [*command_prefix, wine, exe, *args]
    mode = env.get('BOX64_DYNACACHE')
    if mode == '0':
        launch(cmd, env, stdout, timeout)
        if verify:
            verify()
        return dict(bits=bits, cache=None, input='disabled', published=False, total_s=time.monotonic()-start)
    if mode not in (None, '1', '2'):
        raise ValueError('Expected BOX64_DYNACACHE=0, 1 or 2')
    prefix = Path(env['WINEPREFIX']).resolve(strict=True)
    if (prefix / 'dosdevices/z:').resolve(strict=True) != Path('/'):
        raise ValueError('Expected Z: mapped to /')
    modules = tuple(p.resolve(strict=True) for p in modules)
    if (len(modules) > 4 or len(set(modules)) != len(modules)
            or any(p.suffix.lower() != '.dll' or machine(p) != bits for p in modules)):
        raise ValueError('Select up to four distinct DLLs of the same architecture')
    dll = 'box64ec.dll' if bits == 64 else 'wowbox64.dll'
    provider = wine.parent.parent / 'lib/wine/aarch64-windows' / dll
    installed = prefix / 'drive_c/windows/system32' / dll

    def inputs():
        image = fingerprint(provider)
        if fingerprint(installed) != image:
            raise ValueError(f'{dll} differs in prefix and runtime. Initialize a fresh prefix.')
        return (image, fingerprint(exe), *(fingerprint(m) for m in modules))

    identities = inputs()
    private(folder)
    common = [page_namespace(env), os.fsencode(prefix), os.fsencode(wine),
              os.fsencode(exe), *identities[:2]]
    # Serialize writers for the same executable. A second launch never shares staging.
    lock = folder / (hashlib.sha256(b'\0'.join(common)).hexdigest() + '.lock')
    with os.fdopen(os.open(lock, os.O_CREAT | os.O_WRONLY | os.O_NOFOLLOW, 0o600), 'wb') as guard, \
            tempfile.TemporaryDirectory(dir=folder) as temp:
        fcntl.flock(guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
        master = signing_key(folder)
        slots = []
        for i, image in enumerate((exe, *modules)):
            suffix = f'_{i}' if i else ''
            names = [*common, os.fsencode(image), identities[i + 1]]
            identity = hashlib.sha256(b'\0'.join(names)).digest()
            cache = folder / (str(bits) + '-' + identity.hex() + '.bpc')
            key = hmac.digest(master, identity, 'sha256')
            src, dst = (Path(temp)/(s + suffix) for s in ('in', 'out'))
            try:
                pin = stage_input(cache, key, bits, src)
            except FileNotFoundError:
                state = 'absent'
            except ValueError:
                state = 'rejected'
            else:
                env['BOX64_PE_IN' + suffix] = winpath(src)
                env['BOX64_PE_PIN' + suffix] = pin
                state = 'verified'
            with dst.open('xb') as f:
                f.truncate(LIMIT)
            env['BOX64_PE_OUT' + suffix] = winpath(dst)
            env['BOX64_PE_NAME' + suffix] = winpath(image)
            slots.append((dst, cache, key, state, bits, image if i else None))
        t = time.monotonic()
        try:
            launch(cmd, env, stdout, timeout)
        except subprocess.TimeoutExpired:
            # One uncertain run must not cause repeated automatic restores.
            # Keep the last snapshot for diagnosis. Never retry the program.
            if mode == '1':
                for _, cache, _, state, *_ in slots:
                    if state == 'verified':
                        cache.replace(cache.with_suffix('.timeout'))
            raise
        guest_s = time.monotonic() - t
        if verify:
            verify()
        if identities != inputs():
            raise ValueError('Inputs changed during execution')
        report, *others = (finish(*slot) for slot in slots)
        return dict(**report, modules=others, guest_s=guest_s, total_s=time.monotonic()-start)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--wine', type=Path, required=True)
    parser.add_argument('--store', type=Path, required=True)
    parser.add_argument('--module', action='append', type=Path, default=[])
    parser.add_argument('--timeout', type=float, help='optional wall clock limit in seconds')
    parser.add_argument('exe', type=Path)
    parser.add_argument('args', nargs=argparse.REMAINDER)
    opts = parser.parse_args()
    print(json.dumps(run(opts.wine, opts.exe, opts.args, opts.store, os.environ,
                         modules=opts.module, timeout=opts.timeout), indent=2))


if __name__ == '__main__':
    main()
