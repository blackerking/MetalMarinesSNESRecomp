#!/usr/bin/env python3
"""What every song id of every music set plays, measured rather than heard.

For each music set (1-5, `Music_LoadTrack`'s table at `$02:D91C`) and each
song id, this builds a test ROM and records what the DSP produces when that
id is sent to `$2140` from silence:

* the OPTIONS-rows hack (`tools/hack_optionsrows.py`) supplies SOUND TEST,
  whose A button sends `$1D6C` to the music port;
* `Options_LoadScreen`'s own song start, `LDA #$03 / STA $2140` at
  `$00:9EC9`, becomes a `JSR` to a stub in the free run at `$00:E000` that
  loads the set under test through `Music_LoadTrack` -- the way a screen
  transition does -- and, with `--playing N`, starts song N and waits for
  the driver's echo;
* Phase 1 runs headless: Start, Start, Down, Start into OPTIONS, Down twice to
  SOUND TEST, `MM_FREEZE` holds `$1D6C` at the id, A sends it once, and
  `MM_AUDIO_WAV` records the result.

    python tools/song_census.py --rom metalmarines.sfc --out census/
    python tools/song_census.py --rom metalmarines.sfc --out census/ --sets 2 --ids 1,4 --playing 3

Nothing it writes is committed: the test ROMs and WAVs are derived from the
copyrighted ROM. The results are in docs/ROM_MAP.md ("The five music sets").
"""
import argparse
import importlib
import os
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXE = os.path.join(ROOT, 'build', 'RelWithDebInfo', 'MetalMarinesSNESRecomp.exe')

SITE = 0x1EC9                # $00:9EC9, LDA #$03 / STA $2140
STUB = 0x6000                # $00:E000, $FF in the shipped ROM and the hack
NAV = ('300:5:8', '500:5:8', '600:5:20', '660:5:8', '1000:5:20', '1060:5:20')
PRESS, FROM, LENGTH = 1200, 1180, 720
SPF = 534                    # samples per frame, as main.c writes them
TENTH = 6                    # frames


def build_hack(rom, out_dir):
    sys.path.insert(0, os.path.join(ROOT, 'tools'))
    hack = importlib.import_module('hack_optionsrows')
    path = os.path.join(out_dir, 'optionsrows.sfc')
    argv = sys.argv
    sys.argv = ['hack_optionsrows.py', rom, '-o', path]
    try:
        hack.main()
    finally:
        sys.argv = argv
    return path


def test_rom(hack_path, out_dir, music_set, playing):
    rom = bytearray(open(hack_path, 'rb').read())
    if rom[SITE:SITE + 5] != bytes.fromhex('a9038d4021'):
        raise SystemExit('song_census: $00:9EC9 is not LDA #$03 / STA $2140')
    rom[SITE:SITE + 5] = bytes.fromhex('2000e0eaea')          # JSR $E000
    stub = bytes.fromhex('08c230a9%02x00' % music_set)         # PHP REP LDA #set
    stub += bytes.fromhex('22c3d802')                          # JSL Music_LoadTrack
    if playing is not None:                                    # start a song,
        stub += bytes.fromhex('e220a9%02x8d4021cd4021d0fb' % playing)  # wait echo
    stub += bytes.fromhex('2860')                              # PLP RTS
    if any(b != 0xFF for b in rom[STUB:STUB + len(stub)]):
        raise SystemExit('song_census: $00:E000 is not free')
    rom[STUB:STUB + len(stub)] = stub
    tag = 'set%d' % music_set + ('' if playing is None else '_song%d' % playing)
    path = os.path.join(out_dir, tag + '.sfc')
    open(path, 'wb').write(rom)
    return path, tag


def measure(rom_path, wav_path, song_id):
    args = [EXE, rom_path, '--qualify', str(FROM + LENGTH)]
    for ev in NAV + ('%d:5:100' % PRESS,):
        args += ['--input', ev]
    env = dict(os.environ, MM_AUDIO_WAV=wav_path, MM_AUDIO_WAV_FROM=str(FROM),
               MM_FREEZE='1D6C=%x:2' % song_id, MM_ADDR_TRACE='00:ddaa')
    p = subprocess.run(args, env=env, capture_output=True, text=True, cwd=ROOT)
    sent = sum(1 for line in p.stderr.splitlines() if 'pc=00:ddaa' in line)
    data = open(wav_path, 'rb').read()[44:]
    n = len(data) // 4
    pcm = struct.unpack('<%dh' % (n * 2), data[:n * 4])
    env = []
    for f in range(0, LENGTH, TENTH):
        seg = pcm[f * SPF * 2:(f + TENTH) * SPF * 2]
        if seg:
            env.append(round((sum(v * v for v in seg) / len(seg)) ** 0.5))
    split = (PRESS - FROM) // TENTH
    before, after = env[:split], env[split:]
    loud = [i for i, v in enumerate(after) if v > 30]
    return dict(sent=sent, before=max(before or [0]), peak=max(after or [0]),
                seconds=(loud[-1] + 1) / 10 if loud else 0.0,
                window=len(after) / 10)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n\n')[0])
    ap.add_argument('--rom', default=os.path.join(ROOT, 'metalmarines.sfc'))
    ap.add_argument('--out', required=True, help='directory for test ROMs and WAVs')
    ap.add_argument('--sets', default='1,2,3,4,5')
    ap.add_argument('--ids', default='0-8', help='e.g. 0-8 or 1,4')
    ap.add_argument('--playing', type=lambda s: int(s, 0),
                    help='start this song first, so the id is sent over music')
    a = ap.parse_args()
    if not os.path.exists(EXE):
        raise SystemExit('song_census: build Phase 1 first (%s)' % EXE)
    os.makedirs(a.out, exist_ok=True)
    ids = []
    for part in a.ids.split(','):
        lo, _, hi = part.partition('-')
        ids += range(int(lo, 0), int(hi or lo, 0) + 1)
    hack = build_hack(a.rom, a.out)
    print('set  id  sent  before  peak  sounding')
    for s in (int(x) for x in a.sets.split(',')):
        rom, tag = test_rom(hack, a.out, s, a.playing)
        for i in ids:
            r = measure(rom, os.path.join(a.out, '%s_id%d.wav' % (tag, i)), i)
            print('%3d %3d %5d %7d %5d  %.1f s of %.1f'
                  % (s, i, r['sent'], r['before'], r['peak'], r['seconds'], r['window']),
                  flush=True)


if __name__ == '__main__':
    main()
