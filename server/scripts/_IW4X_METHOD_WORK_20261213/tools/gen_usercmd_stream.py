"""Generate a CODOL usercmd packet (binary body) from the frozen reference encoder.

Usage: python gen_usercmd_stream.py <out.bin> <key_hex> <mode>
  mode = walk  : 32 cmds, forward, yaw fixed 90deg (16384)
         turn  : 32 cmds, forward, yaw +1024 per cmd
         idle  : 32 cmds, no move (baseline)
         reliable : 2 reliable texts then 8 forward cmds
"""
import sys, os

_HERE = os.path.dirname(os.path.abspath(__file__))
_PROJ = os.path.dirname(_HERE)
REF = os.environ.get(
    "CODOL_REF_DIR",
    os.path.join(os.path.dirname(_PROJ), "CODOL_SERVER_319_20261021", "tools"))
sys.path.insert(0, REF)
import ref_reader as R  # noqa: E402

out = sys.argv[1]
key = int(sys.argv[2], 16)
mode = sys.argv[3] if len(sys.argv) > 3 else "walk"

def mk(n=32, fwd=1, yaw0=16384, yaw_step=0, pitch0=0):
    cmds = []
    for i in range(n):
        cmds.append(R.Cmd(time=16 * (i + 1), pitch=pitch0, yaw=(yaw0 + yaw_step * i) & 0xFFFF,
                          forward=fwd, right=0, buttons=0))
    return cmds

if mode == "walk":
    body = R.encode_stream(mk(), key)
elif mode == "walk0":
    body = R.encode_stream(mk(yaw0=0), key)
elif mode == "yaw180":
    body = R.encode_stream(mk(yaw0=32768), key)
elif mode == "yaw90":
    body = R.encode_stream(mk(yaw0=16384), key)
elif mode == "pitch45":
    body = R.encode_stream(mk(yaw0=0, pitch0=8192), key)
elif mode == "match":
    cmds = []
    for i in range(32):
        cmds.append(R.Cmd(time=16 * (i + 1), yaw=0, forward=1, right=0,
                          weapon=106, buttons=1))
    body = R.encode_stream(cmds, key)
elif mode == "sprint":
    cmds = []
    for i in range(32):
        cmds.append(R.Cmd(time=16 * (i + 1), yaw=0, forward=1, right=0,
                          weapon=106, buttons=2))
    body = R.encode_stream(cmds, key)
elif mode == "fire":
    cmds = []
    for i in range(32):
        cmds.append(R.Cmd(time=16 * (i + 1), yaw=0, forward=0, right=0,
                          weapon=106, buttons=1))
    body = R.encode_stream(cmds, key)
elif mode == "jump":
    # Press the engine jump button (0x400) for 8 of every 32 commands; the
    # host-owned vertical physics (OL_JUMPHOST) consumes pm+8 & 0x400.
    cmds = []
    for i in range(32):
        cmds.append(R.Cmd(time=16 * (i + 1), yaw=0, forward=0, right=0,
                          buttons=(0x400 if i < 8 else 0)))
    body = R.encode_stream(cmds, key)
elif mode in ("crouch", "prone"):
    # One rising-edge stance toggle on the first command, then walk.
    b = 0x200 if mode == "crouch" else 0x100
    cmds = []
    for i in range(32):
        cmds.append(R.Cmd(time=16 * (i + 1), yaw=16384, forward=1, right=0,
                          buttons=(b if i == 0 else 0)))
    body = R.encode_stream(cmds, key)
elif mode == "yaw270":
    body = R.encode_stream(mk(yaw0=49152), key)
elif mode == "turn":
    body = R.encode_stream(mk(yaw_step=1024), key)
elif mode == "turn640":
    body = R.encode_stream(mk(n=640, yaw_step=64), key)
elif mode == "idle":
    body = R.encode_stream(mk(fwd=0), key)
elif mode == "reliable":
    # reliable section must precede the normal opcode; emulate gen_cases.add_rel
    w = R.BitWriter()
    for seq, text in ((1, "mr 1 1 custom2"), (2, "sj 3")):
        w.bits(2, 3); w.bytes_(seq, 4)
        for ch in text: w.bytes_(ord(ch), 1)
        w.bytes_(0, 1)
    w.bits(0, 3); w.bytes_(8, 1)
    old = R.Cmd()
    for c in mk(8):
        d = (c.time - old.time) & 0xFFFFFFFF
        if 1 <= d <= 255:
            w.bits(1, 1); w.bytes_(d, 1)
        else:
            w.bits(0, 1); w.bytes_(c.time & 0xFFFFFFFF, 4)
        w.bits(1 ^ (key & 1), 1); w.bits(1 ^ (key & 1), 1)
        fk = key
        w.bits((c.buttons & 1) ^ (fk & 1), 1)
        R._enc_delta(w, old.pitch, c.pitch & 0xFFFF, fk, 16, True)
        R._enc_delta(w, old.yaw, c.yaw & 0xFFFF, fk, 16, True)
        R._enc_delta(w, old.move(), c.move(), fk, 4, False)
        timed = (key ^ (c.time & 0xFFFFFFFF)) & 0xFFFFFFFF
        R._enc_delta(w, old.roll, c.roll & 0xFFFF, timed, 16, True)
        R._enc_delta(w, old.buttons >> 1, (c.buttons >> 1) & 0x1FFFFFFF, timed, 29, False)
        R._enc_delta(w, old.weapon, c.weapon & 0x7FF, timed, 11, False)
        R._enc_delta(w, old.word24, c.word24 & 0x7FF, timed, 11, False)
        R._enc_delta(w, old.word22, c.word22 & 0x7FF, timed, 11, False)
        w.bits(5, 3)
        old = c
    body = w.finish()
else:
    raise SystemExit("unknown mode " + mode)

with open(out, "wb") as f:
    f.write(body)
print("wrote %s %d bytes" % (out, len(body)))
