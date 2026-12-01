#!/usr/bin/env python3
"""Monge için arayüzsüz OpenSCAD paketi (Tasarla). OpenSCAD GPL'dir; uygulamaya bağlanmaz, ayrı süreç olarak
Monge.app/Contents/Helpers/OpenSCAD altında dağıtılır.

Adımlar (hepsi varsayılan; tek adım için --only deps|configure|build|assemble):
  deps       OpenSCAD'in kendi macOS bağımlılık betiğiyle taşınabilir bağımlılıklar (yalnızca arayüzsüz + Manifold için
             gerekenler; Qt, OpenCSG, cairo yok; Manifold kodu CGAL başlıklarını da istiyor) → <kaynak>/../libraries/install
  configure  CMake (NULLGL/HEADLESS, Manifold)
  build      ninja
  assemble   OpenSCAD.bundle (motor paketi gibi; Helpers altında imzalanabilsin diye):
             Contents/MacOS/openscad, Contents/Frameworks/*.dylib (@executable_path/../Frameworks),
             Contents/Resources/{fonts/ (Liberation), fonts.conf, libraries/monge.scad, openscad.sb (sandbox profili),
             LICENSE, SOURCE.md, VERSION}

Kullanım: python3 scripts/openscad/build.py [--only ADIM] [paket-dizini]
Varsayılan paket /Volumes/MongeDev/build/OpenSCAD.bundle.
"""
import argparse
import os
import shutil
import subprocess
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
SOURCE = Path("/Volumes/MongeDev/sources/openscad")
REMOTE = "https://github.com/openscad/openscad.git"
COMMIT = "e11e0d0634ab37d4b9c6eae9b74eaaf4d46408c1"  # 26 Kasım 2026 master
DEPLOY = SOURCE.parent / "libraries/install"
BUILD = Path("/Volumes/MongeDev/build/openscad-build")
DEFAULT_OUT = Path("/Volumes/MongeDev/build/OpenSCAD.bundle")
BISON = Path("/opt/homebrew/opt/bison/bin/bison")
DEPS = ["double_conversion", "boost", "eigen", "gmp", "mpfr", "gettext", "freetype", "libgraphite2", "harfbuzz", "openssl",
        "libzip", "fontconfig", "pcre2", "glib2", "onetbb", "lib3mf", "cgal"]
RESOURCES = REPO / "app/OpenSCAD"  # monge.scad ve sandbox profili (uygulama hedefinin kaynakları değil; pakete girer)


def run(cmd: list[str], cwd: Path, env: dict | None = None) -> None:
    print("+", " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, env=env, check=True)


def env() -> dict:
    e = dict(os.environ)
    e["PATH"] = f"{BISON.parent}:{DEPLOY / 'bin'}:/opt/homebrew/bin:{e['PATH']}"
    e["PKG_CONFIG_PATH"] = str(DEPLOY / "lib/pkgconfig")
    return e


def source() -> None:
    if not (SOURCE / ".git").exists():
        run(["git", "clone", REMOTE, str(SOURCE)], SOURCE.parent)
    head = subprocess.run(["git", "rev-parse", "HEAD"], cwd=SOURCE, capture_output=True, text=True).stdout.strip()
    if head != COMMIT:
        run(["git", "fetch", "--depth", "1", "origin", COMMIT], SOURCE)
        run(["git", "checkout", "--detach", COMMIT], SOURCE)
    run(["git", "submodule", "update", "--init", "--depth", "1", "submodules/manifold", "submodules/Clipper2"], SOURCE)


def deps() -> None:
    for package in DEPS:
        run(["./scripts/macosx-build-dependencies.sh", "-a", package], SOURCE, env())


def configure() -> None:
    BUILD.mkdir(parents=True, exist_ok=True)
    run(["cmake", "-G", "Ninja", str(SOURCE),
         "-DCMAKE_BUILD_TYPE=Release",
         f"-DCMAKE_PREFIX_PATH={DEPLOY}",
         "-DCMAKE_OSX_DEPLOYMENT_TARGET=12.0",
         "-DCMAKE_OSX_ARCHITECTURES=arm64",
         f"-DBISON_EXECUTABLE={BISON}",
         "-DNULLGL=ON", "-DHEADLESS=ON",
         "-DENABLE_MANIFOLD=ON", "-DUSE_BUILTIN_MANIFOLD=ON", "-DUSE_BUILTIN_CLIPPER2=ON",
         "-DENABLE_CGAL=ON", "-DENABLE_CAIRO=OFF", "-DENABLE_HIDAPI=OFF", "-DENABLE_SPNAV=OFF",
         "-DENABLE_TESTS=OFF", "-DENABLE_PYTHON=OFF", "-DUSE_MIMALLOC=OFF"], BUILD, env())


def build() -> None:
    run(["ninja", "OpenSCAD"], BUILD, env())


def linked(binary: Path) -> list[str]:
    out = subprocess.run(["otool", "-L", str(binary)], capture_output=True, text=True, check=True).stdout
    return [line.strip().split(" (")[0] for line in out.splitlines()[1:]]


def bundle_libraries(binary: Path, lib: Path) -> None:
    """Sistem dışı her dinamik kütüphaneyi Frameworks/'e kopyalar, yolları @executable_path/../Frameworks olarak yazar."""
    queue, seen = [binary], set()
    while queue:
        item = queue.pop()
        for dep in linked(item):
            name = Path(dep).name
            resolved = DEPLOY / "lib" / name if dep.startswith(("@rpath", "@loader_path")) else Path(dep)
            if dep.startswith(("/usr/lib", "/System")) or not resolved.exists() or resolved.resolve() == item.resolve():
                continue
            target = lib / name
            if name not in seen:
                seen.add(name)
                shutil.copy2(resolved.resolve(), target)
                os.chmod(target, 0o755)
                run(["install_name_tool", "-id", f"@executable_path/../Frameworks/{name}", str(target)], lib)
                queue.append(target)
            run(["install_name_tool", "-change", dep, f"@executable_path/../Frameworks/{name}", str(item)], lib)
    rpaths = subprocess.run(["otool", "-l", str(binary)], capture_output=True, text=True).stdout
    if str(DEPLOY / "lib") in rpaths:
        run(["install_name_tool", "-delete_rpath", str(DEPLOY / "lib"), str(binary)], lib)


def assemble(out: Path) -> None:
    if out.exists():
        shutil.rmtree(out)
    contents = out / "Contents"
    for d in ("MacOS", "Frameworks", "Resources/libraries"):
        (contents / d).mkdir(parents=True)
    binary = contents / "MacOS/openscad"
    shutil.copy2(BUILD / "OpenSCAD.app/Contents/MacOS/OpenSCAD", binary)  # macOS hedefi arayüzsüzde de .app üretir
    bundle_libraries(binary, contents / "Frameworks")
    resources = contents / "Resources"
    shutil.copytree(SOURCE / "fonts/Liberation-2.00.1", resources / "fonts/Liberation")
    (resources / "fonts.conf").write_text(
        '<?xml version="1.0"?>\n<!DOCTYPE fontconfig SYSTEM "fonts.dtd">\n<fontconfig>\n'
        '  <dir prefix="relative">fonts</dir>\n  <dir>/System/Library/Fonts</dir>\n  <dir>/Library/Fonts</dir>\n'
        '  <cachedir prefix="xdg">monge-fontconfig</cachedir>\n</fontconfig>\n', encoding="utf-8")
    shutil.copy2(RESOURCES / "monge.scad", resources / "libraries/monge.scad")
    shutil.copy2(RESOURCES / "openscad.sb", resources / "openscad.sb")
    shutil.copy2(SOURCE / "COPYING", resources / "LICENSE")
    (resources / "VERSION").write_text(COMMIT + "\n", encoding="utf-8")
    (resources / "SOURCE.md").write_text(
        f"# OpenSCAD\n\nGPL-2.0-or-later (`LICENSE`). Upstream: {REMOTE} commit {COMMIT}, unmodified.\n"
        "Corresponding source: https://github.com/Nocetic/monge-engine/releases (the tag matching your Monge\n"
        "version carries the OpenSCAD source with its submodules and the source archives of every bundled\n"
        "library in Frameworks/; each library keeps its own license).\n"
        "Build recipe: scripts/openscad/build.py in that repository (headless, Manifold).\n"
        "Monge runs this program as a separate process; it is not linked into the Monge app.\n"
        "Fonts: Liberation 2.00.1 (SIL Open Font License).\n", encoding="utf-8")
    (contents / "Info.plist").write_text(f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>com.nocetic.monge.openscad</string>
  <key>CFBundleName</key><string>openscad</string>
  <key>CFBundleExecutable</key><string>openscad</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
  <key>CFBundleShortVersionString</key><string>{COMMIT[:12]}</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>NSHumanReadableCopyright</key><string>GPL-2.0-or-later — OpenSCAD</string>
</dict></plist>
""", encoding="utf-8")
    run(["codesign", "--force", "--sign", "-", *map(str, sorted((contents / "Frameworks").iterdir()))], out)
    run(["codesign", "--force", "--sign", "-", str(out)], out)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--only", choices=["deps", "configure", "build", "assemble"])
    parser.add_argument("out", nargs="?", type=Path, default=DEFAULT_OUT)
    args = parser.parse_args()
    steps = [args.only] if args.only else ["deps", "configure", "build", "assemble"]
    if args.only in (None, "deps"):
        source()
    for step in steps:
        {"deps": deps, "configure": configure, "build": build, "assemble": lambda: assemble(args.out)}[step]()
    return 0


if __name__ == "__main__":
    sys.exit(main())
