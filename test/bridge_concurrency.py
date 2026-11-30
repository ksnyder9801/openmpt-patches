"""Integration coverage for bridge capture, using only disposable fixture songs."""
from pathlib import Path
import argparse, configparser, csv, ctypes as C, ctypes.wintypes as W
import hashlib, json, os, shutil, struct, subprocess, time
from bridge_concurrency_fixture import make_seed, windows, U, CALLBACK

root = Path(__file__).resolve().parents[1]
output = root / 'bin/bridge-concurrency-tests' / str(time.time_ns())
U.EnumChildWindows.argtypes = [W.HWND, CALLBACK, W.LPARAM]
U.GetDlgCtrlID.argtypes = [W.HWND]
U.GetDlgCtrlID.restype = C.c_int

def child_text(window):
    texts = []
    @CALLBACK
    def child(h, _):
        text = C.create_unicode_buffer(4096)
        U.GetWindowTextW(h, text, 4096)
        texts.append(text.value)
        return True
    U.EnumChildWindows(window, child, 0)
    return '\n'.join(texts)

def accept_warning(window):
    @CALLBACK
    def child(h, _):
        text = C.create_unicode_buffer(64)
        U.GetWindowTextW(h, text, 64)
        if text.value == 'OK':
            assert U.PostMessageW(window, 0x111, U.GetDlgCtrlID(h), h)
        return True
    U.EnumChildWindows(window, child, 0)

def run(limit, build, settings_dir, shared=False, fail=None, native=False, no_chunk=None, legacy=False):
    folder = output / f'limit-{limit}-shared-{shared}-fail-{fail}-native-{native}-no-chunk-{no_chunk}-legacy-{legacy}'
    # Never reset an earlier isolated configuration.
    folder.mkdir(parents=True, exist_ok=False)
    for name in ('OpenMPT.exe', 'PluginBridge-amd64.exe', 'PluginBridgeLegacy-amd64.exe', 'openmpt-lame.dll', 'openmpt-mpg123.dll'):
        shutil.copy2(build / name, folder / name)
    copied = {}
    for name in ('mptrack.ini', 'Keybindings.mkb', 'plugin.cache', 'PluginState.ini', 'SongSettings.ini',
                 'tunings', 'TemplateModules', 'extraKeymaps'):
        source = settings_dir / name
        if source.is_dir():
            shutil.copytree(source, folder / name)
        elif source.exists():
            content = source.read_bytes()
            (folder / name).write_bytes(content)
            assert (folder / name).read_bytes() == content
            copied[name] = hashlib.sha256(content).hexdigest()
    (folder / 'OpenMPT.portable').touch()
    dll = folder / 'SaveStateProbe.dll'
    shutil.copy2(root / 'bin/BridgeConcurrencyFixture.dll', dll)
    raw = (folder / 'mptrack.ini').read_bytes()
    encoding = 'utf-16' if raw[:2] in (b'\xff\xfe', b'\xfe\xff') else 'utf-8-sig'
    ini = configparser.RawConfigParser(strict=False)
    ini.optionxform = str
    ini.read_string(raw.decode(encoding))
    # All directory settings point into the test, including autosave and caches.
    for section in ini.sections():
        for key, value in list(ini.items(section)):
            if section == 'Paths' or (len(value) > 2 and value[1:3] in (':\\', ':/')):
                ini.set(section, key, str(folder))
    ini.remove_section('VST Plugins')
    settings = {'VST Plugins': {'NumPlugins': '1', 'Plugin0': str(dll), 'ParallelInitialization': str(int(native)),
                               'ParallelSaveState': str(int(native)), 'BridgeAllPlugins': '0', 'BridgeInitializationConcurrency': str(limit)},
                'AutoSave': {'Enabled': '0', 'UseOriginalPath': '0', 'Path': str(folder / 'Autosave')},
                'Update': {'Enabled': '0'}, 'Misc': {'UseSingleInstance': '0'},
                'Sound Settings': {'OpenDeviceAtStartup': '0'}}
    for section, values in settings.items():
        if not ini.has_section(section): ini.add_section(section)
        for key, value in values.items(): ini.set(section, key, value)
    with (folder / 'mptrack.ini').open('w', encoding=encoding) as f:
        ini.write(f, space_around_delimiters=False)
    flags = (74245 & ~0x300) | (0 if native else 0x100) | (0x200 if shared else 0)
    if legacy: flags &= ~0x10000
    (folder / 'plugin.cache').write_text(f'[PluginCache]\n{dll}=567374505049524200000000\n567374505049524200000000.Flags={flags}\n', encoding='utf-16')
    song = bytearray(make_seed())
    for i in range(3):
        offset = song.find(f'FX{i:02}'.encode()) + 8
        size_at = offset + 128
        old_size = struct.unpack_from('<I', song, size_at)[0]
        data = b'fEvNIDX1' + struct.pack('<I', i)
        song[size_at + 4:size_at + 4 + old_size] = data
        struct.pack_into('<I', song, size_at, len(data))
        body_size = struct.unpack_from('<I', song, offset - 4)[0]
        struct.pack_into('<I', song, offset - 4, body_size + len(data) - old_size)
    path = folder / 'bridge-fixture.it'
    path.write_bytes(song)
    log = folder / 'events.csv'
    log.write_text('event,instance,tid,owner,ticks,pid\n')
    env = os.environ.copy()
    env['OPENMPT_SAVE_FIXTURE_LOG'] = str(log)
    if fail is not None: env['OPENMPT_SAVE_FIXTURE_FAIL_INSTANCE'] = str(fail)
    if no_chunk is not None: env['OPENMPT_SAVE_FIXTURE_NO_CHUNK'] = str(no_chunk)
    if limit and not shared and not native and not legacy: env['OPENMPT_SAVE_FIXTURE_REQUIRE_ASYNC'] = '1'
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0
    def launch(save):
        p = subprocess.Popen([str(folder / 'OpenMPT.exe'), '/nologo', str(path)], cwd=folder, env=env, startupinfo=startup)
        # On failure leave the isolated process for inspection; never kill a live capture.
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            assert p.poll() is None, ('early exit', p.returncode)
            ready = [w for w in windows(p.pid) if w[2].startswith('Afx:') and path.name in w[1] and w[3]]
            if len(ready) == 1: break
            time.sleep(.05)
        else: raise TimeoutError((p.pid, windows(p.pid)))
        if native:
            owner = W.DWORD()
            main_tid = U.GetWindowThreadProcessId(ready[0][0], C.byref(owner))
            creates = [r for r in csv.DictReader(log.open()) if r['event'] == 'create' and int(r['pid']) == p.pid]
            assert all(int(r['tid']) == main_tid for r in creates), creates
        if save:
            warnings = []
            before = path.read_bytes()
            assert U.PostMessageW(ready[0][0], 0x111, 57603, 0)
            deadline = time.monotonic() + 25
            while time.monotonic() < deadline:
                current = windows(p.pid)
                for h, title, kind, enabled in current:
                    if kind != '#32770': continue
                    text = child_text(h)
                    if 'Bridge state capture failed' in text:
                        assert fail is not None, text
                        warnings.append(text)
                        accept_warning(h)
                saved = path.exists() and path.read_bytes() != before
                enabled = any(w[0] == ready[0][0] and w[3] for w in current)
                if saved and enabled and (fail is None or warnings): break
                time.sleep(.02)
            else: raise TimeoutError(('save', p.pid, windows(p.pid)))
            if fail is not None: assert warnings, 'Expected previous-state warning was not shown'
        U.PostMessageW(ready[0][0], 0x10, 0, 0)
        assert p.wait(timeout=25) == 0
    launch(True)
    rows = list(csv.DictReader(log.open()))
    assert not [r for r in rows if r['event'].startswith('ERROR')], rows
    starts = [r for r in rows if r['event'] == 'capture_begin']
    assert len(starts) == (3 if no_chunk is None else 2), starts
    assert all(r['tid'] == r['owner'] for r in starts), starts
    active = peak = 0
    for row in sorted(rows, key=lambda r: int(r['ticks'])):
        if row['event'] == 'capture_begin': active += 1; peak = max(peak, active)
        if row['event'] == 'capture_end': active -= 1
    if fail is None:
        assert peak <= (1 if shared or native or legacy or limit == 0 else limit), peak
        if limit > 1 and not shared and not native and not legacy: assert peak > 1, peak
    init_active = init_peak = 0
    for row in sorted(rows, key=lambda r: int(r['ticks'])):
        if row['event'] == 'restore_begin': init_active += 1; init_peak = max(init_peak, init_active)
        if row['event'] == 'restore_end': init_active -= 1
    assert init_peak <= (1 if shared or native or legacy or limit == 0 else limit), init_peak
    if limit > 1 and not shared and not native and not legacy: assert init_peak > 1, init_peak
    if limit and not shared and not native and not legacy:
        assert not [r for r in rows if r['event'] == 'callback_reentry']
    saved = path.read_bytes()
    for i in range(3):
        offset = saved.find(f'FX{i:02}'.encode())
        size = struct.unpack_from('<I', saved, offset + 136)[0]
        chunk = saved[offset + 140:offset + 140 + size]
        expected = b'fEvNIDX1' + struct.pack('<I', i) if i == fail else b'fEvNSAV1' + struct.pack('<II', 42, i)
        if i == no_chunk: expected = struct.pack('<If', 0, .5)
        assert chunk == expected, (i, chunk, expected)
    if fail is None:
        launch(False)
        rows = list(csv.DictReader(log.open()))
        assert len([r for r in rows if r['event'] == 'restore_saved_chunk']) == (3 if no_chunk is None else 2)
        assert not [r for r in rows if r['event'].startswith('ERROR')]
    result = dict(limit=limit, shared=shared, failed=fail, native=native, no_chunk=no_chunk, legacy=legacy, peak=peak, copied=copied)
    print('PASS', {k:v for k,v in result.items() if k != 'copied'}, flush=True)
    return result

if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("settings_dir", type=Path, help="A preconfigured test settings directory to copy")
    parser.add_argument("--build", type=Path, default=root / "bin/release/vs2022-win7-static/amd64",
                        help="Directory containing matching tracker and bridge binaries")
    args = parser.parse_args()
    if not (args.settings_dir / "mptrack.ini").is_file():
        parser.error("settings_dir must contain mptrack.ini")
    def case(limit, **options):
        return run(limit, args.build, args.settings_dir, **options)
    results = [case(0), case(1), case(2), case(3), case(3, shared=True),
               case(3, native=True), case(3, fail=1), case(3, no_chunk=2), case(3, legacy=True)]
    (output / 'results.json').write_text(json.dumps(results, indent=2))
    print('Results:', output / 'results.json')
