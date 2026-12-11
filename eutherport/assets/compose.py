#!/usr/bin/env python3
"""
Compose an original 4-channel PAL ProTracker .mod ("Starlight Valkyrie")
for Otomedius-EutherPort, and render music.ogg for the browser UI.
"""
import math
import pathlib
import random
import struct
import subprocess
import tempfile

OUT_DIR = pathlib.Path(__file__).resolve().parent

# Standard ProTracker PAL periods (finetune 0), octaves 1..3
PERIODS = {
    "C-1": 856, "C#1": 808, "D-1": 762, "D#1": 720, "E-1": 678, "F-1": 640,
    "F#1": 604, "G-1": 570, "G#1": 538, "A-1": 508, "A#1": 480, "B-1": 453,
    "C-2": 428, "C#2": 404, "D-2": 381, "D#2": 360, "E-2": 339, "F-2": 320,
    "F#2": 302, "G-2": 285, "G#2": 269, "A-2": 254, "A#2": 240, "B-2": 226,
    "C-3": 214, "C#3": 202, "D-3": 190, "D#3": 180, "E-3": 170, "F-3": 160,
    "F#3": 151, "G-3": 143, "G#3": 135, "A-3": 127, "A#3": 120, "B-3": 113,
}


def clamp_s8(x: float) -> int:
    return max(-128, min(127, int(round(x))))


def make_samples():
    rng = random.Random(20261211)
    samples = []

    # 1: Bright arcade pulse-saw lead (looped 32-byte waveform)
    s1 = bytes(
        clamp_s8(110 * (0.65 * (1.0 if (i % 32) < 10 else -1.0) + 0.35 * (2.0 * ((i % 32) / 32.0) - 1.0))) & 0xFF
        for i in range(64)
    )
    samples.append(("Starlight Lead", s1, 56, 0, 64))

    # 2: Punchy octave synth bass (looped 64-byte waveform)
    s2 = bytes(
        clamp_s8(118 * (0.7 * math.sin(2 * math.pi * i / 64.0) + 0.45 * (1.0 if (i % 32) < 16 else -1.0))) & 0xFF
        for i in range(64)
    )
    samples.append(("Hyper Bass", s2, 60, 0, 64))

    # 3: Sparkly arcade arpeggio chime (looped 32-byte triangle/square blend)
    s3 = bytes(
        clamp_s8(96 * (0.6 * math.sin(2 * math.pi * i / 32.0) + 0.4 * math.sin(6 * math.pi * i / 32.0))) & 0xFF
        for i in range(64)
    )
    samples.append(("Star Chime", s3, 44, 0, 64))

    # 4: Synthesized arcade kick (one-shot, 1024 bytes)
    kick = bytearray()
    phase = 0.0
    for i in range(1024):
        t = i / 1024.0
        freq = 0.24 * math.exp(-t * 6.5) + 0.035
        phase += freq * 2.0 * math.pi
        env = math.exp(-t * 4.2)
        kick.append(clamp_s8(124 * env * math.sin(phase)) & 0xFF)
    samples.append(("Arcade Kick", bytes(kick), 64, 0, 2))

    # 5: Crisp snare (one-shot, 1024 bytes)
    snare = bytearray()
    for i in range(1024):
        t = i / 1024.0
        env = math.exp(-t * 6.0)
        tone = math.sin(2 * math.pi * i * 0.09) * math.exp(-t * 14.0)
        noise = rng.uniform(-1.0, 1.0)
        snare.append(clamp_s8(118 * env * (0.78 * noise + 0.22 * tone)) & 0xFF)
    samples.append(("Crisp Snare", bytes(snare), 54, 0, 2))

    # 6: Closed hi-hat (one-shot, 256 bytes)
    hat = bytearray()
    for i in range(256):
        t = i / 256.0
        env = math.exp(-t * 11.0)
        hat.append(clamp_s8(95 * env * rng.uniform(-1.0, 1.0)) & 0xFF)
    samples.append(("Hi-Hat", bytes(hat), 34, 0, 2))

    return samples


def encode_cell(note=None, inst=0, fx=0, param=0):
    period = PERIODS[note] if note else 0
    b0 = (inst & 0xF0) | ((period >> 8) & 0x0F)
    b1 = period & 0xFF
    b2 = ((inst & 0x0F) << 4) | (fx & 0x0F)
    b3 = param & 0xFF
    return bytes((b0, b1, b2, b3))


def empty_pattern():
    return [[(None, 0, 0, 0) for _ in range(4)] for _ in range(64)]


def fill_drums(pat, fill_end=False):
    for r in range(64):
        if r % 8 == 0 or r % 16 == 10:
            pat[r][3] = ("C-2", 4, 0, 0)
        elif r % 8 == 4:
            pat[r][3] = ("E-2", 5, 0, 0)
        elif r % 2 == 0:
            pat[r][3] = ("C-3", 6, 0, 0)
    if fill_end:
        for r in (56, 58, 60, 61, 62, 63):
            pat[r][3] = ("F-2" if r < 60 else "G-2", 5, 0, 0)


def fill_bass(pat, chords):
    # chords: list of 4 root notes (16 rows each)
    for bar, root in enumerate(chords):
        hi = root[:-1] + str(int(root[-1]) + 1)
        for step in range(16):
            r = bar * 16 + step
            n = hi if (step % 2 == 1) else root
            pat[r][1] = (n, 2, 0, 0)


def fill_arp(pat, chords_arp):
    # chords_arp: list of 4 tuples (root_note, arp_xy)
    for bar, (note, xy) in enumerate(chords_arp):
        for step in range(0, 16, 4):
            r = bar * 16 + step
            pat[r][2] = (note, 3, 0x0, xy)
            pat[r + 2][2] = (None, 0, 0x0, xy)


def build_patterns():
    patterns = []

    # Pattern 0: Energetic Space Intro (Am - F - G - E)
    p0 = empty_pattern()
    p0[0][0] = (None, 0, 0xF, 0x05)   # Speed 5
    p0[0][2] = (None, 0, 0xF, 0x94)   # BPM 148
    fill_drums(p0, fill_end=True)
    fill_bass(p0, ["A-1", "F-1", "G-1", "E-1"])
    fill_arp(p0, [("A-2", 0x37), ("F-2", 0x47), ("G-2", 0x47), ("E-2", 0x47)])
    mel0 = [
        (0, "E-3"), (4, "A-2"), (6, "B-2"), (8, "C-3"), (12, "B-2"), (14, "A-2"),
        (16, "C-3"), (20, "F-2"), (22, "A-2"), (24, "C-3"), (28, "D-3"), (30, "C-3"),
        (32, "D-3"), (36, "G-2"), (38, "B-2"), (40, "D-3"), (44, "E-3"), (46, "D-3"),
        (48, "E-3"), (52, "G#2"), (54, "B-2"), (56, "E-3"), (60, "D-3"), (62, "B-2"),
    ]
    for r, n in mel0:
        p0[r][0] = (n, 1, 0x4, 0x42) if r > 0 else (n, 1, 0xF, 0x05)
    patterns.append(p0)

    # Pattern 1: Heroic Main Theme A (Am - F - C - G)
    p1 = empty_pattern()
    fill_drums(p1)
    fill_bass(p1, ["A-1", "F-1", "C-2", "G-1"])
    fill_arp(p1, [("A-2", 0x37), ("F-2", 0x47), ("C-3", 0x47), ("G-2", 0x47)])
    mel1 = [
        (0, "A-2"), (2, "C-3"), (4, "E-3"), (8, "D-3"), (10, "C-3"), (12, "B-2"), (14, "C-3"),
        (16, "A-2"), (20, "F-2"), (22, "A-2"), (24, "C-3"), (28, "D-3"), (30, "E-3"),
        (32, "G-3"), (36, "E-3"), (38, "C-3"), (40, "D-3"), (44, "E-3"), (46, "C-3"),
        (48, "D-3"), (52, "B-2"), (54, "G-2"), (56, "B-2"), (60, "C-3"), (62, "D-3"),
    ]
    for r, n in mel1:
        p1[r][0] = (n, 1, 0x4, 0x52)
    patterns.append(p1)

    # Pattern 2: Heroic Main Theme B (F - G - Am - E)
    p2 = empty_pattern()
    fill_drums(p2, fill_end=True)
    fill_bass(p2, ["F-1", "G-1", "A-1", "E-1"])
    fill_arp(p2, [("F-2", 0x47), ("G-2", 0x47), ("A-2", 0x37), ("E-2", 0x47)])
    mel2 = [
        (0, "F-3"), (4, "E-3"), (6, "D-3"), (8, "C-3"), (12, "A-2"), (14, "C-3"),
        (16, "G-3"), (20, "F-3"), (22, "E-3"), (24, "D-3"), (28, "B-2"), (30, "D-3"),
        (32, "E-3"), (34, "F-3"), (36, "E-3"), (38, "D-3"), (40, "C-3"), (44, "A-2"),
        (48, "B-2"), (52, "E-3"), (56, "G#3"), (60, "E-3"), (62, "B-2"),
    ]
    for r, n in mel2:
        p2[r][0] = (n, 1, 0x4, 0x62)
    patterns.append(p2)

    # Pattern 3: Soaring Starlight Chorus (C - G - Am - Em)
    p3 = empty_pattern()
    fill_drums(p3)
    fill_bass(p3, ["C-2", "G-1", "A-1", "E-1"])
    fill_arp(p3, [("C-3", 0x47), ("G-2", 0x47), ("A-2", 0x37), ("E-2", 0x37)])
    mel3 = [
        (0, "G-3"), (4, "E-3"), (6, "C-3"), (8, "G-3"), (10, "A-3"), (12, "G-3"), (14, "E-3"),
        (16, "D-3"), (20, "B-2"), (22, "G-2"), (24, "D-3"), (26, "E-3"), (28, "D-3"), (30, "B-2"),
        (32, "C-3"), (36, "A-2"), (38, "E-2"), (40, "A-2"), (42, "B-2"), (44, "C-3"), (46, "D-3"),
        (48, "E-3"), (52, "G-3"), (56, "B-3"), (60, "G-3"), (62, "E-3"),
    ]
    for r, n in mel3:
        p3[r][0] = (n, 1, 0x4, 0x53)
    patterns.append(p3)

    # Pattern 4: Hyper Climax Turnaround (F - G - C - E)
    p4 = empty_pattern()
    fill_drums(p4, fill_end=True)
    fill_bass(p4, ["F-1", "G-1", "C-2", "E-1"])
    fill_arp(p4, [("F-2", 0x47), ("G-2", 0x47), ("C-3", 0x47), ("E-2", 0x47)])
    mel4 = [
        (0, "A-3"), (4, "G-3"), (6, "F-3"), (8, "E-3"), (12, "F-3"), (14, "A-3"),
        (16, "B-3"), (20, "A-3"), (22, "G-3"), (24, "F-3"), (28, "G-3"), (30, "B-3"),
        (32, "C-3"), (34, "E-3"), (36, "G-3"), (38, "C-3"), (40, "E-3"), (42, "G-3"), (44, "A-3"), (46, "G-3"),
        (48, "G#3"), (52, "E-3"), (56, "B-2"), (60, "E-3"), (62, "G#3"),
    ]
    for r, n in mel4:
        p4[r][0] = (n, 1, 0x4, 0x63)
    patterns.append(p4)

    return patterns


def write_mod(path: pathlib.Path):
    samples = make_samples()
    patterns = build_patterns()
    order = [0, 1, 2, 1, 2, 3, 4, 3, 4]

    out = bytearray()
    out += b"Starlight Valkyrie".ljust(20, b"\0")[:20]

    for i in range(31):
        if i < len(samples):
            name, data, vol, loop_start, loop_len = samples[i]
            out += name.encode("ascii").ljust(22, b"\0")[:22]
            out += struct.pack(">HBBHH", len(data) // 2, 0, vol, loop_start // 2, loop_len // 2)
        else:
            out += b"\0" * 22 + struct.pack(">HBBHH", 0, 0, 0, 0, 1)

    out += bytes((len(order), 127))
    out += bytes(order).ljust(128, b"\0")
    out += b"M.K."

    for pat in patterns:
        for row in pat:
            for cell in row:
                out += encode_cell(*cell)

    for _, data, _, _, _ in samples:
        out += data

    path.write_bytes(out)
    print(f"Wrote {path} ({len(out):,} bytes)")


def render_ogg(mod_path: pathlib.Path, ogg_path: pathlib.Path):
    subprocess.run([
        "ffmpeg", "-y", "-v", "warning", "-i", str(mod_path),
        "-c:a", "libvorbis", "-q:a", "5", str(ogg_path),
    ], check=True)
    print(f"Wrote {ogg_path} ({ogg_path.stat().st_size:,} bytes)")


if __name__ == "__main__":
    mod = OUT_DIR / "starlight-valkyrie.mod"
    ogg = OUT_DIR / "music.ogg"
    write_mod(mod)
    render_ogg(mod, ogg)
