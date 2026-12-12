#!/usr/bin/env python3
"""Drive Wine directly with profiles in a disposable home and a fresh prefix."""
import json
import os
from pathlib import Path
import pwd
import re
import subprocess
import sys
import tempfile

from integration import evidence, require
from pe_run import fingerprint, winpath, validate

START = re.compile(r'Darwin DynaCache start pid=(\d+) bits=(32|64) mode=([12]) pages=(\d+) '
                   r'state=(record|restore|miss) invalid=(\d+)$', re.M)
END = re.compile(r'Darwin DynaCache end pid=(\d+) stored=(\d+) hits=(\d+) changed=(\d+) '
                 r'misses=(\d+) skipped=(\d+) invalid=(\d+) full=(\d+) published=([01])$', re.M)


def counters(log, bits, mode):
    text = log.read_text()
    if not mode:
        require('Darwin DynaCache' not in text, 'Unexpected cache session')
        return {}
    begin, end = START.findall(text), END.findall(text)
    require(len(begin) == len(end) == 1, 'Expected one complete native session')
    pid, arch, active, pages, state, invalid = begin[0]
    require(pid == end[0][0] and int(pid) > 0 and int(arch) == bits and int(active) == mode,
            'Wrong process, architecture or mode')
    require(int(pages) in (4096, 16384), 'Unknown page mode')
    names = ('pid', 'stored', 'hits', 'changed', 'misses', 'skipped', 'invalid', 'full', 'published')
    row = dict(zip(names, map(int, end[0])))
    require(row['invalid'] >= int(invalid), 'Invalid count decreased')
    return dict(row, state=state, pages=int(pages))


def exercise(root):
    root = root.resolve(strict=True)
    prefix = root/'prefix'
    wine = root/'runtime/bin/wine'
    rc = prefix/'drive_c/users'/pwd.getpwuid(os.getuid()).pw_name/'.box64rc'
    require(rc.parent.resolve().is_relative_to(root) and not rc.exists(), 'Need a fresh test prefix')
    require(not (Path.home()/'Library/Application Support/Box64/box64rc').exists(), 'Host profile present')
    out = Path(tempfile.mkdtemp(prefix='native-', dir=root))
    print(out, flush=True)
    home = out/'home'
    store = home/'Library/Caches/Box64-PE'
    store.parent.mkdir(parents=True)
    shared = home/'Library/Application Support/Box64/box64rc'
    shared.parent.mkdir(parents=True)
    env = {k:v for k,v in os.environ.items() if not k.startswith(('WINE', 'BOX64_', 'DYLD_', 'DXMT_'))}
    env.update(HOME=str(home), WINEPREFIX=str(prefix), WINEDEBUG='-all,+loaddll', BOX64_LOG='1', LC_ALL='C')
    for arch, bits in [('i686', 32), ('x86_64', 64)]:
        other = 'x86_64' if bits == 32 else 'i686'
        exe = out/f'flags-{arch}.exe'
        parent = out/f'parent-{other}.exe'
        for target, cpu, name, extra in ((exe, arch, 'flags.c', []), (parent, other, 'child.c', ['-municode'])):
            subprocess.run([cpu+'-w64-mingw32-clang', '-O2', Path(__file__).with_name(name),
                            '-o', target, *extra], check=True)
        for lib in ('box64ec.dll', 'wowbox64.dll'):
            require(fingerprint(root/'runtime/lib/wine/aarch64-windows'/lib) ==
                    fingerprint(prefix/'drive_c/windows/system32'/lib), 'Wrong prefix provider')

        def trial(tag, mode, *, launch=False, override=None, options=''):
            section = f'[{exe.name}]\nBOX64_DYNACACHE={mode}\n{options}'
            shared.write_text(section if tag != 'default' else '[unrelated.exe]\nBOX64_DYNACACHE=1\n')
            log = out/f'{arch}-{tag}.log'
            cmd = [wine, parent, winpath(exe)] if launch else [wine, exe]
            if override is not None:
                with rc.open('x') as f:
                    f.write(f'[{exe.name}]\nBOX64_DYNACACHE={override}\n')
            try:
                with log.open('xb') as f:
                    subprocess.run(cmd, stdout=f, stderr=subprocess.STDOUT, env=env, check=True, timeout=30)
            finally:
                if override is not None:
                    rc.unlink()
            evidence(log, exe)
            if launch:
                require(log.read_text().splitlines().count('CHILD_DONE result=0') == 1, 'Bad child result')
            active = mode if override is None else override
            row = counters(log, bits, active)
            with (out/'results.jsonl').open('a') as f:
                print(json.dumps(dict(row, test=tag, bits=bits, mode=active)), file=f)
            print(arch, tag, row.get('state'), row.get('stored'), row.get('hits'), flush=True)
            return row

        def files():
            return list(store.glob(f'{bits}-*.bpc'))

        trial('default', 0)
        trial('disabled', 1, override=0)
        empty = trial('read-miss', 2)
        require(not files() and empty['state']=='miss' and not empty['published'] and not empty['hits'],
                'Read-only miss failed')
        save = trial('save', 1)
        require(save['published'] and save['stored'] and not save['hits'] and len(files()) == 1, 'No record')
        cache = files()[0]
        require(validate(cache.read_bytes()[32:], bits)['stored'] == save['stored'], 'Invalid generation')
        saved = fingerprint(cache)
        for row in (trial('warm', 1), trial('child', 2, launch=True)):
            require(row['pid'] != save['pid'] and row['hits'] and not row['invalid'] and not row['published']
                    and fingerprint(cache) == saved, 'No independent restore')
        miss = trial('changed', 2, options='BOX64_DYNAREC_SAFEFLAGS=2\n')
        require(miss['invalid'] and not miss['hits'] and fingerprint(cache) == saved, 'Used wrong profile')
        data = cache.read_bytes()
        cache.write_bytes(data[:-1] + bytes([data[-1] ^ 1]))
        damaged = fingerprint(cache)
        bad = trial('corrupt', 2)
        require(bad['invalid'] and not bad['hits'] and fingerprint(cache) == damaged, 'Accepted corrupt data')
        fixed = trial('replace', 1)
        require(fixed['published'] and fixed['stored'] and not fixed['hits'], 'No replacement')
        final = trial('recovered', 2)
        require(final['hits'] and not final['invalid'], 'No recovery')


if __name__ == '__main__':
    exercise(Path(sys.argv[1]))
