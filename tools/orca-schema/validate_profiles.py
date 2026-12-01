#!/usr/bin/env python3
"""Kalıtımı çözülmüş Orca profillerini ayar şemasına karşı denetler.

Her profil için: bilinmeyen anahtarlar, yanlış kapsamdaki anahtarlar, geçersiz enum değerleri,
sayıya çevrilemeyen değerler ve şemadaki min/max dışındaki değerler raporlanır.
Bu denetim Orca'nın kendi yükleme kurallarının tamamı değildir; şemanın profil verisiyle
tutarlılığını gösterir.
Profil olarak ham Orca JSON'u veya `monge-orca-schema-dump --load` çıktısı verilebilir.
Kullanım: python3 validate_profiles.py <şema.json> <çıktı.json> scope=profil.json [scope=profil.json ...]
"""
import json
import sys
from pathlib import Path

PROFILE_SCOPE = {"machine": "printer", "process": "print", "filament": "filament"}
NUMERIC = {"float", "floats", "int", "ints", "percent", "percents", "float_or_percent", "floats_or_percents"}


def as_list(value, d: dict):
    if isinstance(value, list):
        return value
    # Motorun serialize() çıktısında vektörler virgülle birleşir (metin vektörleri hariç).
    if d.get("vector") and d["type"] != "strings" and isinstance(value, str):
        return value.split(",")
    return [value]


def check_value(key: str, d: dict, raw) -> list[str]:
    problems = []
    t = d["type"]
    for item in as_list(raw, d):
        s = str(item).strip()
        if d.get("nullable") and s == "nil":
            continue
        if t in ("enum", "enums"):
            allowed = {e["value"] for e in d.get("enum", [])}
            if allowed and s not in allowed:
                problems.append(f"enum değeri geçersiz: {s!r}")
        elif t in NUMERIC:
            is_percent = s.endswith("%")
            try:
                number = float(s.rstrip("%"))
            except ValueError:
                problems.append(f"sayı değil: {s!r}")
                continue
            if is_percent and t not in ("percent", "percents", "float_or_percent", "floats_or_percents"):
                problems.append(f"yüzde kabul etmeyen alanda yüzde: {s!r}")
            # float_or_percent alanlarda min/max mutlak değere uygulanır; yüzde değerleri atlanır.
            if is_percent and t.startswith("float"):
                continue
            if "min" in d and number < d["min"]:
                problems.append(f"min {d['min']} altında: {s}")
            if "max" in d and number > d["max"]:
                problems.append(f"max {d['max']} üstünde: {s}")
        elif t in ("bool", "bools"):
            if s not in ("0", "1", "true", "false"):
                problems.append(f"bool değil: {s!r}")
    return problems


def main() -> int:
    schema_path, out_path, *pairs = sys.argv[1:]
    schema = json.loads(Path(schema_path).read_text())
    options = schema["options"]
    scope_keys = {k: set(v) for k, v in schema["preset_scopes"].items()}
    report = {"schema_engine": schema["engine"], "profiles": {}}
    total_problems = 0
    for pair in pairs:
        kind, path = pair.split("=", 1)
        profile = json.loads(Path(path).read_text())
        # --load çıktısı: motorun eski anahtar/değer dönüşümleri uygulanmış değerler.
        engine_loaded = "values" in profile and "load_result" in profile
        if engine_loaded:
            profile = {**profile["values"], "name": profile["metadata"].get("name")}
        scope = PROFILE_SCOPE[kind]
        allowed = scope_keys[scope] | (scope_keys["machine_limits"] if scope == "printer" else set())
        unknown, wrong_scope, invalid = [], [], {}
        for key, value in profile.items():
            if key == "name":
                continue
            if key not in options:
                unknown.append(key)
                continue
            if key not in allowed:
                wrong_scope.append(key)
            if problems := check_value(key, options[key], value):
                invalid[key] = {"value": value, "problems": problems}
        set_keys = [k for k in profile if k in allowed]
        report["profiles"][kind] = {
            "file": path,
            "engine_normalized": engine_loaded,
            "name": profile.get("name"),
            "scope": scope,
            "keys_in_profile": len(profile),
            "scope_options": len(allowed),
            "explicitly_set": len(set_keys),
            "left_to_engine_default": sorted(allowed - set(set_keys)),
            "unknown_keys": unknown,
            "wrong_scope_keys": wrong_scope,
            "invalid_values": invalid,
        }
        total_problems += len(invalid)
        print(f"{kind}: {profile.get('name')} — {len(set_keys)}/{len(allowed)} ayar açık; "
              f"bilinmeyen {len(unknown)}, yanlış kapsam {len(wrong_scope)}, geçersiz değer {len(invalid)}")
        for key, info in invalid.items():
            print(f"  ! {key} = {info['value']}: {'; '.join(info['problems'])}")
        if unknown:
            print(f"  bilinmeyen anahtarlar: {unknown}")
    Path(out_path).write_text(json.dumps(report, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    sys.exit(main())
