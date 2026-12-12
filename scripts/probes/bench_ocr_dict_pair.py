"""Exact-output-gated, alternating C-API A/B for dot-matrix OCR (not ONNX).

Usage: python scripts/probes/bench_ocr_dict_pair.py --baseline DLL --current DLL
Synthetic pixels and dictionary share a fixed seed; OCR memo is disabled.
"""
from __future__ import annotations
import argparse
import ctypes as C
import hashlib
import json
import os
from pathlib import Path
import random
import statistics
import struct
import time

ROOT = Path(__file__).resolve().parents[2]


def assets(entries, seed):
    rng = random.Random(seed)
    width, height = 8, 11
    patterns = []
    while len(patterns) < entries:
        points = {0, height - 1, (width - 1) * height, width * height - 1}
        points.update(rng.sample(range(1, width * height - 1), 40))
        # Fixed foreground count keeps prefix-count filtering comparable.
        if len(points) != 44 or points in patterns:
            continue
        patterns.append(points)
    lines = []
    for i, points in enumerate(patterns):
        bits = bytearray((width * height + 7) // 8)
        for bit in points:
            bits[bit // 8] |= 1 << (bit % 8)
        name = 'BENCH' if i == entries - 1 else 'd%d' % i
        lines.append('%s$%d,%d,44$%s' % (name, height, width, bits.hex().upper()))
    dictionary = ('\n'.join(lines) + '\n').encode('utf-8')
    w, h, x, y = 512, 256, 431, 201
    pixels = bytearray(bytes((0, 0, 0, 255)) * (w * h))
    for bit in patterns[-1]:
        px, py = x + bit // height, y + bit % height
        off = (py * w + px) * 4
        pixels[off:off + 3] = b'\xff\xff\xff'
    bmp = struct.pack('<2sIHHI', b'BM', 54 + len(pixels), 0, 0, 54)
    bmp += struct.pack('<IiiHHIIiiII', 40, w, -h, 1, 32, 0, len(pixels), 2835, 2835, 0, 0)
    return dictionary, bmp + pixels


class Session:
    def __init__(self, path, dictionary, bmp):
        self.lib = C.WinDLL(str(path))
        p, i, s = C.c_void_p, C.c_int, C.c_wchar_p
        def bind(name, result, *params):
            fn = getattr(self.lib, name)
            fn.restype, fn.argtypes = result, list(params)
            return fn
        self.destroy = bind('OpDestroy', None, p)
        self.handle = bind('OpCreate', p)()
        assert self.handle, 'OpCreate failed'
        self.image = None
        self.free = bind('OpFreeImage', i, p, s)
        try:
            assert bind('OpSetOcrMemoEnabled', i, p, i)(self.handle, 0) == 1
            assert bind('OpSetMemDict', i, p, i, p, i)(self.handle, 91, dictionary, len(dictionary)) == 1
            assert bind('OpUseDict', i, p, i)(self.handle, 91) == 1
            self.entries = bind('OpGetDictCount', i, p, i)(self.handle, 91)
            self.image = bind('OpLoadImageBmp', s, p, p, i)(self.handle, bmp, len(bmp))
            assert self.image, 'image load failed'
            self.ocr = bind('OpOcrFromMemEx2', s, p, s, i, i, i, i, s, C.c_double)
        except BaseException:
            self.close()
            raise

    def run(self, similarity):
        return self.ocr(self.handle, self.image, 0, 0, 0, 0, 'FFFFFF-000000', similarity)

    def close(self):
        if self.handle:
            if self.image:
                self.free(self.handle, self.image)
            self.destroy(self.handle)
            self.handle = None


def pair(a, b, similarity, samples, negative):
    expected = a.run(similarity)
    observed = b.run(similarity)
    if negative:
        observed = (observed or '') + '!corrupt'
    if not expected or 'BENCH' not in expected or expected != observed:
        raise ValueError('OUTPUT GATE REJECTED: A=%r B=%r' % (expected, observed))
    ta, tb, ratios = [], [], []
    for n in range(samples + 2):
        durations = []
        for side in ((a, b) if n % 2 == 0 else (b, a)):
            start = time.perf_counter_ns()
            result = side.run(similarity)
            elapsed = (time.perf_counter_ns() - start) / 1e6
            if result != expected:
                raise ValueError('OUTPUT GATE REJECTED at sample %d' % n)
            durations.append(elapsed)
        aa, bb = durations if n % 2 == 0 else durations[::-1]
        if n >= 2:
            ta.append(aa)
            tb.append(bb)
            ratios.append(bb / aa)
    return dict(similarity=similarity, baseline_ms=statistics.median(ta),
                current_ms=statistics.median(tb), reduction_pct=100 * (1 - statistics.median(ratios)),
                baseline_samples_ms=ta, current_samples_ms=tb, output=expected)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--baseline', type=Path, required=True)
    ap.add_argument('--current', type=Path, required=True)
    ap.add_argument('--entries', type=int, default=512)
    ap.add_argument('--samples', type=int, default=15)
    ap.add_argument('--seed', type=int, default=424242)
    ap.add_argument('--out', type=Path)
    ap.add_argument('--negative-check', action='store_true')
    args = ap.parse_args()
    if not 1 <= args.entries <= 4096 or args.samples < 5:
        ap.error('entries must be 1..4096 and samples >= 5')
    dirs = [os.add_dll_directory(str(p.resolve())) for p in {
        ROOT / 'build/nmake-x64-Release/libop', args.baseline.parent, args.current.parent}]
    dictionary, bmp = assets(args.entries, args.seed)
    sessions = []
    try:
        for path in (args.baseline, args.current):
            sessions.append(Session(path.resolve(), dictionary, bmp))
        assert all(s.entries == args.entries for s in sessions), 'dictionary count mismatch'
        results = [pair(*sessions, sim, args.samples, args.negative_check) for sim in (1.0, 0.9)]
        report = dict(seed=args.seed, entries=args.entries, samples=args.samples,
                      dlls=[dict(path=str(p.resolve()), sha256=hashlib.sha256(p.read_bytes()).hexdigest())
                            for p in (args.baseline, args.current)],
                      dict_sha256=hashlib.sha256(dictionary).hexdigest(),
                      bmp_sha256=hashlib.sha256(bmp).hexdigest(), results=results)
        text = json.dumps(report, indent=2, ensure_ascii=False)
        if args.out:
            args.out.write_text(text, encoding='utf-8')
        print(text)
    finally:
        for session in reversed(sessions):
            session.close()
        for directory in dirs:
            directory.close()


if __name__ == '__main__':
    main()
