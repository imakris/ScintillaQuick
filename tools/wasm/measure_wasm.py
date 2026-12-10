#!/usr/bin/env python3
"""Measure application artifacts and Wasm sections without modifying them."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import shutil
import subprocess

SECTION_NAMES = {0: 'custom', 1: 'type', 2: 'import', 3: 'function', 4: 'table', 5: 'memory',
                 6: 'global', 7: 'export', 8: 'start', 9: 'element', 10: 'code', 11: 'data',
                 12: 'data_count', 13: 'tag'}

def leb128(data, offset):
    result, shift = 0, 0
    while True:
        byte = data[offset]
        offset += 1
        result |= (byte & 127) << shift
        if not byte & 128:
            return result, offset
        shift += 7
        if shift > 35:
            raise ValueError('invalid section length')

def wasm_sections(data):
    if data[:8] != b'\x00asm\x01\x00\x00\x00':
        raise ValueError('not a WebAssembly 1 module')
    offset = 8
    sections = []
    while offset < len(data):
        section_id = data[offset]
        length, start = leb128(data, offset + 1)
        if start + length > len(data):
            raise ValueError('section exceeds module bounds')
        section = {'id': section_id, 'name': SECTION_NAMES.get(section_id, 'unknown'),
                   'payload_bytes': length, 'total_bytes': start + length - offset}
        if section_id == 0:
            name_size, name_start = leb128(data, start)
            section['custom_name'] = data[name_start:name_start + name_size].decode('utf-8')
        sections.append(section)
        offset = start + length
    return sections

def brotli_size(data):
    try:
        import brotli
        return len(brotli.compress(data, quality=11))
    except ImportError:
        node = shutil.which('node')
        if not node:
            return None
        code = "const fs=require('node:fs'),z=require('node:zlib'); const b=fs.readFileSync(0);console.log(z.brotliCompressSync(b,{params:{[z.constants.BROTLI_PARAM_QUALITY]:11}}).length);"
        return int(subprocess.run([node, '-e', code], input=data, stdout=subprocess.PIPE, check=True).stdout)

def measure(path, brotli):
    data = path.read_bytes()
    result = {'file': str(path), 'bytes': len(data), 'gzip9_bytes': len(gzip.compress(data, compresslevel=9, mtime=0)),
              'brotli11_bytes': brotli_size(data) if brotli else None,
              'sha256': hashlib.sha256(data).hexdigest()}
    if path.suffix == '.wasm':
        result['sections'] = wasm_sections(data)
    return result

def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('files', nargs='+', type=Path)
    parser.add_argument('--output', type=Path)
    parser.add_argument('--no-brotli', action='store_true')
    args = parser.parse_args()
    results = [measure(path, not args.no_brotli) for path in args.files]
    text = json.dumps(results, indent=2) + '\n'
    if args.output:
        args.output.write_text(text)
    else:
        print(text, end='')

if __name__ == '__main__':
    main()
