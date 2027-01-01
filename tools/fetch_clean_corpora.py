"""Fetch 100% license-clean Japanese non-Wikipedia corpora for balanced IME distillation:
1. SNOW T15 & T23 (CC BY 4.0, Nagaoka Univ. of Technology) - everyday Japanese sentences
2. Aozora Bunko Clean (CC BY 4.0 / Public Domain, globis-university/aozorabunko-clean)
   - strictly filtered to modern orthography (新字新仮名) so no archaic kana enters the IME.

Outputs clean UTF-8 JSONL files under build/clean-corpora/.
"""

from __future__ import annotations

import gzip
import json
import re
import time
import urllib.request
import xml.etree.ElementTree as ET
import zipfile
from pathlib import Path
from typing import List

from huggingface_hub import hf_hub_download, list_repo_files

OUT_DIR = Path("build/clean-corpora")
SENT_SPLIT_RE = re.compile(r"(?<=[。！？])\s*|\n+")
# Reject archaic kana (ゐゑヰヱ) or weird control chars
ARCHAIC_RE = re.compile(r"[ゐゑヰヱ　\t\r]")


def read_xlsx_column_strings(xlsx_path: Path, max_cols: int = 3) -> List[List[str]]:
    """Parse an .xlsx file using Python stdlib (zipfile + ElementTree), zero extra deps."""
    ns = {"m": "http://schemas.openxmlformats.org/spreadsheetml/2006/main"}
    rows: List[List[str]] = []
    with zipfile.ZipFile(xlsx_path, "r") as zf:
        shared: List[str] = []
        if "xl/sharedStrings.xml" in zf.namelist():
            root = ET.fromstring(zf.read("xl/sharedStrings.xml"))
            for si in root.findall("m:si", ns):
                parts = [t.text or "" for t in si.findall(".//m:t", ns)]
                shared.append("".join(parts))

        sheet_name = "xl/worksheets/sheet1.xml"
        root = ET.fromstring(zf.read(sheet_name))
        for row_el in root.findall(".//m:sheetData/m:row", ns):
            vals: List[str] = []
            for c_el in row_el.findall("m:c", ns):
                t_attr = c_el.attrib.get("t", "")
                v_el = c_el.find("m:v", ns)
                if t_attr == "s" and v_el is not None and v_el.text:
                    idx = int(v_el.text)
                    vals.append(shared[idx] if 0 <= idx < len(shared) else "")
                elif t_attr == "inlineStr":
                    parts = [t.text or "" for t in c_el.findall(".//m:t", ns)]
                    vals.append("".join(parts))
                elif v_el is not None and v_el.text:
                    vals.append(v_el.text)
                else:
                    vals.append("")
                if len(vals) >= max_cols:
                    break
            if vals:
                rows.append(vals)
    return rows


def fetch_snow() -> Path:
    out_path = OUT_DIR / "snow_t15_t23.jsonl"
    if out_path.exists() and out_path.stat().st_size > 100_000:
        print(f"SNOW already exists: {out_path}", flush=True)
        return out_path

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    urls = [
        ("T15", "https://filedn.com/lit4DCIlHwxfS1gj9zcYuDJ/SNOW/T15-2020.1.7.xlsx"),
        ("T23", "https://filedn.com/lit4DCIlHwxfS1gj9zcYuDJ/SNOW/T23-2020.1.7.xlsx"),
    ]
    seen = set()
    sentences: List[dict] = []
    for tag, url in urls:
        local_xlsx = OUT_DIR / f"SNOW_{tag}.xlsx"
        if not local_xlsx.exists():
            print(f"Downloading {tag} from {url}...", flush=True)
            req = urllib.request.Request(url, headers={"User-Agent": "Mozilla/5.0"})
            with urllib.request.urlopen(req, timeout=60) as resp:
                local_xlsx.write_bytes(resp.read())
        rows = read_xlsx_column_strings(local_xlsx, max_cols=4)
        added = 0
        for row in rows[1:]:
            # Columns typically: [ID, original Japanese, simplified Japanese, English]
            for col_idx in (1, 2):
                if col_idx >= len(row):
                    continue
                text = row[col_idx].strip()
                if not (6 <= len(text) <= 100) or ARCHAIC_RE.search(text):
                    continue
                if text not in seen:
                    seen.add(text)
                    sentences.append({"text": text, "domain": f"snow_{tag.lower()}"})
                    added += 1
        print(f"  {tag}: extracted {added:,} unique Japanese sentences", flush=True)

    with out_path.open("w", encoding="utf-8") as f:
        for rec in sentences:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    print(f"Saved {len(sentences):,} SNOW sentences -> {out_path}", flush=True)
    return out_path


def fetch_aozora(max_sentences: int = 80000) -> Path:
    out_path = OUT_DIR / "aozora_modern.jsonl"
    if out_path.exists() and out_path.stat().st_size > 100_000:
        print(f"Aozora already exists: {out_path}", flush=True)
        return out_path

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    repo_id = "globis-university/aozorabunko-clean"
    files = list_repo_files(repo_id, repo_type="dataset")
    target = next((f for f in files if f.endswith(".jsonl.gz") or f.endswith(".jsonl")), None)
    if target is None:
        raise RuntimeError(f"No jsonl file found in {repo_id}: {files}")
    print(f"Downloading {repo_id}/{target}...", flush=True)
    local_path = Path(hf_hub_download(repo_id=repo_id, filename=target, repo_type="dataset"))

    opener = gzip.open if str(local_path).endswith(".gz") else open
    sentences: List[dict] = []
    seen = set()
    books_used = 0

    with opener(local_path, "rt", encoding="utf-8", errors="ignore") as f:
        for line in f:
            if not line.strip():
                continue
            obj = json.loads(line)
            meta = obj.get("meta") or {}
            # Strictly modern orthography (新字新仮名) so we never train on archaic kana
            kana_type = str(meta.get("文字遣い種別", ""))
            if "新字新仮名" not in kana_type:
                continue
            text = obj.get("text") or ""
            if len(text) < 200:
                continue
            books_used += 1
            book_added = 0
            for raw_sent in SENT_SPLIT_RE.split(text):
                sent = raw_sent.strip().strip("「」『』（）")
                if not (10 <= len(sent) <= 90):
                    continue
                if ARCHAIC_RE.search(sent):
                    continue
                if sent in seen:
                    continue
                seen.add(sent)
                sentences.append({"text": sent, "domain": "aozora"})
                book_added += 1
                if book_added >= 40:  # cap per book for high author/style diversity
                    break
            if len(sentences) >= max_sentences:
                break

    with out_path.open("w", encoding="utf-8") as f:
        for rec in sentences:
            f.write(json.dumps(rec, ensure_ascii=False) + "\n")
    print(
        f"Saved {len(sentences):,} modern Aozora sentences (from {books_used:,} works) -> {out_path}",
        flush=True,
    )
    return out_path


def main() -> None:
    t0 = time.time()
    fetch_snow()
    fetch_aozora(max_sentences=80000)
    print(f"All clean corpora fetched in {time.time()-t0:.1f}s", flush=True)


if __name__ == "__main__":
    main()
