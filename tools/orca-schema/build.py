#!/usr/bin/env python3
"""Monge ayar döküm aracını Orca'nın kendi derleme bayraklarıyla derler (bkz. tools/orcabuild.py).

Kullanım: python3 build.py [çıktı_dizini]
"""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import orcabuild  # noqa: E402

OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("/Volumes/MongeDev/build/monge-tools/orca-schema")


def main() -> int:
    compile_args, link_args = orcabuild.flags()
    OUT.mkdir(parents=True, exist_ok=True)
    obj = OUT / "dump_schema.o"
    exe = OUT / "monge-orca-schema-dump"
    orcabuild.run("compile", ["/usr/bin/c++", *compile_args, "-c", str(HERE / "dump_schema.cpp"), "-o", str(obj)])
    orcabuild.run("link", ["/usr/bin/c++", str(obj), "-o", str(exe), *link_args])
    print(exe)
    return 0


if __name__ == "__main__":
    sys.exit(main())
