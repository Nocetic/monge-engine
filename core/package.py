#!/usr/bin/env python3
"""monge-engine paketini oluşturur: motor programı, Monge Core kütüphanesi, lisans ve motorun ihtiyaç
duyduğu, Orca'dan türeyen tüm veriler. Arayüz uygulaması bu paketi olduğu gibi kopyalar
(macOS: Monge.app/Contents/Helpers/MongeEngine.bundle) ve verileri yalnızca buradan okur; Orca'dan türeyen
hiçbir dosya uygulamanın kendi kaynaklarında durmaz.

Düzen (macOS paketi; kendi imzasıyla, uygulamanın Contents/Helpers klasörüne olduğu gibi kopyalanır):
  MongeEngine.bundle/Contents/Info.plist
  MacOS/monge-engine, Frameworks/libMongeCore.dylib
  Resources/LICENSE (AGPL-3.0), NOTICE.md, PROTOCOL.md, engine.json
  Resources/orca      Orca resources dizininin motorun kullandığı alt kümesi
  Resources/schema    ayar şeması, Orca arayüz yerleşimi, Türkçe ayar metinleri (Orca çevirilerinden)
  Resources/printers  yazıcı kataloğu: çözülmüş Orca profilleri ve ürün görselleri
  Resources/profiles  varsayılan profil (Kobra X) ve test modeli

Kullanım: python3 core/package.py [çıktı_dizini]   (önce: python3 core/build.py)
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
BUILD = Path(os.environ.get("MONGE_CORE_BUILD", "/Volumes/MongeDev/build/monge-core"))  # core/build.py çıktısı
ORCA = Path("/Volumes/MongeDev/sources/OrcaSlicer")
OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("/Volumes/MongeDev/build/MongeEngine.bundle")

# libslic3r'ın dilimleme, kalibrasyon ve proje yolunda okuduğu kaynaklar (resources_dir() kullanımları).
# Yazı tipleri (yalnızca STEP metin şekilleri), web/hms/görseller (Orca arayüzü) alınmaz.
ORCA_SUBSET = ["info", "flush", "printers", "calib", "profiles/hotend.stl"]


def copy(src: Path, dst: Path) -> None:
    dst.parent.mkdir(parents=True, exist_ok=True)
    if src.is_dir():
        shutil.copytree(src, dst, ignore=shutil.ignore_patterns(".DS_Store"))
    else:
        shutil.copy2(src, dst)


def main() -> int:
    for required in (BUILD / "monge-engine", BUILD / "libMongeCore.dylib"):
        if not required.exists():
            print(f"eksik: {required} (önce core/build.py)", file=sys.stderr)
            return 1
    if OUT.exists():
        shutil.rmtree(OUT)  # yalnızca bu betiğin kendi çıktısı
    contents = OUT / "Contents"
    resources = contents / "Resources"
    copy(BUILD / "monge-engine", contents / "MacOS/monge-engine")
    copy(BUILD / "libMongeCore.dylib", contents / "Frameworks/libMongeCore.dylib")
    copy(ORCA / "LICENSE.txt", resources / "LICENSE")
    copy(HERE / "PROTOCOL.md", resources / "PROTOCOL.md")
    (contents / "Info.plist").write_text("""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>com.nocetic.monge.engine</string>
  <key>CFBundleName</key><string>monge-engine</string>
  <key>CFBundleExecutable</key><string>monge-engine</string>
  <key>CFBundlePackageType</key><string>BNDL</string>
  <key>CFBundleShortVersionString</key><string>0.1.0</string>
  <key>CFBundleVersion</key><string>1</string>
  <key>NSHumanReadableCopyright</key><string>AGPL-3.0 — Monge Core + OrcaSlicer</string>
</dict></plist>
""")
    for item in ORCA_SUBSET:
        copy(ORCA / "resources" / item, resources / "orca" / item)
    copy(ROOT / "outputs/schema", resources / "schema")
    copy(ROOT / "outputs/printers", resources / "printers")
    copy(ROOT / "work/engine-smoke/input", resources / "profiles/default")

    commit = subprocess.run(["git", "-C", str(ORCA), "rev-parse", "HEAD"], capture_output=True, text=True).stdout.strip()
    (resources / "NOTICE.md").write_text(f"""# monge-engine

Monge'nin dilimleme motoru: Monge Core (`core/`) + OrcaSlicer 2.4.2 motoru (libslic3r).

- Lisans: GNU Affero General Public License v3.0 (`LICENSE`). Kaynak kodu: Monge Core ve bu paketin
  oluşturulma betikleri ile OrcaSlicer kaynağı (commit `{commit or 'bilinmiyor'}`, değiştirilmeden).
- Bu klasör ayrı bir programdır. Monge uygulaması onu kütüphane olarak bağlamaz; `PROTOCOL.md`'deki
  protokolle ayrı süreç olarak konuşur.
- `orca`, `printers` (profiller, ürün görselleri) ve `schema` içindeki
  çeviriler OrcaSlicer deposundan türetilmiştir; ürün görsellerinin hakları ilgili üreticilere ait olabilir.
""")
    manifest = {"engine": subprocess.run([str(contents / "MacOS/monge-engine"), "version"], capture_output=True, text=True).stdout.strip(),
                "orca_commit": commit, "protocol": 1}
    (resources / "engine.json").write_text(json.dumps(manifest, ensure_ascii=False, indent=1))
    size = sum(p.stat().st_size for p in OUT.rglob("*") if p.is_file())
    print(f"{OUT} ({size / 1048576:.1f} MB)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
