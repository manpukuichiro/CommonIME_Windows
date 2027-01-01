#!/usr/bin/env python3
"""Prepare a small, attributed government prose corpus without third-party figures.

Network access is opt-in. The source manifest pins every HTML document by SHA-256;
ordinary reruns fail on changed bytes rather than silently changing the corpus.
Only direct <p> children of the white paper's main container are extracted. This
excludes inset company case studies, quoted panels, tables, and image captions.
"""

from __future__ import annotations

import argparse
import collections
import hashlib
import io
import json
import re
import unicodedata
import urllib.request
from datetime import datetime, timezone
from html.parser import HTMLParser
from pathlib import Path
from zipfile import ZipFile


ROOT = Path(__file__).resolve().parents[1]
DEFAULT_MANIFEST = Path(__file__).with_name("supplemental_corpus_sources.json")
EXTRACTOR_VERSION = 1
LICENSE = "PDL-1.0"


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


class ProseParser(HTMLParser):
    """Accept only top-level main-content prose, not arbitrary page text."""

    VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"}

    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.stack: list[tuple[str, dict[str, str | None]]] = []
        self.paragraphs: list[str] = []
        self.current: list[str] | None = None
        self.paragraph_depth = 0
        self.skip_depth = 0

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        attributes = dict(attrs)
        parent = self.stack[-1] if self.stack else ("", {})
        if tag == "p" and parent[0] == "div" and "p-main-container" in (parent[1].get("class") or "").split():
            # All source footnotes use inline font-size / margin styles. Keep the
            # exclusion broad so future footnote style changes fail closed.
            if not attributes.get("style") and not attributes.get("class"):
                self.current = []
                self.paragraph_depth = len(self.stack) + 1
        if self.current is not None and tag in {"sup", "script", "style"}:
            self.skip_depth = len(self.stack) + 1
        if tag == "br" and self.current is not None:
            self.current.append(" ")
        if tag not in self.VOID:
            self.stack.append((tag, attributes))

    def handle_endtag(self, tag: str) -> None:
        if not self.stack:
            return
        if tag == "p" and self.current is not None and len(self.stack) == self.paragraph_depth:
            self.paragraphs.append("".join(self.current))
            self.current = None
        if self.skip_depth == len(self.stack):
            self.skip_depth = 0
        # Tolerate omitted closing tags outside the extraction scope.
        for index in range(len(self.stack) - 1, -1, -1):
            if self.stack[index][0] == tag:
                del self.stack[index:]
                break

    def handle_data(self, data: str) -> None:
        if self.current is not None and not self.skip_depth:
            self.current.append(data)


def split_prose(paragraphs: list[str]) -> list[str]:
    sentences = []
    for paragraph in paragraphs:
        text = unicodedata.normalize("NFKC", paragraph)
        text = re.sub(r"\s+", "", text).strip()
        if text.startswith(("資料:", "出典:", "注:", "備考:", "写真", "事例", "コラム")):
            continue
        # Preserve Japanese terminal punctuation. Do not synthesize sentence
        # endings or extract short phrase fragments as gold references.
        for sentence in re.findall(r"[^。！？!?]+[。！？!?]", text):
            if 12 <= len(sentence) <= 300 and re.search(r"[ぁ-んァ-ヶ一-龠]", sentence):
                if not re.search(r"https?://|www\.", sentence):
                    sentences.append(sentence)
    return sentences


def sentences_from_html(html: str) -> list[str]:
    parser = ProseParser()
    parser.feed(html)
    return split_prose(parser.paragraphs)


def sentences_from_markdown(markdown: str) -> list[str]:
    # Exclude frontmatter, code, tables, image descriptions and quoted blocks.
    # Those are either not prose or may include third-party quotations/assets.
    markdown = re.sub(r"\A---\n.*?\n---\n", "", markdown, flags=re.S)
    paragraphs = []
    current = []
    fence = False
    for line in markdown.splitlines():
        stripped = line.strip()
        if stripped.startswith(("```", "~~~")):
            fence = not fence
            continue
        if fence:
            continue
        if not stripped or stripped.startswith(("#", "|", ">", "![", "<!--")):
            if current:
                paragraphs.append("".join(current))
                current = []
            continue
        stripped = re.sub(r"^(?:[-*+] |\d+\. )", "", stripped)
        stripped = re.sub(r"!?\[([^\]]+)\]\([^)]*\)", r"\1", stripped)
        stripped = re.sub(r"<[^>]+>", "", stripped)
        stripped = stripped.replace("**", "").replace("`", "").replace("\\[", "[").replace("\\]", "]")
        current.append(stripped)
    if current:
        paragraphs.append("".join(current))
    return split_prose(paragraphs)


def document_split(document_id: str) -> str:
    # Entire HTML sections, not individual sentences, are held out. The salt is
    # part of the data definition and must not be tuned against model accuracy.
    digest = sha256(("commonime-supplemental-v1:" + document_id).encode("utf-8"))
    return "heldout" if int(digest[:8], 16) % 5 == 0 else "train"


def acquire(source: dict, raw_dir: Path, download: bool, update_lock: bool) -> tuple[bytes, str]:
    destination = raw_dir / source.get("cache_filename", source["document_id"] + ".html")
    if destination.exists():
        data = destination.read_bytes()
    else:
        if not download:
            raise RuntimeError(f"Missing {destination}; use --download to fetch the public source")
        request = urllib.request.Request(source["url"], headers={"User-Agent": "CommonIME-corpus-research/1.0"})
        with urllib.request.urlopen(request, timeout=30) as response:
            if response.status != 200:
                raise RuntimeError(f"Unexpected HTTP status {response.status}: {source['url']}")
            if response.url != source["url"]:
                raise RuntimeError(f"Unexpected redirect: {source['url']} -> {response.url}")
            data = response.read(2_000_001)
        if len(data) > 2_000_000:
            raise RuntimeError(f"Source exceeds 2 MB limit: {source['url']}")
        destination.write_bytes(data)
    digest = sha256(data)
    expected = source.get("sha256")
    if expected != digest and not update_lock:
        raise RuntimeError(f"Source SHA-256 mismatch for {source['document_id']}: expected {expected}, found {digest}")
    return data, digest


def prepare(manifest_path: Path, output: Path, download: bool = False, update_lock: bool = False) -> dict:
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    raw_dir = output / "raw"
    raw_dir.mkdir(parents=True, exist_ok=True)
    rows = []
    documents = []
    archives = {}
    for archive in manifest.get("archives", []):
        data, digest = acquire(archive, raw_dir, download, update_lock)
        archive["sha256"] = digest
        archives[archive["document_id"]] = ZipFile(io.BytesIO(data))
    for source in manifest["documents"]:
        if "archive_id" in source:
            data = archives[source["archive_id"]].read(source["archive_member"])
            digest = sha256(data)
            if source.get("sha256") != digest and not update_lock:
                raise RuntimeError(f"Archive member SHA-256 mismatch: {source['document_id']}")
        else:
            data, digest = acquire(source, raw_dir, download, update_lock)
        source["sha256"] = digest
        split = document_split(source["document_id"])
        extractor = sentences_from_markdown if source.get("format") == "markdown" else sentences_from_html
        sentences = extractor(data.decode("utf-8-sig"))
        if not sentences:
            if source.get("allow_empty"):
                continue
            raise RuntimeError(f"No prose extracted; inspect markup: {source['url']}")
        documents.append({**source, "split": split, "extracted_sentence_count": len(sentences), "bytes": len(data)})
        for index, sentence in enumerate(sentences):
            rows.append({"text": sentence, "sentence_id": f"{source['document_id']}:{index}",
                         "document_id": source["document_id"], "document_group": source["document_group"],
                         "source_url": source["url"], "license": manifest["license"],
                         "license_url": manifest["license_url"], "source_sha256": digest, "split": split})
    # Prefer training ownership if a sentence occurs in both parts, and remove
    # exact normalized duplicates globally before writing either partition.
    seen: set[str] = set()
    unique = []
    for row in sorted(rows, key=lambda row: (row["split"] != "train", row["document_id"], row["sentence_id"])):
        if row["text"] not in seen:
            seen.add(row["text"])
            unique.append(row)
    unique.sort(key=lambda row: (row["document_id"], row["sentence_id"]))
    for name, selected in (("supplemental", unique), ("train", [row for row in unique if row["split"] == "train"]),
                           ("heldout", [row for row in unique if row["split"] == "heldout"])):
        payload = "".join(json.dumps(row, ensure_ascii=False) + "\n" for row in selected)
        (output / f"{name}.jsonl").write_text(payload, encoding="utf-8", newline="\n")
        (output / f"{name}.txt").write_text("".join(row["text"] + "\n" for row in selected), encoding="utf-8", newline="\n")
    if update_lock:
        manifest_path.write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    stats = {"extractor_version": EXTRACTOR_VERSION, "generated_at": datetime.now(timezone.utc).isoformat(),
             "source_manifest_sha256": sha256(manifest_path.read_bytes()), "license": manifest["license"],
             "attribution": manifest["attribution"], "modifications": manifest["modifications"],
             "raw_sentence_count": len(rows), "duplicate_sentences_removed": len(rows) - len(unique),
             "sentence_counts": dict(collections.Counter(row["split"] for row in unique)),
             "document_counts": dict(collections.Counter(doc["split"] for doc in documents)),
             "corpus_sha256": sha256((output / "supplemental.jsonl").read_bytes()), "documents": documents}
    (output / "provenance.json").write_text(json.dumps(stats, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    return stats


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=DEFAULT_MANIFEST)
    parser.add_argument("--output-dir", type=Path, default=ROOT / "build/phrase-evaluation/corpus")
    parser.add_argument("--download", action="store_true", help="Fetch missing files from the fixed official URL list")
    parser.add_argument("--update-lock", action="store_true", help="Explicitly replace manifest source hashes after inspecting changes")
    args = parser.parse_args()
    stats = prepare(args.manifest, args.output_dir, args.download, args.update_lock)
    print(json.dumps({key: stats[key] for key in ("sentence_counts", "document_counts", "duplicate_sentences_removed", "corpus_sha256")}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
