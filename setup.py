"""Prepare private Samurai II Android game data for the Switch wrapper."""

import argparse
from hashlib import file_digest
from pathlib import Path, PurePosixPath
from shutil import copy2, copyfileobj
import subprocess
import sys
import tempfile
from zipfile import ZipFile

ROOT = Path(__file__).resolve().parent
APK_SHA256 = "e1fd964849561ced8fc377c0f45772146d840578e44c9c214782ef2c98c851f6"
LIBS = ("libmain.so", "libunity.so", "libil2cpp.so")
IMAGE = "ghcr.io/vita2hos/devcontainer/vita2hos:latest"


def prepare(apk, output, hd, seen):
    with apk.open("rb") as stream:
        if file_digest(stream, "sha256").hexdigest() != APK_SHA256:
            raise SystemExit("Unsupported APK. Setup requires the exact ARMv7 v1.5.0 build listed in the README.")
    if output.exists():
        raise SystemExit(f"Output already exists: {output}. Choose a new output directory.")
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix="samurai-setup-", dir=output.parent) as temporary:
        work = Path(temporary)
        game = work / "samurai_ii_android"
        game.mkdir()
        copy2(apk, game / "game.apk")
        with ZipFile(apk) as archive:
            used = set()
            for member in archive.infolist():
                path = PurePosixPath(member.filename)
                if member.is_dir() or not path.parts or path.parts[0] != "assets":
                    continue
                if ".." in path.parts or "\\" in member.filename or ":" in member.filename or member.filename.casefold() in used:
                    raise SystemExit(f"Invalid or colliding archive path: {member.filename}")
                used.add(member.filename.casefold())
                target = game.joinpath(*path.parts)
                target.parent.mkdir(parents=True, exist_ok=True)
                with archive.open(member) as src, target.open("wb") as dst:
                    copyfileobj(src, dst)
            (game / "lib").mkdir()
            for library in LIBS:
                (game / "lib" / library).write_bytes(archive.read(f"lib/armeabi-v7a/{library}"))
        data = game / "assets/bin/Data"
        subprocess.run([sys.executable, str(ROOT / "tools/extract_android_shaders.py"), str(data), str(work / "shaders")], check=True)
        for shader in (ROOT / "shaders/compat").glob("*.glsl"):
            copy2(shader, work / "shaders" / shader.name)
        if seen:
            for shader in seen.glob("*.glsl"):
                copy2(shader, work / "shaders" / shader.name)
        copy2(ROOT / "tools/translate_shaders.py", work / "translate_shaders.py")
        subprocess.run(["docker", "run", "--rm", "--mount", f"type=bind,src={work},dst=/work",
                        "-w", "/work", IMAGE, "python3", "translate_shaders.py",
                        "shaders", "compiled", "samurai_ii_android/shaders.pak"], check=True)
        if hd:
            from tools.upscale_props import upscale_props
            parts = sorted(data.glob("sharedassets24.assets.split*"))
            for path, contents in zip(parts, upscale_props(parts), strict=True):
                path.write_bytes(contents)
        game.rename(output)
    print(f"Prepared private game data at {output}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("apk", type=Path, help="your supported Samurai II Android APK")
    parser.add_argument("--output", type=Path, default=ROOT / "dist/switch/samurai_ii_android")
    parser.add_argument("--original-textures", action="store_true", help="use the original barrel and prop atlas")
    parser.add_argument("--seen", type=Path, help="optional shader_miss directory from your own Switch")
    args = parser.parse_args()
    prepare(args.apk.resolve(), args.output.resolve(), not args.original_textures, args.seen)


if __name__ == "__main__":
    main()
