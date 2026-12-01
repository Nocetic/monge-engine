"""Orca motoruna bağlanan Monge araçları için ortak derleme bayrakları.

Bayraklar Orca build.ninja içindeki OrcaSlicer_profile_validator hedefinden okunur: aynı libslic3r
bağımlılıklarına sahip küçük bir araçtır. Orca kaynağı değiştirilmez.
"""
import re
import shlex
import subprocess
import sys
from pathlib import Path

ORCA = Path("/Volumes/MongeDev/sources/OrcaSlicer")
BUILD = ORCA / "build/arm64"


def _ninja_block(text: str, header_prefix: str) -> dict:
    start = text.index(header_prefix)
    block = {}
    for line in text[start:].splitlines()[1:]:
        if not line.startswith("  "):
            break
        key, _, value = line.strip().partition(" = ")
        block[key] = value
    return block


def flags() -> tuple[list[str], list[str]]:
    """(derleme bayrakları, bağlama bayrakları + kütüphaneler)."""
    ninja = (BUILD / "build.ninja").read_text()
    c = _ninja_block(ninja, "build src/CMakeFiles/OrcaSlicer_profile_validator.dir/dev-utils/OrcaSlicer_profile_validator.cpp.o:")
    l = _ninja_block(ninja, "build src/OrcaSlicer_profile_validator.app/Contents/MacOS/OrcaSlicer_profile_validator:")
    compile_args = [*shlex.split(c["DEFINES"]), *shlex.split(c["INCLUDES"]), *shlex.split(c["FLAGS"])]
    # LINK_LIBRARIES içindeki göreli yollar Orca derleme dizinine göredir.
    libs = [a if a.startswith(("-", "/")) or not re.search(r"\.(a|tbd|dylib)$", a) else str(BUILD / a)
            for a in shlex.split(l["LINK_LIBRARIES"])]
    link_args = [*shlex.split(l["FLAGS"]), *shlex.split(l.get("LINK_FLAGS", "")), *shlex.split(l.get("LINK_PATH", "")), *libs]
    return compile_args, link_args


def run(name: str, cmd: list[str]) -> None:
    print(f"[{name}]", flush=True)
    result = subprocess.run(cmd, cwd=BUILD)
    if result.returncode != 0:
        print(f"{name} başarısız: {result.returncode}", file=sys.stderr)
        sys.exit(result.returncode)
