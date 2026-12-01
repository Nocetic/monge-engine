#!/usr/bin/env python3
"""Paketlenmiş OpenSCAD'in Monge'nin ihtiyaç duyduğu davranışları: STL, -D, echo dışa aktarma ve parça
işaretleri, paketteki yazı tipleriyle Türkçe metin, sandbox altında dosya okuma engeli.

Kullanım: python3 scripts/openscad/smoke.py <OpenSCAD.bundle>/Contents/MacOS/openscad
Her denetim `OPENSCAD ok|HATA ...` satırı basar; hepsi geçerse çıkış 0.
"""
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path



def main() -> int:
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    tool = Path(sys.argv[1])
    contents = tool.resolve().parent.parent
    bundle, resources = contents.parent, contents / "Resources"
    results: list[bool] = []

    def check(ok: bool, text: str) -> None:
        results.append(ok)
        print(f"OPENSCAD {'ok  ' if ok else 'HATA'} {text}")

    if not tool.is_file():
        check(False, f"ikili yok: {tool}")
        return 1

    env = dict(os.environ, FONTCONFIG_FILE=str(resources / "fonts.conf"), OPENSCADPATH=str(resources / "libraries"))

    with tempfile.TemporaryDirectory(prefix="monge-scad-") as tmp:
        work = Path(tmp).resolve()  # sandbox gerçek yolu eşler (/var → /private/var)
        out = work / "out"
        out.mkdir()
        cache = work / "cache"
        cache.mkdir()
        env["XDG_CACHE_HOME"] = str(cache)

        def run(code: str, output: str, *defines: str, sandbox: bool = False) -> subprocess.CompletedProcess:
            (work / "design.scad").write_text(code, encoding="utf-8")
            cmd = [str(tool), "--backend", "manifold"]
            for d in defines:
                cmd += ["-D", d]
            cmd += ["-o", str(out / output), str(work / "design.scad")]
            if sandbox:
                cmd = ["sandbox-exec", "-D", f"TOOL={bundle}", "-D", f"WORK={work}", "-D", f"OUT={out}",
                       "-D", f"CACHE={cache}", "-f", str(resources / "openscad.sb")] + cmd
            return subprocess.run(cmd, capture_output=True, text=True, env=env, timeout=120, cwd=work)

        def stl_triangles(name: str) -> int:
            path = out / name
            return path.read_text(errors="ignore").count("endfacet") if path.exists() else 0

        run("cube(10);", "cube.stl")
        check(stl_triangles("cube.stl") == 12, "cube(10) → 12 üçgen STL")

        run("size = 1; cube(size);", "big.stl", "size=20")
        big = (out / "big.stl").read_text(errors="ignore") if (out / "big.stl").exists() else ""
        check("2.000000e+01" in big or " 20 " in big, "-D size=20 değişkeni uygular")

        code = ('use <monge.scad>\n'
                'monge_part("taban", "#1A1A1A") cube([30, 10, 2]);\n'
                'monge_part("yazi", "#FFFFFF") translate([2, 2, 2]) cube([5, 5, 1]);\n')
        run(code, "parts.echo", "$monge_list=true")
        echo = (out / "parts.echo").read_text(errors="ignore") if (out / "parts.echo").exists() else ""
        check("MONGE_PART|taban|#1A1A1A" in echo and "MONGE_PART|yazi|#FFFFFF" in echo,
              "echo dışa aktarma parça işaretlerini içerir")
        run(code, "yazi.stl", '$monge_part="yazi"')
        check(stl_triangles("yazi.stl") == 12, "$monge_part yalnızca seçilen parçayı üretir")

        text = run('linear_extrude(2) text("Işık Ağaç Şövalye", size=8, font="Liberation Sans");', "text.stl")
        missing = [l for l in text.stderr.splitlines() if "WARNING" in l and ("font" in l.lower() or "glyph" in l.lower())]
        check(stl_triangles("text.stl") > 100 and not missing, "Türkçe metin paketteki yazı tipiyle uyarısız")

        # Üretim klasörü dışındaki geçerli bir STL: sandbox'sız okunur, sandbox altında okunamaz.
        with tempfile.TemporaryDirectory(prefix="monge-scad-outside-") as outside_dir:
            outside = Path(outside_dir).resolve() / "secret.stl"
            shutil.copy2(out / "cube.stl", outside)
            run(f'import("{outside}");', "open.stl")
            check(stl_triangles("open.stl") == 12, "sandbox'sız dış dosya okunur (denetim düzeneği)")
            run(f'import("{outside}");', "blocked.stl", sandbox=True)
            check(stl_triangles("blocked.stl") == 0, "sandbox altında üretim klasörü dışındaki dosya okunamaz")
        allowed = run("cube(5);", "allowed.stl", sandbox=True)
        check(stl_triangles("allowed.stl") == 12, f"sandbox altında normal üretim çalışır {allowed.stderr[-200:]!r}"
              if stl_triangles("allowed.stl") != 12 else "sandbox altında normal üretim çalışır")

    return 0 if all(results) else 1


if __name__ == "__main__":
    sys.exit(main())
