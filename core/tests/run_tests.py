#!/usr/bin/env python3
"""Monge Core C testlerini sırayla çalıştırır ve özetler.

Kullanım: python3 core/tests/run_tests.py <derleme_dizini> [test_adı ...]
Profil: work/engine-smoke/input (Kobra X); modeller: work/test-models; çıktılar: <derleme_dizini>/test-out.
"""
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BUILD = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("/Volumes/MongeDev/build/monge-core")
ONLY = set(sys.argv[2:])
INPUT = ROOT / "work/engine-smoke/input"
MODELS = ROOT / "work/test-models"
ORCA = "/Volumes/MongeDev/sources/OrcaSlicer/resources"
OUT = BUILD / "test-out"
CUBE = INPUT / "cube-20mm.stl"

TESTS = {
    "mc_smoke": [INPUT / "machine.json", INPUT / "process.json", INPUT / "filament.json", CUBE, OUT / "smoke"],
    "mc_scene_test": [INPUT, CUBE, MODELS / "overhang-test.stl", OUT / "scene"],
    "mc_project_test": [INPUT, CUBE, MODELS / "overhang-test.stl", OUT / "project"],
    "mc_cut_test": [INPUT, MODELS, ORCA, OUT / "cut"],
    "mc_layer_test": [INPUT, MODELS / "sphere-100.stl", CUBE, OUT / "layer"],
    "mc_bed_test": [INPUT, CUBE, OUT / "bed"],
    "mc_slotmap_test": [INPUT, ROOT / "outputs/printers/profiles/prusa-mk4s-0-4-nozzle", CUBE, OUT / "slotmap"],
    "mc_compose_test": [INPUT, OUT / "compose"],
    "mc_paint_test": [INPUT, CUBE, MODELS / "overhang-test.stl", OUT / "paint"],
    "mc_multimaterial_test": [INPUT, CUBE, MODELS / "overhang-test.stl", OUT / "multimaterial"],
}

failed = []
for name, args in TESTS.items():
    if ONLY and name not in ONLY:
        continue
    exe = BUILD / name
    if not exe.exists():
        print(f"== {name}: derlenmemiş, atlandı")
        continue
    for a in args:
        if str(a).startswith(str(OUT)):
            Path(a).mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    p = subprocess.run([str(exe), *map(str, args)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    lines = p.stdout.splitlines()
    errors = [l for l in lines if "HATA" in l]
    print(f"== {name}: çıkış {p.returncode}, {time.time() - t0:.1f} sn, {len(errors)} hata")
    for l in errors:
        print("   " + l.strip())
    (OUT / f"{name}.log").write_text(p.stdout)
    if p.returncode != 0 or errors:
        failed.append(name)
print("SONUÇ:", "geçti" if not failed else "başarısız: " + ", ".join(failed))
sys.exit(1 if failed else 0)
