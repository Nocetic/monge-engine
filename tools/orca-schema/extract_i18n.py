#!/usr/bin/env python3
"""Orca'nın gettext çevirilerinden ayar şeması ve yerleşim için çeviri tablosu üretir.

Ayar etiketleri, açıklamaları, enum etiketleri ve sayfa/grup adları İngilizce kaynak metinle
eşlenir. Çevirisi olmayan veya bulanık (fuzzy) işaretli girdiler atlanır; uygulama İngilizceye düşer.
Kullanım: python3 extract_i18n.py <OrcaSlicer_xx.po> <şema.json> <yerleşim.json> <çıktı.json>
"""
import json
import sys
from pathlib import Path


def unquote(s: str) -> str:
    s = s.strip()[1:-1]
    out, i = [], 0
    while i < len(s):
        c = s[i]
        if c == "\\" and i + 1 < len(s):
            n = s[i + 1]
            out.append({"n": "\n", "t": "\t", '"': '"', "\\": "\\"}.get(n, "\\" + n))
            i += 2
        else:
            out.append(c)
            i += 1
    return "".join(out)


def parse_po(path: Path) -> dict[str, str]:
    catalog: dict[str, str] = {}
    entry: dict[str, str] = {}
    field = None
    fuzzy = False

    def flush():
        nonlocal entry, fuzzy
        msgid, msgstr = entry.get("msgid"), entry.get("msgstr")
        if msgid and msgstr and not fuzzy and "msgctxt" not in entry:
            catalog[msgid] = msgstr
        entry, fuzzy = {}, False

    for line in path.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            flush()
            field = None
        elif line.startswith("#,") and "fuzzy" in line:
            fuzzy = True
        elif line.startswith("#"):
            continue
        elif line.startswith(("msgctxt ", "msgid ", "msgstr ")):
            key, _, rest = line.partition(" ")
            if key == "msgctxt" or (key == "msgid" and "msgid" in entry):
                if key == "msgid":
                    flush()
            field = key
            entry[field] = unquote(rest)
        elif line.startswith("msgid_plural") or line.startswith("msgstr["):
            field = None
        elif line.startswith('"') and field:
            entry[field] += unquote(line)
    flush()
    return catalog


def main() -> int:
    po, schema_path, layout_path, out_path = map(Path, sys.argv[1:5])
    catalog = parse_po(po)
    schema = json.loads(schema_path.read_text())
    layout = json.loads(layout_path.read_text())
    options, stats = {}, {"labels": 0, "tooltips": 0, "enum_labels": 0, "options": 0}
    for key, d in schema["options"].items():
        t = {}
        for field, stat in (("label", "labels"), ("full_label", "labels"), ("tooltip", "tooltips"), ("category", None)):
            src = d.get(field)
            if src and src in catalog:
                t[field] = catalog[src]
                if stat:
                    stats[stat] += 1
        enum_t = {e["value"]: catalog[e["label"]] for e in d.get("enum", []) if e.get("label") in catalog}
        if enum_t:
            t["enum"] = enum_t
            stats["enum_labels"] += len(enum_t)
        if d.get("unit") and d["unit"] in catalog:
            t["unit"] = catalog[d["unit"]]
        if t:
            options[key] = t
            stats["options"] += 1
    titles = {}
    for pages in layout["tabs"].values():
        for page in pages:
            for name in [page["page"], *[g["group"] for g in page["groups"]]]:
                if name in catalog:
                    titles[name] = catalog[name]
    out = {"generator": "monge/tools/orca-schema/extract_i18n.py", "source": str(po),
           "language": po.parent.name, "stats": stats, "titles": titles, "options": options}
    Path(out_path).write_text(json.dumps(out, ensure_ascii=False, indent=2))
    total = len(schema["options"])
    print(f"{po.parent.name}: {stats['options']}/{total} ayarın çevirisi var; etiket {stats['labels']}, "
          f"açıklama {stats['tooltips']}, enum etiketi {stats['enum_labels']}, başlık {len(titles)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
