#!/usr/bin/env python3
"""Exercise the hardware flags probe with a dedicated Wine prefix."""
import json
import os
from pathlib import Path
import pwd
import re
import subprocess
import sys
import tempfile

from pe_run import fingerprint, machine, run


def evidence(path, exe):
    text = path.read_text()
    dll = 'box64ec.dll' if machine(exe) == 64 else 'wowbox64.dll'
    mapped = re.search(r'^([0-9a-f]+):.*Loaded .*\\+' + re.escape(exe.name) +
                       r'" at ([0-9a-f]+): native$', text, re.I | re.M)
    if not mapped or not re.search('^' + mapped[1] + r':.*Loaded .*\\+' +
                                   re.escape(dll) + '"', text, re.I | re.M):
        raise ValueError('Missing expected provider and image on the same thread')
    if text.splitlines().count('FLAGS_DONE n=768 mismatches=0') != 1 or int(mapped[2],16) == 0:
        raise ValueError('Bad flags result or missing image address')
    return int(mapped[2], 16)


def require(ok, label):
    if not ok:
        raise ValueError(label)


def module_result(path):
    if path.read_text().splitlines().count('DLL_DONE rounds=2') != 1:
        raise ValueError('DLL computation or reload failed')


def exercise_module(out, arch, wine, store, env):
    folder = out / arch
    folder.mkdir()
    exe, dll = folder/'modules.exe', folder/'cache-probe.dll'
    other = folder/'other'/dll.name
    other.parent.mkdir()
    compiler = [arch + '-w64-mingw32-clang', '-O2', Path(__file__).with_name('module.c')]
    subprocess.run([*compiler, '-shared', '-DTEST_LIBRARY', '-o', dll], check=True)
    subprocess.run([*compiler, '-o', exe], check=True)
    other.write_bytes(dll.read_bytes())
    for mode in ('1', '2'):
        log = folder / f'modules-{mode}.log'
        with log.open('xb') as f:
            row = run(wine, exe, [], store, env | {'BOX64_DYNACACHE':mode},
                      modules=(other, dll), stdout=f, timeout=30, verify=lambda: module_result(log))
        with (out / 'results.jsonl').open('a') as f:
            print(json.dumps(dict(row, test='modules-' + mode)), file=f)
        wrong, right = row['modules']
        require(wrong.get('status') == 'unbound' and not wrong['published'], 'Matched a different DLL')
        for image in (row, right):
            require(not image['invalid'] and not image['full'], 'Invalid module generation')
            if mode == '1':
                require(image['published'] and image['stored'] > 0, 'No module record')
            else:
                require(not image['published'] and image['input']=='verified' and image['hits'] > 0,
                        'Missing module restore')
        print(arch, 'DLL', mode, right['stored'], right['hits'], flush=True)


def exercise(root):
    root = root.resolve(strict=True)
    prefix = root / 'prefix'
    wine = root / 'runtime/bin/wine'
    rc = prefix / 'drive_c/users' / pwd.getpwuid(os.getuid()).pw_name / '.box64rc'
    require(rc.parent.resolve().is_relative_to(root) and not rc.exists(), 'Need a fresh test prefix')
    require(not (Path.home() / 'Library/Application Support/Box64/box64rc').exists(), 'Host profile present')
    out = Path(tempfile.mkdtemp(prefix='probe-', dir=root))
    print(out, flush=True)
    store = out / 'store'
    env = {k:v for k,v in os.environ.items() if not k.startswith(('WINE', 'BOX64_', 'DYLD_', 'DXMT_'))}
    env.update(WINEPREFIX=str(prefix), WINEDEBUG='-all,+loaddll', BOX64_LOG='2', LC_ALL='C')
    for arch in ['x86_64', 'i686']:
        exercise_module(out, arch, wine, store, env)
        exe = out / f'flags-{arch}.exe'
        subprocess.run([arch + '-w64-mingw32-clang', '-O2', Path(__file__).with_name('flags.c'),
                        '-o', exe], check=True)

        def trial(name, overrides):
            log = out / f'{arch}-{name}.log'
            with log.open('xb') as f:
                row = run(wine, exe, [], store, env | overrides, stdout=f, timeout=30,
                          verify=lambda: evidence(log, exe))
            if name != 'off':
                require(int(row['base'], 16) == evidence(log, exe), 'Image address mismatch')
            print(arch, name, row.get('input'), row.get('stored'), row.get('hits'),
                  row.get('changed'), row.get('invalid'), flush=True)
            with (out / 'results.jsonl').open('a') as f:
                print(json.dumps(dict(row, test=name, flags_checked=768, mismatches=0)), file=f)
            return row

        current = set(store.glob('*.bpc'))
        trial('off', {'BOX64_DYNACACHE':'0'})
        require(set(store.glob('*.bpc')) == current, 'Unexpected cache while disabled')
        read = {'BOX64_DYNACACHE':'2'}
        empty = trial('empty', read)
        require(empty['input']=='absent' and not empty['published'] and not empty['hits']
                and not empty['stored'] and not empty['invalid'], 'Read-only miss')
        with rc.open('x') as f:
            f.write(f'[{exe.name}]\nBOX64_DYNACACHE=1\n')
        try:
            save = trial('profile', {})
        finally:
            rc.unlink()
        require(save['input']=='absent' and save['published'] and save['stored'] > 0, 'No generation')
        cache = store / save['cache']
        saved = fingerprint(cache)
        hit = trial('warm', read)
        require(hit['input']=='verified' and not hit['published'] and hit['hits'] > 0 and
                not hit['invalid'] and fingerprint(cache)==saved, 'No valid restore')
        miss = trial('options', read | {'BOX64_DYNAREC_SAFEFLAGS':'2'})
        require(miss['input']=='verified' and miss['invalid'] and not miss['hits'] and
                not miss['published'] and fingerprint(cache)==saved, 'Options not rejected')
        # Changing a profile in write mode replaces the old translations.
        new = {'BOX64_DYNAREC_SAFEFLAGS':'2'}
        changed = trial('rebuild', new | {'BOX64_DYNACACHE':'1'})
        require(changed['published'] and changed['stored'] and changed['invalid']
                and not changed['hits'] and fingerprint(cache) != saved, 'Stale profile retained')
        rebuilt = trial('new-profile', new | read)
        require(rebuilt['hits'] and not rebuilt['invalid'] and not rebuilt['published'],
                'Rebuilt profile not restored')
        # Damage only the generation in this probe's fresh, private folder.
        with cache.open('r+b') as f:
            f.truncate(cache.stat().st_size-1)
        damaged = fingerprint(cache)
        bad = trial('corrupt', read)
        require(bad['input']=='rejected' and not bad['hits'] and not bad['published'] and
                fingerprint(cache)==damaged, 'Corruption not rejected')
        fixed = trial('replace', {'BOX64_DYNACACHE':'1'})
        require(fixed['input']=='rejected' and fixed['published'] and fixed['stored'], 'No repair')
        final = trial('recovered', read)
        require(final['input']=='verified' and final['hits'] and not final['invalid'], 'Failed repair')


if __name__ == '__main__':
    exercise(Path(sys.argv[1]))
