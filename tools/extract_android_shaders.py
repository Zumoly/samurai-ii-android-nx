"""Recover the Android build's shipped GLES2 sources from Unity shader assets."""

from pathlib import Path
from shutil import copy2
from struct import unpack_from
import re
import sys

import UnityPy
from UnityPy.enums import ShaderCompilerPlatform
from UnityPy.helpers.CompressionHelper import decompress_lz4

from translate_shaders import program_key, split_stages


def data_files(root):
    files = sorted(root.iterdir())
    for file in files:
        if not file.is_file() or file.name.endswith((".resS", ".resource")):
            continue
        stem, separator, number = file.name.rpartition(".split")
        if not separator:
            yield file.name, file.read_bytes()
        elif number == "0":
            parts = sorted(root.glob(stem + ".split*"), key=lambda p: int(p.name.rsplit(".split", 1)[1]))
            yield file.name, b"".join(part.read_bytes() for part in parts)


def gles_segments(data):
    for reader in UnityPy.load(data).objects:
        if reader.type.name != "Shader":
            continue
        shader = reader.read()
        if not shader.compressedBlob:
            continue
        blob = bytes(shader.compressedBlob)
        for platform, offsets, compressed, sizes in zip(
            shader.platforms, shader.offsets, shader.compressedLengths, shader.decompressedLengths
        ):
            if platform != int(ShaderCompilerPlatform.kShaderCompPlatformGLES20):
                continue
            if isinstance(offsets, int):
                offsets, compressed, sizes = [offsets], [compressed], [sizes]
            for start, compressed_size, uncompressed_size in zip(offsets, compressed, sizes):
                if compressed_size:
                    yield decompress_lz4(blob[start:start + compressed_size], uncompressed_size)


def extract(root, output, captures=None):
    output.mkdir(parents=True, exist_ok=True)
    keys = set()
    for name, data in data_files(root):
        try:
            for raw in gles_segments(data):
                for match in re.finditer(rb"#ifdef VERTEX", raw):
                    offset = match.start()
                    if offset < 4:
                        continue
                    length = unpack_from("<I", raw, offset - 4)[0]
                    if not 64 <= length <= len(raw) - offset:
                        continue
                    source = raw[offset:offset + length].decode("latin1")
                    stages = split_stages(source)
                    if stages:
                        key = program_key(*stages)
                        keys.add(key)
                        (output / f"{key:016x}.glsl").write_text(source, encoding="latin1", newline="\n")
        except (ValueError, OSError, IndexError) as error:
            if name.endswith((".assets", ".split0")) or data.startswith(b"UnityFS"):
                raise RuntimeError(f"Could not read Unity data {name}") from error
    if not keys:
        raise RuntimeError("No GLES2 shaders found")
    print(f"Extracted {len(keys)} distinct GLES2 programs")
    if captures:
        for capture in captures.glob("*.glsl"):
            copy2(capture, output / capture.name)


if __name__ == "__main__":
    extract(*(Path(argument) for argument in sys.argv[1:4]))
