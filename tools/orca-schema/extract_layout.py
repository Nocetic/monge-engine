#!/usr/bin/env python3
"""Orca arayüzündeki ayar yerleşimini (sekme → sayfa → grup → ayar) Tab.cpp'den çıkarır.

Statik ve sezgisel bir okumadır: Tab.cpp'deki build fonksiyonlarında sayfa/grup başlıklarını ve
ayar anahtarı geçen satırları izler. Döngüyle eklenen bazı satırlar kaçabilir; kapsam raporu
şemadaki hangi ayarların yerleşimde bulunmadığını ayrıca listeler.
Kullanım: python3 extract_layout.py <Tab.cpp> <orca-settings-schema.json> <çıktı.json>
"""
import json
import re
import sys
from pathlib import Path

BUILD_FUNCS = {
    "TabPrint::build": "print",
    "TabFilament::build": "filament",
    "TabPrinter::build_fff": "printer",
    "TabPrinter::build_unregular_pages": "printer",
}
# Sayfa ekleyen yardımcı fonksiyonlar: sayfaları, çağrıldıkları yere yerleştirilir (Orca'daki sıra).
HELPER_FUNCS = {
    "TabFilament::add_filament_overrides_page": "filament",
    "TabPrinter::build_kinematics_page": "printer",
}
# Orca bu sayfaları ilk iki yazıcı sayfasından sonra ekler (n_before_extruders = 2).
INSERT_AT = {"TabPrinter::build_unregular_pages": 2}
FUNC_RE = re.compile(r"^\w[\w:<>\s\*&]*?\b(Tab\w+::\w+)\s*\(")
PAGE_RE = re.compile(r"add_options_page\(\s*(?:L\(\"([^\"]+)\"\)|(page_name))")
# Değişken adlı sayfalar: Orca'da ekstrüder sayısına göre "Extruder" / "Extruder N" olur.
VARIABLE_PAGES = {"page_name": "Extruder"}
GROUP_RE = re.compile(r"new_optgroup\(\s*L\(\"([^\"]+)\"\)")
OPTION_LINE_RE = re.compile(r"append_single_option_line|append_option_line|get_option\(|create_line_with_widget|^\s*\"|\{\s*\"")
STRING_RE = re.compile(r"\"([a-z0-9_]+)(?:#\d+)?\"")


def main() -> int:
    tab_cpp, schema_path, out_path = map(Path, sys.argv[1:4])
    schema = json.loads(schema_path.read_text())
    known = set(schema["options"])
    tabs: dict[str, list] = {"print": [], "filament": [], "printer": []}
    seen: dict[str, list] = {}
    helpers: dict[str, list] = {}
    inserted: dict[str, list] = {f: [] for f in INSERT_AT}
    func = tab = None
    page = group = None
    for lineno, raw in enumerate(tab_cpp.read_text().splitlines(), 1):
        line = raw.split("//", 1)[0] if not raw.lstrip().startswith("//") else ""
        if m := FUNC_RE.match(raw):
            func = m.group(1)
            tab = BUILD_FUNCS.get(func) or HELPER_FUNCS.get(func)
            pages_out = (helpers.setdefault(func, []) if func in HELPER_FUNCS
                         else inserted[func] if func in INSERT_AT else tabs.get(tab))
            page = group = None
            continue
        if tab is None or not line.strip():
            continue
        if func in BUILD_FUNCS:
            for helper, helper_pages in helpers.items():
                if re.search(rf"\b{helper.split('::')[1]}\(", line):
                    pages_out.extend(helper_pages)
        if m := PAGE_RE.search(line):
            page = {"page": m.group(1) or VARIABLE_PAGES[m.group(2)], "groups": []}
            pages_out.append(page)
            group = None
        if m := GROUP_RE.search(line):
            if page is None:
                page = {"page": "(sayfasız)", "groups": []}
                pages_out.append(page)
            group = {"group": m.group(1), "options": []}
            page["groups"].append(group)
        if group is None or not OPTION_LINE_RE.search(line):
            continue
        for key in STRING_RE.findall(line):
            if key in known and key not in group["options"]:
                group["options"].append(key)
                seen.setdefault(key, []).append({"tab": tab, "page": page["page"], "group": group["group"], "line": lineno})

    for func, pages in inserted.items():
        tab_pages = tabs[BUILD_FUNCS[func]]
        tab_pages[INSERT_AT[func]:INSERT_AT[func]] = pages

    scopes = schema["preset_scopes"]
    coverage = {}
    for scope in ("print", "filament", "printer"):
        keys = scopes[scope]
        missing = [k for k in keys if k not in seen]
        coverage[scope] = {"preset_options": len(keys), "in_layout": len(keys) - len(missing), "not_in_layout": missing}
    out = {
        "generator": "monge/tools/orca-schema/extract_layout.py",
        "source": str(tab_cpp),
        "note": "Statik çıkarım; Orca arayüzündeki yerleşimin yaklaşık haritası. Kapsam dışı kalanlar not_in_layout listesinde.",
        "tabs": tabs,
        "locations": seen,
        "coverage": coverage,
    }
    out_path.write_text(json.dumps(out, ensure_ascii=False, indent=2))
    for scope, c in coverage.items():
        print(f"{scope}: {c['in_layout']}/{c['preset_options']} yerleşimde; dışarıda {len(c['not_in_layout'])}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
