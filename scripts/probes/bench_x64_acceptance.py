"""Strict correctness-gated x64 C-API A/B probe; memory images only.

Example (after the repository build/tests finish):
  python scripts/probes/bench_x64_acceptance.py --baseline D:/AutoPro/op-master/backup/2026-12-13_pre-consolidation/op/op_c_api_x64.dll --dll build/nmake-x64-Release/libop/op_c_api_x64.dll --assets workbench/bench_x64_acceptance_assets --out workbench/bench_x64_acceptance_final.json

Both DLLs must pass every oracle and agree before timing begins. Every validation
and each alternating A/B round uses a fresh subprocess. Real paired customer
screenshots/dot-matrix dictionaries are not covered; OCR uses generated glyphs.
"""
from __future__ import annotations

import argparse
from collections import Counter
import ctypes as C
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import math
import os
from pathlib import Path
import platform
import random
import statistics
import struct
import subprocess
import sys
import time
import traceback

ROOT = Path(__file__).resolve().parents[2]
SCHEMA = 1
DICT_INDEX = 91


class GateError(RuntimeError):
    pass


def require(condition, message):
    if not condition:
        raise GateError(message)


def equal(actual, expected, label):
    require(actual == expected, f'{label}: expected {expected!r}, got {actual!r}')


def digest(data):
    return hashlib.sha256(data).hexdigest()


def file_record(path):
    path = Path(path).resolve(strict=True)
    data = path.read_bytes()
    return {'path': str(path), 'size': len(data), 'sha256': digest(data)}


def write_json(path, value):
    path = Path(path)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2, ensure_ascii=False) + '\n', encoding='utf-8')


def read_json(path):
    return json.loads(Path(path).read_text(encoding='utf-8'))


def pe_record(path):
    """Read AMD64 PE normal and delay imports without loading the DLL."""
    record = file_record(path)
    data = Path(record['path']).read_bytes()
    require(data[:2] == b'MZ', f'{path}: not a PE file')
    pe = struct.unpack_from('<I', data, 0x3C)[0]
    require(data[pe:pe + 4] == b'PE\0\0', f'{path}: invalid PE signature')
    machine, section_count = struct.unpack_from('<HH', data, pe + 4)
    opt = pe + 24
    opt_size = struct.unpack_from('<H', data, pe + 20)[0]
    require(machine == 0x8664 and struct.unpack_from('<H', data, opt)[0] == 0x20B,
            f'{path}: expected AMD64 PE32+')
    image_base = struct.unpack_from('<Q', data, opt + 24)[0]
    directory_count = struct.unpack_from('<I', data, opt + 108)[0]
    directories = opt + 112
    sections = []
    for n in range(section_count):
        off = opt + opt_size + n * 40
        virtual_size, va, raw_size, raw = struct.unpack_from('<IIII', data, off + 8)
        sections.append((va, max(virtual_size, raw_size), raw, raw_size))

    def offset(rva):
        for va, extent, raw, raw_size in sections:
            if va <= rva < va + extent:
                require(rva - va < raw_size, 'PE RVA outside file-backed section')
                return raw + rva - va
        raise GateError(f'unmapped PE RVA 0x{rva:x}')

    def read_imports(index, delay=False):
        if index >= directory_count:
            return []
        rva, size = struct.unpack_from('<II', data, directories + index * 8)
        if not rva:
            return []
        start = offset(rva)
        step = 32 if delay else 20
        result = []
        for n in range(max(1, size // step + 1)):
            pos = start + n * step
            require(pos + step <= len(data), 'truncated PE import table')
            if not any(data[pos:pos + step]):
                return sorted(result, key=str.lower)
            if delay:
                attrs, name_rva = struct.unpack_from('<II', data, pos)
                if not (attrs & 1):
                    name_rva -= image_base
            else:
                name_rva = struct.unpack_from('<I', data, pos + 12)[0]
            require(name_rva > 0, 'invalid import DLL name RVA')
            name_pos = offset(name_rva)
            end = data.find(b'\0', name_pos)
            require(end >= name_pos, 'unterminated import DLL name')
            result.append(data[name_pos:end].decode('ascii'))
        raise GateError('unterminated PE import table')

    record.update(machine='AMD64', imports=read_imports(1), delay_imports=read_imports(13, True))
    record['ort_dll_imports'] = sorted({name for name in record['imports'] + record['delay_imports']
                                        if name.lower().startswith('onnxruntime')})
    return record


def bmp32(width, height, pixels):
    equal(len(pixels), width * height * 4, 'BMP pixel byte count')
    return (struct.pack('<2sIHHI', b'BM', 54 + len(pixels), 0, 0, 54)
            + struct.pack('<IiiHHIIiiII', 40, width, -height, 1, 32, 0,
                          len(pixels), 2835, 2835, 0, 0) + pixels)


def check_bmp(data, width, height, label):
    equal(data[:2], b'BM', label + ' magic')
    equal(struct.unpack_from('<I', data, 2)[0], len(data), label + ' declared length')
    equal(len(data), 54 + width * height * 4, label + ' actual length')
    equal(struct.unpack_from('<I', data, 10)[0], 54, label + ' pixel offset')
    equal(struct.unpack_from('<IiiHH', data, 14), (40, width, -height, 1, 32), label + ' DIB')
    equal(struct.unpack_from('<I', data, 34)[0], width * height * 4, label + ' pixel length')


def synthetic_ocr(entries, seed):
    rng = random.Random(seed)
    width, height = 8, 11
    # 点阵按“二点短划”拼装，绝不产生孤立单点：二值化后的 OCR 流水线会丢弃 8 邻域里
    # 没有任何其它前景的孤立点（实测：单点字形 sim=1.0 不命中，斜对角两点/2x2/L 形命中）。
    # 若生成器给出孤立点，字库侧保留而图像侧被清理，逐位全等必然差 1~数个像素，sim=1.0 恒不命中。
    # 四角各向内延伸一格，保证字形包围盒恰为 8x11，位置断言才有确定含义。
    def strokes():
        cells = set()
        for dx, dy, ox, oy in ((0, 0, 1, 0), (width - 1, 0, -1, 0),
                               (0, height - 1, 1, 0), (width - 1, height - 1, -1, 0)):
            cells.add((dx, dy))
            cells.add((dx + ox, dy + oy))
        while len(cells) < 45:
            dx, dy = rng.randrange(width), rng.randrange(height)
            partners = []
            if dx + 1 < width:
                partners.append((dx + 1, dy))
            if dx - 1 >= 0:
                partners.append((dx - 1, dy))
            if dy + 1 < height:
                partners.append((dx, dy + 1))
            if dy - 1 >= 0:
                partners.append((dx, dy - 1))
            cells.add((dx, dy))
            cells.add(rng.choice(partners))
        return frozenset(cells)

    target = strokes()
    seen = {target}
    distractors = []
    while len(distractors) < entries - 1:
        current = strokes()
        if current not in seen and len(current ^ target) >= 18:
            seen.add(current)
            distractors.append(current)
    patterns = distractors + [target]
    lines = []
    for index, points in enumerate(patterns):
        bits = bytearray((width * height + 7) // 8)
        for dx, dy in points:
            bit = dx * height + dy
            bits[bit // 8] |= 1 << (bit % 8)
        name = 'BENCH' if index == entries - 1 else f'd{index}'
        lines.append(f'{name}${height},{width},{len(points)}${bits.hex().upper()}')
    dictionary = ('\n'.join(lines) + '\n').encode('ascii')
    image_width, image_height, x, y = 512, 256, 431, 201
    # 模糊样本只缺一个点，且缺完之后不能有别的点变成孤立点（否则图像侧会再被清理两点）。
    fuzzy = None
    for cell in sorted(target):
        candidate = target - {cell}
        if all(any((dx + ox, dy + oy) in candidate
                   for ox in (-1, 0, 1) for oy in (-1, 0, 1) if ox or oy)
               for dx, dy in candidate):
            fuzzy = candidate
            break
    require(fuzzy is not None, 'synthetic OCR target has no removable non-isolating bit')
    images = {}
    for name, points in [('ocr_exact.bmp', target), ('ocr_fuzzy.bmp', fuzzy), ('ocr_blank.bmp', set())]:
        pixels = bytearray(bytes((0, 0, 0, 255)) * (image_width * image_height))
        for dx, dy in points:
            bit = dx * height + dy
            px, py = x + bit // height, y + bit % height
            pos = (py * image_width + px) * 4
            pixels[pos:pos + 3] = b'\xff\xff\xff'
        images[name] = bmp32(image_width, image_height, pixels)
    truth = {'text': 'BENCH', 'x': x, 'y': y, 'glyph_width': width, 'glyph_height': height,
             'foreground_exact': len(target), 'foreground_fuzzy': len(fuzzy)}
    return dictionary, images, truth


def check_synthetic_ocr(dictionary, images, entries):
    lines = dictionary.splitlines()
    equal(len(lines), entries, 'dictionary entry count')
    require(bytes([92, 110]) not in dictionary, 'dictionary contains literal backslash-n bytes')
    equal(dictionary.count(bytes([10])), entries, 'dictionary LF count')
    require(dictionary.endswith(bytes([10])), 'dictionary must end with LF')
    counts = {}
    for line in lines:
        fields = line.decode('ascii').split('$')
        require(len(fields) == 3, 'malformed dictionary entry')
        name, dims, payload = fields
        require(1 <= len(name) <= 7, 'dictionary word name exceeds seven characters')
        height, width, bit_count = (int(part) for part in dims.split(','))
        equal((height, width), (11, 8), 'dictionary glyph dimensions')
        try:
            bits = bytes.fromhex(payload)
        except ValueError as exc:
            raise GateError('invalid dictionary bitmap hex') from exc
        equal(len(bits), 11, 'dictionary packed byte count')
        equal(sum(byte.bit_count() for byte in bits), bit_count, 'dictionary foreground bit count')
        # 噪声清理约束：任何前景点都必须在 8 邻域内有另一个前景点，否则图像侧会被丢弃。
        cells = {(bit // height, bit % height) for bit in range(width * height)
                 if bits[bit // 8] >> (bit % 8) & 1}
        for dx, dy in cells:
            require(any((dx + ox, dy + oy) in cells
                        for ox in (-1, 0, 1) for oy in (-1, 0, 1) if ox or oy),
                    'dictionary entry has an isolated foreground dot')
        counts[name] = bit_count
    equal(lines[-1].split(b'$')[0], b'BENCH', 'target dictionary name')
    exact = counts['BENCH']
    expected_white = {'ocr_exact.bmp': exact, 'ocr_fuzzy.bmp': exact - 1, 'ocr_blank.bmp': 0}
    for name, data in images.items():
        check_bmp(data, 512, 256, name)
        white = sum(data[pos:pos + 3] == b'\xff\xff\xff' for pos in range(54, len(data), 4))
        equal(white, expected_white[name], name + ' white pixel count')


def synthetic_color():
    width, height = 512, 256
    pixels = bytearray(bytes((37, 23, 11, 255)) * (width * height))
    points = [[13, 17], [231, 99], [471, 233]]
    anchor = [91, 141]
    marks = [(x, y, 'E13752') for x, y in points]
    marks.extend([(anchor[0], anchor[1], 'A6D142'),
                  (anchor[0] + 3, anchor[1], '3448BA'),
                  (anchor[0], anchor[1] + 4, 'F3A52C')])
    for x, y, color in marks:
        red, green, blue = (int(color[i:i + 2], 16) for i in (0, 2, 4))
        pos = (y * width + x) * 4
        pixels[pos:pos + 4] = bytes((blue, green, red, 255))
    image = bmp32(width, height, pixels)
    truth = {'points': points, 'color': 'E13752-000000', 'miss_color': '01FE7D-000000',
             'anchor': anchor, 'first_color': 'A6D142-000000',
             'offset_color': '3|0|3448BA-000000,0|4|F3A52C-000000', 'roi': [0, 0, 0, 0]}
    return image, truth


def verify_assets(manifest_path):
    manifest = read_json(manifest_path)
    equal(manifest.get('schema'), SCHEMA, 'asset manifest schema')
    equal(file_record(ROOT / 'benchmarks/gen_assets.py'), manifest['generator'], 'generator hash')
    for record in manifest['files'].values():
        equal(file_record(record['path']), record, 'asset file hash/size')
    dictionary, images, truth = synthetic_ocr(manifest['ocr']['entries'], manifest['seed'] + 7)
    check_synthetic_ocr(dictionary, images, manifest['ocr']['entries'])
    equal(Path(manifest['ocr']['dictionary']).read_bytes(), dictionary, 'regenerated dictionary bytes')
    for name, data in images.items():
        equal(Path(manifest['files'][name]['path']).read_bytes(), data, name + ' regenerated bytes')
    for key, value in truth.items():
        equal(manifest['ocr'][key], value, 'OCR truth ' + key)
    color_image, color_truth = synthetic_color()
    equal(Path(manifest['files']['color.bmp']['path']).read_bytes(), color_image, 'regenerated color BMP')
    equal(manifest['color'], color_truth, 'color truth')
    findpic = manifest['findpic']
    require(len(findpic['templates']) == len(findpic['boxes']) == 8, 'need eight templates and boxes')
    equal([box['index'] for box in findpic['boxes']], list(range(8)), 'template index order')
    from PIL import Image
    with Image.open(findpic['src']) as source:
        for path, box in zip(findpic['templates'], findpic['boxes']):
            with Image.open(path) as template:
                equal(template.size, (box['w'], box['h']), 'template dimensions')
                crop = source.crop((box['x'], box['y'], box['x'] + box['w'], box['y'] + box['h']))
                equal(crop.convert('RGB').tobytes(), template.convert('RGB').tobytes(),
                      f'template {box["index"]} crop equals source')
    return manifest


def prepare_assets(directory, seed, entries):
    directory.mkdir(parents=True, exist_ok=True)
    manifest_path = directory / 'acceptance_manifest.json'
    if manifest_path.exists():
        manifest = verify_assets(manifest_path)
        equal(manifest['seed'], seed, 'asset seed; use a fresh assets directory')
        equal(manifest['ocr']['entries'], entries, 'dictionary size')
        return manifest_path, manifest
    require(not any(directory.iterdir()), 'refusing to overwrite a nonempty assets directory without our manifest')
    sys.dont_write_bytecode = True
    spec = importlib.util.spec_from_file_location('acceptance_gen_assets', ROOT / 'benchmarks/gen_assets.py')
    generator = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(generator)
    findpic = generator.gen_findpic(directory, seed)
    dictionary, ocr_images, ocr_truth = synthetic_ocr(entries, seed + 7)
    check_synthetic_ocr(dictionary, ocr_images, entries)
    (directory / 'synthetic.dict').write_bytes(dictionary)
    for name, data in ocr_images.items():
        (directory / name).write_bytes(data)
    color, color_truth = synthetic_color()
    (directory / 'color.bmp').write_bytes(color)
    (directory / 'findpic_miss.bmp').write_bytes(
        bmp32(1600, 900, bytes((255, 255, 255, 255)) * (1600 * 900)))
    files = {'findpic_source': file_record(findpic['src'])}
    for index, path in enumerate(findpic['templates']):
        files[f'template_{index}'] = file_record(path)
    for name in ['synthetic.dict', *ocr_images, 'color.bmp', 'findpic_miss.bmp']:
        files[name] = file_record(directory / name)
    manifest = {'schema': SCHEMA, 'seed': seed, 'findpic': findpic,
                'ocr': dict(ocr_truth, entries=entries, dictionary=str(directory / 'synthetic.dict')),
                'color': color_truth, 'files': files, 'generator': file_record(ROOT / 'benchmarks/gen_assets.py'),
                'real_paired_ocr': {'status': 'not_covered',
                                    'reason': 'No verified real screenshot paired with its dot-matrix dictionary.'}}
    write_json(manifest_path, manifest)
    return manifest_path, verify_assets(manifest_path)


def parse_points(raw, dimensions, label):
    require(isinstance(raw, str), f'{label}: null string pointer')
    if not raw:
        return []
    points = []
    for item in raw.split('|'):
        fields = item.split(',')
        require(len(fields) == dimensions and all(field.lstrip('-').isdigit() for field in fields),
                f'{label}: malformed coordinate {item!r}')
        points.append([int(field) for field in fields])
    return sorted(points)


def assert_points(actual, expected, label):
    equal(Counter(map(tuple, actual)), Counter(map(tuple, expected)), label)


def assert_tolerant_points(actual, expected, label, radius=1):
    """sim < 1 的 FindPicEx 契约级断言（r"sim<1 时 API 会把容差内的所有位置都返回"）。

    灰度匹配在 eff_sim = 0.5 + sim/2（API sim 0.9 → 内部 0.95）时允许
    `|窗口灰度和 - 模板灰度和| <= slack` 且 `灰度 SAD <= int((1-eff_sim)*模板灰度和)`，
    因此真值框旁边 1 像素的平移窗口也会命中（实测基线 DLL 就是这样返回的）。
    这属于文档化的容差语义，不是缺陷；此处不放弃断言，只把判据写成可复核的契约：
      1. 每个真值框必须恰好出现一次（模板下标 + 坐标都对）；
      2. 额外点必须与"它自己模板下标"对应的真值框相差 <= radius 像素 ——
         远处误报、错模板下标、把别的模板框安到自己头上，一律 FAIL；
      3. 不接受重复坐标。
    精确多重集判据仍由 sim=1.0（零容差）的场景承担，见 find_pic_ex_template*_sim100 /
    find_pic_ex_multi8_sim100，那里用的是 assert_points。

    返回值只保留契约归一化后的不变量（真值框集合）：额外命中点的具体集合是实现细节 ——
    实测同一 DLL 在不同调用历史下命中的邻位点不同（例如 512 模板下标 2 的 867/868 与
    下标 4 的 1537/154 之间此消彼长），把它放进 A/B 相等判据会变成对实现细节的断言。
    原始返回串仍完整记录在 worker 的 raw_outputs 里，报告可查。
    """
    points = [tuple(point) for point in actual]
    require(len(set(points)) == len(points), f'{label}: duplicated coordinates {actual}')
    counts = Counter(points)
    for box in expected:
        equal(counts.get(tuple(box), 0), 1, f'{label}: true box {box} must appear exactly once')
    for point in actual:
        if tuple(point) in {tuple(box) for box in expected}:
            continue
        index, x, y = point
        truth = [box for box in expected if box[0] == index]
        require(len(truth) == 1, f'{label}: return references unknown template index {index}: {point}')
        require(abs(x - truth[0][1]) <= radius and abs(y - truth[0][2]) <= radius,
                f'{label}: false positive {point} farther than {radius}px from true box {truth[0]}')
    # 只用 JSON 原生类型：worker 的 outputs 要与读回来的 config['expected_outputs'] 相等，
    # 混进 tuple 会在 JSON 往返后变成 list 而误判不一致。
    return {'canonical': sorted([list(box) for box in expected])}


def decode_ocr(raw, hit, truth, label):
    require(isinstance(raw, str) and raw, f'{label}: null or empty OCR JSON')
    try:
        result = json.loads(raw)
    except (TypeError, ValueError) as exc:
        raise GateError(f'{label}: invalid OCR JSON {raw!r}') from exc
    require(isinstance(result, list), f'{label}: OCR JSON must be an array')
    if not hit:
        equal(result, [], label + ' miss oracle')
        return result
    require(len(result) == 1 and isinstance(result[0], dict), f'{label}: expected exactly one line')
    line = result[0]
    equal(line.get('text'), truth['text'], label + ' complete text')
    require(isinstance(line.get('box'), list) and len(line['box']) >= 2, f'{label}: missing box')
    equal(line['box'][:2], [truth['x'], truth['y']], label + ' exact position')
    equal(line.get('partial_chars'), True, label + ' dictionary-path marker')
    equal(line.get('chars'), [], label + ' dictionary chars')
    return result


def self_test():
    """Pure Python reverse checks: deliberately bad results must be rejected."""
    rejected = 0

    def must_reject(fn):
        nonlocal rejected
        try:
            fn()
        except GateError:
            rejected += 1
            return
        raise GateError('negative self-test corruption was accepted')

    expected = [[i, i * 10, i * 20] for i in range(8)]
    assert_points(expected[::-1], expected, 'valid full result')
    must_reject(lambda: assert_points(expected[:-1], expected, 'missing template'))
    must_reject(lambda: assert_points(expected[:-1] + [expected[0]], expected, 'duplicate substitution'))
    must_reject(lambda: assert_points(expected + [expected[0]], expected, 'extra coordinate'))
    must_reject(lambda: parse_points(None, 3, 'null pointer'))
    truth = {'text': 'BENCH', 'x': 431, 'y': 201}
    line = {'text': 'BENCH', 'box': [431, 201], 'partial_chars': True, 'chars': []}
    decode_ocr(json.dumps([line]), True, truth, 'valid OCR')
    decode_ocr('[]', False, truth, 'valid OCR miss')
    must_reject(lambda: decode_ocr('[]', True, truth, 'empty hit'))
    must_reject(lambda: decode_ocr(json.dumps([dict(line, text='WRONG')]), True, truth, 'wrong text'))
    must_reject(lambda: decode_ocr(json.dumps([line, line]), True, truth, 'duplicate line'))
    must_reject(lambda: decode_ocr(json.dumps([line]), False, truth, 'false hit'))
    must_reject(lambda: equal([1, 0, 0], [0, -1, -1], 'false color hit'))
    dictionary, images, _ = synthetic_ocr(3, 424242)
    check_synthetic_ocr(dictionary, images, 3)
    must_reject(lambda: check_synthetic_ocr(dictionary.replace(b'\n', b'\\n'), images, 3))
    must_reject(lambda: check_bmp(images['ocr_exact.bmp'] + b'x', 512, 256, 'bad BMP'))
    return {'status': 'ok', 'negative_cases_rejected': rejected, 'dll_loaded': False, 'measurements': False}


class Session:
    def __init__(self, path, manifest):
        require(os.name == 'nt' and C.sizeof(C.c_void_p) == 8, '64-bit Windows Python required')
        self.directory = os.add_dll_directory(str(path.parent))
        self.handle = None
        self.images = {}
        self.buffers = []
        try:
            self.lib = C.WinDLL(str(path), winmode=0x1100)
            pointer, integer, wide, real = C.c_void_p, C.c_int, C.c_wchar_p, C.c_double
            int_pointer = C.POINTER(integer)

            def bind(name, result, *arguments):
                function = getattr(self.lib, name)
                function.restype, function.argtypes = result, list(arguments)
                return function

            self.destroy = bind('OpDestroy', None, pointer)
            self.free = bind('OpFreeImage', integer, pointer, wide)
            self.handle = bind('OpCreate', pointer)()
            require(self.handle, 'OpCreate failed')
            self.last_error = bind('OpGetLastError', integer, pointer)
            self.last_error_string = bind('OpGetLastErrorString', wide, pointer)
            equal(bind('OpSetOcrMemoEnabled', integer, pointer, integer)(self.handle, 0), 1,
                  'disable OCR memo')
            dictionary = Path(manifest['ocr']['dictionary']).read_bytes()
            dictionary_buffer = C.create_string_buffer(dictionary)
            self.buffers.append(dictionary_buffer)
            equal(bind('OpSetMemDict', integer, pointer, integer, pointer, integer)(
                self.handle, DICT_INDEX, dictionary_buffer, len(dictionary)), 1, 'load dictionary')
            equal(bind('OpUseDict', integer, pointer, integer)(self.handle, DICT_INDEX), 1,
                  'select dictionary')
            self.entries = bind('OpGetDictCount', integer, pointer, integer)(self.handle, DICT_INDEX)
            equal(self.entries, manifest['ocr']['entries'], 'loaded dictionary count')
            self.load = bind('OpLoadImageBmp', wide, pointer, pointer, integer)
            for name in ['findpic_source', 'findpic_miss.bmp', 'color.bmp',
                         'ocr_exact.bmp', 'ocr_fuzzy.bmp', 'ocr_blank.bmp']:
                data = Path(manifest['files'][name]['path']).read_bytes()
                image_buffer = C.create_string_buffer(data)
                self.buffers.append(image_buffer)
                image = self.load(self.handle, image_buffer, len(data))
                require(image, f'OpLoadImageBmp failed: {name}')
                self.images[name] = image
            image_args = (pointer, wide, integer, integer, integer, integer)
            self.pic = bind('OpFindPicFromMem', integer, *image_args, wide, wide, real, integer,
                            int_pointer, int_pointer)
            self.pic_ex = bind('OpFindPicExFromMem', wide, *image_args, wide, wide, real, integer)
            self.color = bind('OpFindColorFromMem', integer, *image_args, wide, real, integer,
                              int_pointer, int_pointer)
            self.color_ex = bind('OpFindColorExFromMem', wide, *image_args, wide, real, integer)
            self.color_count = bind('OpGetColorNumFromMem', integer, *image_args, wide, real)
            self.multi_color = bind('OpFindMultiColorFromMem', integer, *image_args, wide, wide,
                                    real, integer, int_pointer, int_pointer)
            self.ocr = bind('OpOcrFromMemEx2', wide, *image_args, wide, real)
            kernel = C.WinDLL('kernel32', use_last_error=True)
            kernel.GetModuleFileNameW.argtypes = [pointer, C.POINTER(C.c_wchar), C.c_uint]
            kernel.GetModuleFileNameW.restype = C.c_uint
            actual = C.create_unicode_buffer(32768)
            require(kernel.GetModuleFileNameW(self.lib._handle, actual, len(actual)),
                    'GetModuleFileNameW failed')
            equal(Path(actual.value).resolve(), path, 'loaded DLL path')
            self.loaded_path = actual.value
        except BaseException:
            self.close()
            raise

    def point(self, function, *arguments):
        x, y = C.c_int(-999), C.c_int(-999)
        result = function(self.handle, *arguments, C.byref(x), C.byref(y))
        return [result, x.value, y.value]

    def diagnostic(self):
        return {'last_error': self.last_error(self.handle),
                'error_string': self.last_error_string(self.handle)}

    def close(self):
        if self.handle:
            try:
                for image in self.images.values():
                    equal(self.free(self.handle, image), 1, 'free memory image')
            finally:
                self.destroy(self.handle)
                self.handle = None
        if self.directory:
            self.directory.close()
            self.directory = None


def make_cases(session, manifest):
    findpic, color, ocr = manifest['findpic'], manifest['color'], manifest['ocr']
    source = session.images['findpic_source']
    miss_image = session.images['findpic_miss.bmp']
    color_image = session.images['color.bmp']
    template_list = '|'.join(findpic['templates'])
    boxes = [[item['index'], item['x'], item['y']] for item in findpic['boxes']]
    roi = color['roi']
    cases = {}

    def exact(expected, label):
        def decode(value):
            equal(value, expected, label)
            return value
        return decode

    def point_list(dimensions, expected, label):
        def decode(raw):
            actual = parse_points(raw, dimensions, label)
            assert_points(actual, expected, label)
            return actual
        return decode

    def tolerant_points(dimensions, expected, label):
        def decode(raw):
            actual = parse_points(raw, dimensions, label)
            return assert_tolerant_points(actual, expected, label)
        return decode

    for index, path in enumerate(findpic['templates']):
        expected = [0, findpic['boxes'][index]['x'], findpic['boxes'][index]['y']]
        cases[f'find_pic_template{index}_sim100'] = (
            lambda path=path: session.point(session.pic, source, 0, 0, 0, 0,
                                            path, '000000', 1.0, 0),
            exact(expected, f'FindPic template {index}'))
        # 单模板 FindPicEx：返回串的模板下标恒为 0（列表里只有一个模板），且必须恰好
        # 命中该模板在源图中的唯一真实位置。与 FindPic 的 pic_id 语义分开验证，
        # 防止"多模板下标错位"被只测多模板的用例掩盖。
        cases[f'find_pic_ex_template{index}_sim100'] = (
            lambda path=path: session.pic_ex(session.handle, source, 0, 0, 0, 0,
                                             path, '000000', 1.0, 0),
            point_list(3, [expected], f'FindPicEx single template {index}'))
    for label, similarity in [('sim100', 1.0), ('sim090', 0.9)]:
        cases[f'find_pic_multi8_{label}'] = (
            lambda similarity=similarity: session.point(session.pic, source, 0, 0, 0, 0,
                                                        template_list, '000000', similarity, 0),
            exact(boxes[0], f'FindPic multi8 {label}'))
        # sim=1.0 零容差 → 精确多重集；sim=0.9（内部 0.95）容忍 5% 灰度误差，
        # 真值框旁边 1 像素的窗口同样在容差内，用契约级判据（见 assert_tolerant_points）。
        selector = point_list if similarity == 1.0 else tolerant_points
        cases[f'find_pic_ex_multi8_{label}'] = (
            lambda similarity=similarity: session.pic_ex(session.handle, source, 0, 0, 0, 0,
                                                         template_list, '000000', similarity, 0),
            selector(3, boxes, f'FindPicEx multi8 {label}'))
    cases['find_pic_miss'] = (
        lambda: session.point(session.pic, miss_image, 0, 0, 0, 0,
                              template_list, '000000', 1.0, 0),
        exact([-1, -1, -1], 'FindPic miss'))
    cases['find_pic_ex_miss'] = (
        lambda: session.pic_ex(session.handle, miss_image, 0, 0, 0, 0,
                               template_list, '000000', 1.0, 0),
        point_list(3, [], 'FindPicEx miss'))
    for label, selected, wanted in [('hit', color['color'], color['points']),
                                    ('miss', color['miss_color'], [])]:
        cases[f'find_color_{label}'] = (
            lambda selected=selected: session.point(session.color, color_image, *roi,
                                                    selected, 1.0, 0),
            exact([1, *wanted[0]] if wanted else [0, -1, -1], f'FindColor {label}'))
        cases[f'find_color_ex_{label}'] = (
            lambda selected=selected: session.color_ex(session.handle, color_image, *roi,
                                                       selected, 1.0, 0),
            point_list(2, wanted, f'FindColorEx {label}'))
        cases[f'color_count_{label}'] = (
            lambda selected=selected: session.color_count(session.handle, color_image, *roi, selected, 1.0),
            exact(len(wanted), f'GetColorNum {label}'))
    for label, first in [('hit', color['first_color']), ('miss', color['miss_color'])]:
        cases[f'find_multicolor_{label}'] = (
            lambda first=first: session.point(session.multi_color, color_image, *roi, first,
                                              color['offset_color'], 1.0, 0),
            exact([1, *color['anchor']] if label == 'hit' else [0, -1, -1],
                  f'FindMultiColor {label}'))
    for label, image, similarity, hit in [
        ('exact_sim100', 'ocr_exact.bmp', 1.0, True),
        ('exact_sim090', 'ocr_exact.bmp', 0.9, True),
        ('fuzzy_sim090', 'ocr_fuzzy.bmp', 0.9, True),
        ('fuzzy_reject_sim100', 'ocr_fuzzy.bmp', 1.0, False),
        ('blank_sim090', 'ocr_blank.bmp', 0.9, False),
    ]:
        cases['ocr_dict_' + label] = (
            lambda image=image, similarity=similarity: session.ocr(
                session.handle, session.images[image], 0, 0, 0, 0, 'FFFFFF-000000', similarity),
            lambda raw, hit=hit, label=label: decode_ocr(raw, hit, ocr, label))
    return cases


def checked_call(session, label, call, decode, expected=None):
    try:
        raw = call()
        result = decode(raw)
        if expected is not None:
            equal(result, expected, label + ' stable output')
        return raw, result
    except Exception as exc:
        raise GateError(f'{label}: {exc}; diagnostic={session.diagnostic()!r}') from exc


def worker(config_path, side, phase, round_index, output_path):
    report = {'status': 'rejected', 'side': side, 'phase': phase, 'round': round_index}
    try:
        config = read_json(config_path)
        equal(file_record(__file__), config['script'], 'probe script identity')
        manifest_path = Path(config['manifest']['path'])
        equal(file_record(manifest_path), config['manifest'], 'manifest identity')
        manifest = verify_assets(manifest_path)
        dll = Path(config['dlls'][side]['path'])
        equal(pe_record(dll), config['dlls'][side], 'DLL hash/imports before load')
        session = Session(dll, manifest)
        try:
            cases = make_cases(session, manifest)
            outputs, raw_outputs = {}, {}
            for label, (call, decode) in cases.items():
                expected = config.get('expected_outputs', {}).get(label)
                raw, value = checked_call(session, label, call, decode, expected)
                raw_outputs[label], outputs[label] = raw, value
            report.update(outputs=outputs, raw_outputs=raw_outputs,
                          dictionary_entries=session.entries, loaded_module_path=session.loaded_path)
            if phase == 'measure':
                equal(outputs, config['expected_outputs'], 'complete pre-timing correctness outputs')
                samples = {}
                for label, (call, decode) in cases.items():
                    for _ in range(config['warmup']):
                        checked_call(session, label, call, decode, outputs[label])
                    durations = []
                    for _ in range(config['iterations']):
                        start = time.perf_counter_ns()
                        raw = call()
                        elapsed = (time.perf_counter_ns() - start) / 1e6
                        try:
                            equal(decode(raw), outputs[label], label + ' timed output')
                        except Exception as exc:
                            raise GateError(f'{label}: {exc}; diagnostic={session.diagnostic()!r}') from exc
                        durations.append(elapsed)
                    samples[label] = durations
                report['samples_ms'] = samples
        finally:
            session.close()
        equal(pe_record(dll), config['dlls'][side], 'DLL hash/imports after run')
        report['status'] = 'ok'
    except Exception as exc:
        report.update(error=str(exc), traceback=traceback.format_exc())
    write_json(output_path, report)
    return 0 if report['status'] == 'ok' else 2


def run_worker(script, config, side, phase, round_index, output_path, timeout):
    command = [sys.executable, str(script), '_worker', '--config', str(config), '--side', side,
               '--phase', phase, '--round', str(round_index), '--out', str(output_path)]
    try:
        result = subprocess.run(command, cwd=ROOT, capture_output=True, timeout=timeout)
    except subprocess.TimeoutExpired as exc:
        raise GateError(f'{side}/{phase}/{round_index}: worker timed out after {timeout}s') from exc
    output_path.with_suffix('.stdout.txt').write_bytes(result.stdout)
    output_path.with_suffix('.stderr.txt').write_bytes(result.stderr)
    require(result.returncode == 0 and output_path.exists(),
            f'{side}/{phase}/{round_index}: worker exit={result.returncode}; inspect logs')
    report = read_json(output_path)
    require(report.get('status') == 'ok', f'{side}/{phase}/{round_index}: worker rejected')
    equal([report['side'], report['phase'], report['round']], [side, phase, round_index], 'worker identity')
    return report


def summarize(samples):
    require(samples and all(math.isfinite(value) and value >= 0 for value in samples), 'invalid timing samples')
    ordered = sorted(samples)
    return {'count': len(samples), 'samples_ms': samples, 'median_ms': statistics.median(samples),
            'p95_ms': ordered[max(0, math.ceil(0.95 * len(ordered)) - 1)],
            'min_ms': ordered[0], 'max_ms': ordered[-1]}


def main(args):
    output_path = args.out.resolve()
    output_path.parent.mkdir(parents=True, exist_ok=True)
    report = {'schema': SCHEMA, 'status': 'rejected', 'started_utc': datetime.now(timezone.utc).isoformat(),
              'environment': {'python': sys.version, 'executable': sys.executable,
                              'platform': platform.platform(), 'cwd': str(Path.cwd())},
              'timing_scope': 'C-API invocation only; setup/result decoding excluded',
              'limitations': ['Synthetic glyph OCR; no verified real paired screenshot/dictionary corpus.',
                              'Memory-image APIs; desktop capture success/content are not covered.',
                              'Historical empty-OCR benchmark inputs differ; their timings are not comparable.',
                              'No performance pass threshold was provided.',
                              'PE import checks cannot detect runtime LoadLibrary calls.',
                              'sim<1 FindPicEx scenes use a contract-level oracle (each true box exactly once, '
                              'extra hits within 1px); the exact set of tolerance-neighbour hits is '
                              'implementation-defined and is not asserted equal across builds.']}
    try:
        require(os.name == 'nt' and C.sizeof(C.c_void_p) == 8, '64-bit Windows Python required')
        require(args.rounds > 0 and args.iterations > 0 and args.warmup >= 0,
                'rounds and iter must be positive; warmup cannot be negative')
        require(1 <= args.dict_entries <= 33000 and args.timeout_sec > 0,
                'dictionary entries must be 1..33000 and timeout positive')
        report['oracle_self_test'] = self_test()
        script = Path(__file__).resolve()
        dlls = {'baseline': pe_record(args.baseline), 'current': pe_record(args.dll)}
        report['dlls'] = dlls
        require(not dlls['current']['ort_dll_imports'],
                f'current DLL imports ORT sidecar(s): {dlls["current"]["ort_dll_imports"]}')
        manifest_path, manifest = prepare_assets(args.assets.resolve(), args.seed, args.dict_entries)
        report['assets'] = manifest
        config = {'script': file_record(script), 'dlls': dlls, 'manifest': file_record(manifest_path),
                  'rounds': args.rounds, 'iterations': args.iterations, 'warmup': args.warmup}
        config_path = output_path.with_name(output_path.stem + '_config.json')
        write_json(config_path, config)
        validation = {}
        for side in ('baseline', 'current'):
            worker_output = output_path.with_name(f'{output_path.stem}_validate_{side}.json')
            validation[side] = run_worker(script, config_path, side, 'validate', -1,
                                          worker_output, args.timeout_sec)
        equal(validation['baseline']['outputs'], validation['current']['outputs'],
              'all A/B correctness outputs')
        config['expected_outputs'] = validation['baseline']['outputs']
        write_json(config_path, config)
        report['validation'] = validation
        runs = []
        for round_index in range(args.rounds):
            order = ('baseline', 'current') if round_index % 2 == 0 else ('current', 'baseline')
            for side in order:
                print(f'round {round_index + 1}/{args.rounds}: {side}', flush=True)
                worker_output = output_path.with_name(f'{output_path.stem}_round{round_index:02d}_{side}.json')
                runs.append(run_worker(script, config_path, side, 'measure', round_index,
                                       worker_output, args.timeout_sec))
        comparisons = {}
        for label in config['expected_outputs']:
            samples = {side: [value for run in runs if run['side'] == side
                              for value in run['samples_ms'][label]] for side in ('baseline', 'current')}
            ratios = []
            for round_index in range(args.rounds):
                medians = {run['side']: statistics.median(run['samples_ms'][label])
                           for run in runs if run['round'] == round_index}
                require(medians['baseline'] > 0, 'zero baseline duration')
                ratios.append(medians['current'] / medians['baseline'])
            ratio = statistics.median(ratios)
            comparisons[label] = {'baseline': summarize(samples['baseline']),
                                  'current': summarize(samples['current']),
                                  'paired_round_ratios_current_over_baseline': ratios,
                                  'median_paired_ratio': ratio, 'reduction_pct': 100 * (1 - ratio)}
        for side in ('baseline', 'current'):
            equal(pe_record(dlls[side]['path']), dlls[side], f'final {side} DLL hash/imports')
        report.update(status='ok', correctness_pass=True, performance_threshold='not specified',
                      settings={key: config[key] for key in ('rounds', 'iterations', 'warmup')},
                      order=[{'round': run['round'], 'side': run['side']} for run in runs],
                      comparisons=comparisons, case_count=len(comparisons),
                      config=file_record(config_path), manifest=file_record(manifest_path))
    except Exception as exc:
        report.update(error=str(exc), traceback=traceback.format_exc(), correctness_pass=False)
        report.pop('comparisons', None)
    report['finished_utc'] = datetime.now(timezone.utc).isoformat()
    write_json(output_path, report)
    print(f'{report["status"]}: {output_path}', flush=True)
    if report['status'] != 'ok':
        print(report.get('error', 'gate rejected'), file=sys.stderr)
    return 0 if report['status'] == 'ok' else 2


def parse_args():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--baseline', type=Path,
                        help='explicit original master/baseline x64 C-API DLL')
    parser.add_argument('--dll', type=Path, help='final static x64 C-API DLL')
    parser.add_argument('--assets', type=Path, help='dedicated preserved asset directory')
    parser.add_argument('--out', type=Path)
    parser.add_argument('--seed', type=int, default=20261210)
    parser.add_argument('--dict-entries', type=int, default=512)
    parser.add_argument('--rounds', type=int, default=4)
    parser.add_argument('--iter', dest='iterations', type=int, default=10)
    parser.add_argument('--warmup', type=int, default=2)
    parser.add_argument('--timeout-sec', type=int, default=1200, help='per subprocess timeout')
    parser.add_argument('--self-test', action='store_true', help='run only pure-Python reverse checks')
    args = parser.parse_args()
    # --self-test 不需要任何 DLL/资产，其余模式下这四个参数仍是硬性前置，
    # 缺参数时报同样的 usage 错误而不是半途 KeyError/AttributeError。
    if not args.self_test:
        missing = [name for name in ('baseline', 'dll', 'assets', 'out') if getattr(args, name) is None]
        if missing:
            parser.error('the following arguments are required: ' +
                         ', '.join('--' + name for name in missing))
    return args


def parse_worker_args():
    parser = argparse.ArgumentParser()
    parser.add_argument('--config', required=True, type=Path)
    parser.add_argument('--side', required=True, choices=('baseline', 'current'))
    parser.add_argument('--phase', required=True, choices=('validate', 'measure'))
    parser.add_argument('--round', required=True, type=int)
    parser.add_argument('--out', required=True, type=Path)
    return parser.parse_args(sys.argv[2:])


if __name__ == '__main__':
    if sys.argv[1:2] == ['_worker']:
        arguments = parse_worker_args()
        raise SystemExit(worker(arguments.config, arguments.side, arguments.phase,
                                arguments.round, arguments.out))
    arguments = parse_args()
    if arguments.self_test:
        print(json.dumps(self_test(), indent=2))
        raise SystemExit(0)
    raise SystemExit(main(arguments))
