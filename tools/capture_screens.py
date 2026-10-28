#!/usr/bin/env python3
"""Capture the pictures a conversation puts up, from the running game.

The communication screens build their picture in VRAM at runtime -- the
graphics come from a per-stage pair of LZ assets (`03:BA11`, reached through
the stage remap at `03:B9FD`), but what arranges them into a face is the
tilemap the screen writes while it runs, and the palette it fades in. So the
honest way to get "picture 1 is Garland" is to let the game draw it and take
the frame.

Give it a save state taken just before a conversation. It runs the hybrid
host from there, pressing the button every so often so the text advances,
dumps frames, and keeps the ones where the picture above the text box
changed -- which is exactly where the script's `{08}n` events are.

    python tools/capture_screens.py aot_state_1.bin
    python tools/capture_screens.py aot_state_3.bin --label chat:3 --pick 1,2,3

The result is one PNG per distinct picture, in the order they appeared, which
is the order the script asks for them.

A picture belongs to a *scene*, not to the number in the code. The code says
`{08}4` in every stage's conversation, but the graphics come from the stage's
own pair of assets, so `{08}4` is one Garland in the first mission and
another in the second. What a capture therefore says is "these are the
pictures of scene n" -- a scene being everything up to the `{04}` that ends
it, which is what `python tools/comm_editor.py dump` numbers. `--label
chat:3` writes them as `chat_s3_1.png`, `chat_s3_2.png` and so on, in order,
and the editor shows a scene's pictures beside every text of that scene.

The run usually keeps a frame or two from after the scene as well -- the
battlefield the game returns to. `--pick` says which of the kept pictures are
the scene's, counting as they were printed.

Nothing here is committed. `extracted_assets/` is ignored, because these are
the ROM's own graphics.
"""
import argparse
import os
import shutil
import subprocess
import sys

HOST = os.path.join("build-aot", "RelWithDebInfo", "MetalMarinesAOTHost.exe")
PICTURE = (0, 0, 256, 150)   # above the text box, whose top edge is row 152
CONFIRM = 0x0101             # B, and A with it: either advances the text
CHANGED = 0.06               # a picture change moves this much of the picture
SETTLED = 3                  # ... and the picture is what it is that long after


def run(state, rom, frames, confirm, every, dump_dir, host):
    """The host, from the state, pressing the button now and then."""
    presses = ",".join("%d:6:%x" % (f, CONFIRM)
                       for f in range(confirm, frames, confirm))
    env = dict(os.environ, MM_AOT_LOAD_STATE=state, MM_AOT_PPM_DIR=dump_dir,
               MM_AOT_PPM_EVERY=str(every), MM_AOT_INPUT=presses)
    out = subprocess.run([host, rom, str(frames)], env=env,
                         capture_output=True, text=True)
    if out.returncode != 0:
        raise SystemExit("the host failed:\n%s" % out.stderr[-2000:])


def read_ppm(path):
    with open(path, "rb") as f:
        assert f.readline().strip() == b"P6"
        width, height = (int(v) for v in f.readline().split())
        f.readline()
        return width, height, f.read(width * height * 3)


def crop(width, height, data, box):
    x0, y0, x1, y1 = box
    x1, y1 = min(x1, width), min(y1, height)
    rows = []
    for y in range(y0, y1):
        start = (y * width + x0) * 3
        rows.append(data[start:start + (x1 - x0) * 3])
    return x1 - x0, y1 - y0, b"".join(rows)


def write_png(path, width, height, rgb):
    """A PNG without PIL: one filter byte per row, then deflate."""
    import struct
    import zlib
    raw = b"".join(b"\x00" + rgb[y * width * 3:(y + 1) * width * 3]
                   for y in range(height))

    def chunk(kind, body):
        head = struct.pack(">I", len(body)) + kind
        return head + body + struct.pack(">I", zlib.crc32(kind + body))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2,
                                           0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(raw, 9)))
        f.write(chunk(b"IEND", b""))


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("state", help="a save state taken just before the scene")
    ap.add_argument("--rom", default="metalmarines.sfc")
    ap.add_argument("--host", default=HOST)
    ap.add_argument("-o", "--out", default="extracted_assets/screens")
    ap.add_argument("--frames", type=int, default=1800)
    ap.add_argument("--confirm", type=int, default=120,
                    help="press the button every this many frames")
    ap.add_argument("--every", type=int, default=6,
                    help="dump every this many frames")
    ap.add_argument("--full", action="store_true",
                    help="keep the whole frame, not just the picture")
    ap.add_argument("--label",
                    help="whose scene these are, e.g. chat:3 or bowman:2")
    ap.add_argument("--pick",
                    help="which of the kept pictures belong to the scene, "
                         "e.g. 2,3 -- the default is all of them")
    args = ap.parse_args()

    script, scene, pick = None, None, None
    if args.label:
        script, scene = args.label.split(":")
        scene = int(scene)
    if args.pick:
        pick = [int(n) for n in args.pick.split(",") if n.strip()]
    name = os.path.splitext(os.path.basename(args.state))[0]
    out_dir = os.path.join(args.out, name)
    dump_dir = out_dir + "_frames"
    for path in (out_dir, dump_dir):
        shutil.rmtree(path, ignore_errors=True)
        os.makedirs(path)

    run(args.state, args.rom, args.frames, args.confirm, args.every,
        dump_dir, args.host)

    # A mouth moving and a line of text typing themselves change a few pixels
    # a frame; a picture change moves most of the picture. So the frames are
    # grouped into runs -- a run continues while each frame is close to the
    # one before -- and the picture is the *last* frame of a run, once it has
    # settled: the display in Bowman's briefings takes a second to come on,
    # and every frame of it coming on is a different picture otherwise.
    frames = []
    for frame in sorted(os.listdir(dump_dir)):
        if not frame.endswith(".ppm"):
            continue
        width, height, data = read_ppm(os.path.join(dump_dir, frame))
        if not args.full:
            width, height, data = crop(width, height, data, PICTURE)
        frames.append((frame, width, height, data))

    def moved(a, b):
        return sum(1 for i in range(0, len(a), 3)
                   if a[i:i + 3] != b[i:i + 3]) / max(1, len(a) // 3)

    runs, group = [], []
    for item in frames:
        if group and moved(group[-1][3], item[3]) > CHANGED:
            runs.append(group)
            group = []
        group.append(item)
    if group:
        runs.append(group)

    kept, named = 0, 0
    for group in runs:
        if len(group) < SETTLED:
            continue                      # still coming on, or a wipe
        frame, width, height, data = group[-1]
        if not any(data):                 # a blank screen is not a picture
            continue
        kept += 1
        write_png(os.path.join(out_dir, "%02d_frame%s.png"
                               % (kept, frame[6:-4].lstrip("0") or "0")),
                  width, height, data)
        if script and (pick is None or kept in pick):
            named += 1
            write_png(os.path.join(args.out, "%s_s%d_%d.png"
                                   % (script, scene, named)),
                      width, height, data)
    shutil.rmtree(dump_dir, ignore_errors=True)
    print("%s: %d distinct pictures out of %d frames -> %s"
          % (name, kept, args.frames // args.every, out_dir))
    if named:
        print("   scene %d: %s" % (scene, ", ".join("%s_s%d_%d.png"
                                                    % (script, scene, n)
                                                    for n in range(1, named + 1))))
    elif kept:
        print("   say whose scene they are with --label <script>:<scene>")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
