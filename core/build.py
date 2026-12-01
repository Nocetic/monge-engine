#!/usr/bin/env python3
"""Monge Core'u Orca motoruna bağlı tek bir dinamik kütüphane olarak derler.

Çıktı: <çıktı_dizini>/libMongeCore.dylib (yalnızca mc_* sembolleri dışa açık) ve
mc_smoke test programı. Orca'nın statik kütüphaneleri dylib'in içine bağlanır; arayüz katmanı
yalnızca bu dylib ve include/monge_core.h ile çalışır.
Kullanım: python3 core/build.py [çıktı_dizini]
"""
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "tools"))
import orcabuild  # noqa: E402

OUT = Path(sys.argv[1]) if len(sys.argv) > 1 else Path("/Volumes/MongeDev/build/monge-core")
SOURCES = ["monge_core.cpp", "print_dependencies.cpp", "nanosvg_impl.cpp", "layer_profile.cpp", "painting.cpp", "multimaterial.cpp",
           "colorspace_impl.cpp"]


def main() -> int:
    compile_args, link_args = orcabuild.flags()
    OUT.mkdir(parents=True, exist_ok=True)
    includes = ["-I", str(HERE / "include"), "-I", str(HERE / "src")]
    objects = []
    for source in SOURCES:
        obj = OUT / (Path(source).stem + ".o")
        orcabuild.run(f"compile {source}", ["/usr/bin/c++", *compile_args, *includes, "-fvisibility=hidden",
                                            "-c", str(HERE / "src" / source), "-o", str(obj)])
        objects.append(str(obj))
    exports = OUT / "exports.txt"
    exports.write_text("_mc_*\n")
    dylib = OUT / "libMongeCore.dylib"
    orcabuild.run("link libMongeCore.dylib", ["/usr/bin/c++", "-dynamiclib", *objects, "-o", str(dylib),
                                              "-install_name", "@rpath/libMongeCore.dylib",
                                              "-Wl,-exported_symbols_list," + str(exports), *link_args])
    # Ayrı süreç olarak çalışan motor (arayüz uygulamaları bunu başlatır; kütüphaneyi bağlamaz).
    engine = OUT / "monge-engine"
    engine_obj = OUT / "engine_main.o"
    orcabuild.run("compile engine_main.cpp", ["/usr/bin/c++", *compile_args, *includes, "-c", str(HERE / "src/engine_main.cpp"),
                                              "-o", str(engine_obj)])
    ext_obj = OUT / "engine_ext.o"
    orcabuild.run("compile engine_ext.cpp", ["/usr/bin/c++", *compile_args, *includes, "-c", str(HERE / "src/engine_ext.cpp"),
                                             "-o", str(ext_obj)])
    orcabuild.run("link monge-engine", ["/usr/bin/c++", str(engine_obj), str(ext_obj), "-o", str(engine), "-L", str(OUT), "-lMongeCore",
                                        "-Wl,-rpath,@executable_path", "-Wl,-rpath,@executable_path/../Frameworks", "-lpthread"])
    smoke = OUT / "mc_smoke"
    orcabuild.run("compile mc_smoke", ["/usr/bin/cc", "-std=c11", "-O1", "-Wall", "-I", str(HERE / "include"),
                                       str(HERE / "tests/mc_smoke.c"), "-o", str(smoke), "-L", str(OUT), "-lMongeCore",
                                       "-Wl,-rpath," + str(OUT), "-lpthread"])
    bench = OUT / "mc_bench"
    orcabuild.run("compile mc_bench", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                       str(HERE / "tests/mc_bench.c"), "-o", str(bench), "-L", str(OUT), "-lMongeCore",
                                       "-Wl,-rpath," + str(OUT)])
    scene_test = OUT / "mc_scene_test"
    orcabuild.run("compile mc_scene_test", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                            str(HERE / "tests/mc_scene_test.c"), "-o", str(scene_test), "-L", str(OUT),
                                            "-lMongeCore", "-Wl,-rpath," + str(OUT)])
    project_test = OUT / "mc_project_test"
    orcabuild.run("compile mc_project_test", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                              str(HERE / "tests/mc_project_test.c"), "-o", str(project_test), "-L", str(OUT),
                                              "-lMongeCore", "-Wl,-rpath," + str(OUT)])
    cut_test = OUT / "mc_cut_test"
    orcabuild.run("compile mc_cut_test", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                              str(HERE / "tests/mc_cut_test.c"), "-o", str(cut_test), "-L", str(OUT),
                                              "-lMongeCore", "-Wl,-rpath," + str(OUT)])
    layer_test = OUT / "mc_layer_test"
    orcabuild.run("compile mc_layer_test", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                            str(HERE / "tests/mc_layer_test.c"), "-o", str(layer_test), "-L", str(OUT),
                                            "-lMongeCore", "-Wl,-rpath," + str(OUT)])
    # Boyama, çoklu filament ve tabla tipi testleri.
    for name in ("mc_paint_test", "mc_multimaterial_test", "mc_bed_test", "mc_slotmap_test", "mc_compose_test"):
        if (HERE / "tests" / f"{name}.c").exists():
            orcabuild.run(f"compile {name}", ["/usr/bin/cc", "-std=c11", "-O2", "-Wall", "-I", str(HERE / "include"),
                                              str(HERE / "tests" / f"{name}.c"), "-o", str(OUT / name), "-L", str(OUT),
                                              "-lMongeCore", "-Wl,-rpath," + str(OUT)])
    print(dylib)
    return 0


if __name__ == "__main__":
    sys.exit(main())
