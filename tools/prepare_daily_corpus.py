#!/usr/bin/env python3
"""Extract a small, pinned, attributed government prose corpus, entirely offline.

The manifest fixes sources and document-group splits before model evaluation.
HTML scopes are deliberately site-specific; an unrecognized layout is an error.
"""

from __future__ import annotations

import argparse
import bz2
import collections
import hashlib
import json
import re
import unicodedata
from dataclasses import dataclass, field
from html.parser import HTMLParser
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
VERSION = 1
SPLIT_SALT = "commonime-daily-doc-v1:"
SAMPLE_SALT = "commonime-daily-sample-v1:"
PDL_URL = "https://www.digital.go.jp/resources/open_data/public_data_license_v1.0"
VOID = {"area", "base", "br", "col", "embed", "hr", "img", "input", "link", "meta", "param", "source", "track", "wbr"}
BLOCKED_TAGS = {"table", "figure", "figcaption", "caption", "iframe", "img", "nav", "header", "footer", "script", "style", "noscript", "blockquote", "aside", "form", "address", "svg", "video", "audio"}
BLOCK_MARKERS = re.compile(r"(?:caption|figure|photo|image|breadcrumb|topicpath|outline|reader|footer|header|navigation|pnavi|related|pagetop|copyright)", re.I)
BLOCKS = {"p", "li", "ul", "ol", "div", "section", "article", "main", "h1", "h2", "h3", "h4", "h5", "h6"}


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def normalize(text: str) -> str:
    return re.sub(r"\s+", "", unicodedata.normalize("NFKC", text)).strip()


def split_sentences(paragraphs: list[str]) -> list[str]:
    """Do not split quoted legal prose or list items at an inner full stop."""
    opening = {"(": ")", "[": "]", "{": "}", "「": "」", "『": "』", "【": "】", "〈": "〉", "《": "》"}
    closing = set(opening.values())
    result = []
    for paragraph in paragraphs:
        stack, current = [], []
        invalid = False
        for char in normalize(paragraph):
            current.append(char)
            if char in opening:
                stack.append(opening[char])
            elif char in closing:
                if not stack or stack[-1] != char:
                    invalid = True
                else:
                    stack.pop()
            if char in "。！？!?" and not stack:
                sentence = "".join(current)
                if not invalid and 12 <= len(sentence) <= 300 and re.search(r"[ぁ-んァ-ヶ一-龠]", sentence) and not re.search(r"https?://|www\.", sentence):
                    result.append(sentence)
                current = []
                invalid = False
        # A partial item or a heading with no terminal punctuation is discarded.
    return result


@dataclass
class Node:
    tag: str
    attrs: dict[str, str | None] = field(default_factory=dict)
    children: list = field(default_factory=list)
    order: int = 0


class TreeParser(HTMLParser):
    def __init__(self) -> None:
        super().__init__(convert_charrefs=True)
        self.root = Node("document")
        self.stack = [self.root]
        self.count = 0

    def handle_starttag(self, tag, attrs):
        # HTML permits omitted p/li end tags. Avoid nesting unrelated prose.
        if tag == "p" and self.stack[-1].tag == "p":
            self.stack.pop()
        if tag == "li" and self.stack[-1].tag == "li":
            self.stack.pop()
        self.count += 1
        node = Node(tag, dict(attrs), order=self.count)
        self.stack[-1].children.append(node)
        if tag not in VOID:
            self.stack.append(node)

    def handle_startendtag(self, tag, attrs):
        self.handle_starttag(tag, attrs)
        if tag not in VOID:
            self.handle_endtag(tag)

    def handle_endtag(self, tag):
        for i in range(len(self.stack) - 1, 0, -1):
            if self.stack[i].tag == tag:
                del self.stack[i:]
                break

    def handle_data(self, data):
        self.stack[-1].children.append(data)


def nodes(node: Node):
    yield node
    for child in node.children:
        if isinstance(child, Node):
            yield from nodes(child)


def text_content(node: Node) -> str:
    return "".join(child if isinstance(child, str) else text_content(child) for child in node.children)


def matches(node: Node, selector: str) -> bool:
    if selector.startswith("#"):
        return node.attrs.get("id") == selector[1:]
    if selector.startswith("."):
        return selector[1:] in (node.attrs.get("class") or "").split()
    raise ValueError(f"Unsupported container selector: {selector}")


def decode_html(data: bytes, source: dict) -> str:
    charset = source.get("encoding")
    if not charset:
        found = re.search(br"charset\s*=\s*['\"]?([\w-]+)", data[:8192], re.I)
        charset = found.group(1).decode("ascii").lower() if found else "utf-8-sig"
    if charset.lower().replace("-", "_") in {"shift_jis", "sjis", "windows_31j"}:
        charset = "cp932"
    return data.decode(charset, errors="strict")


def extract_sentences(html: str, source: dict) -> tuple[list[str], dict]:
    parser = TreeParser()
    parser.feed(html)
    all_nodes = list(nodes(parser.root))
    fmt = source.get("format")
    if fmt not in {"maff", "jma", "mhlw", "mhlw-legacy"}:
        raise ValueError(f"Unknown source format: {fmt}")
    modern_mhlw = fmt == "mhlw" and any(matches(n, ".l-contentMain") for n in all_nodes)
    expected = {"maff": "#main_content", "jma": ".jma-cms", "mhlw-legacy": "#naiyou"}.get(fmt)
    if fmt == "mhlw":
        expected = ".l-contentMain" if modern_mhlw else "#naiyou" if any(matches(n, "#naiyou") for n in all_nodes) else "#contentsInner"
    selector = source.get("container", expected)
    if selector != expected:
        raise ValueError(f"Unexpected {fmt} container {selector}; expected {expected}")
    scopes = [n for n in all_nodes if matches(n, selector)]
    if len(scopes) != 1:
        raise ValueError(f"Expected exactly one {selector} container, found {len(scopes)}")
    scope = scopes[0]
    start_order, end_order = -1, float("inf")
    if fmt == "mhlw" and expected != "#naiyou":
        headings = [n for n in nodes(scope) if n.tag == "h2"]
        answers = [n for n in headings if normalize(text_content(n)) == "回答"]
        if len(answers) != 1:
            raise ValueError("MHLW answer heading missing or ambiguous")
        start_order = answers[0].order
        end_order = next((n.order for n in headings if n.order > start_order), float("inf"))
    elif fmt in {"mhlw", "mhlw-legacy"}:
        answers = [n for n in nodes(scope) if n.tag == "p" and re.match(r"^A[.:]", normalize(text_content(n)))]
        if len(answers) != 1:
            raise ValueError("MHLW legacy answer marker missing or ambiguous")
        start_order = answers[0].order - 1

    rejected = collections.Counter()
    paragraphs = []

    def blocked(node: Node) -> bool:
        marker = " ".join((node.attrs.get("id") or "", node.attrs.get("class") or ""))
        return node.tag in BLOCKED_TAGS or bool(BLOCK_MARKERS.search(marker)) or "hidden" in node.attrs

    def own_chunks(node: Node):
        current = []
        chunks = []

        def walk_inline(item):
            if isinstance(item, str):
                current.append(item)
            elif item.tag == "br":
                # MAFF uses br between an unpunctuated inline heading and the
                # explanation. MHLW instead wraps a single prose sentence over
                # several lines (including a leading particle after a break).
                if fmt in {"mhlw", "mhlw-legacy"}:
                    current.append(" ")
                elif current:
                    chunks.append("".join(current))
                    current.clear()
            elif item.tag in BLOCKS or blocked(item):
                if current:
                    chunks.append("".join(current))
                    current.clear()
            elif item.tag not in {"sup", "sub"}:
                for child in item.children:
                    walk_inline(child)

        for child in node.children:
            walk_inline(child)
        if current:
            chunks.append("".join(current))
        return chunks

    def walk(node: Node):
        if node is not scope and blocked(node):
            rejected["excluded_subtree"] += 1
            return
        if node.tag in {"p", "li"} and start_order < node.order < end_order:
            def outside_links(item):
                if isinstance(item, str):
                    return item
                if item.tag == "a" or item.tag in BLOCKS or blocked(item):
                    return ""
                return "".join(outside_links(child) for child in item.children)

            anchor_only = any(n.tag == "a" for n in nodes(node)) and not normalize("".join(outside_links(c) for c in node.children))
            if any(n.tag in {"img", "iframe", "figure", "figcaption"} for n in nodes(node)):
                rejected["image_or_caption_paragraph"] += 1
            elif anchor_only:
                rejected["link_only_paragraph"] += 1
            elif modern_mhlw and node.tag == "p" and node.attrs.get("class") and "m-txtM" not in node.attrs["class"].split():
                rejected["non_answer_paragraph"] += 1
            else:
                for chunk in own_chunks(node):
                    value = normalize(chunk)
                    value = re.sub(r"^A[.:]", "", value)
                    if not value:
                        continue
                    if re.match(r"^(?:資料:|出典:|注:|備考:|写真|事例|コラム|[（(]?※|担当者:|お問合せ|お問い合わせ)", value):
                        rejected["note_or_credit"] += 1
                        continue
                    paragraphs.append(value)
        for child in node.children:
            if isinstance(child, Node):
                walk(child)

    walk(scope)
    result = split_sentences(paragraphs)
    # Link-only navigation and reader instructions are not corpus prose.
    excluded = re.compile(r"(?:ご覧ください|ご参照ください|を参照してください|を参照ください|をご利用ください|PDFファイル|AdobeReader|ダウンロード)")
    sentences = [s for s in result if not excluded.search(s)]
    rejected["link_or_reader_sentence"] = len(result) - len(sentences)
    if not sentences:
        raise ValueError(f"No prose extracted: {source.get('document_id', fmt)}")
    return sentences, {"container": selector, "paragraphs": len(paragraphs), "rejected": dict(rejected)}


def group_split(group: str) -> str:
    return "heldout" if int(sha256((SPLIT_SALT + group).encode())[:8], 16) % 5 == 0 else "train"


def load_exclusions(primary: Path, old_corpora: list[Path]) -> tuple[set[str], list[dict]]:
    excluded = set()
    sources = []
    for path in [primary, *old_corpora]:
        if not path.is_file():
            raise FileNotFoundError(f"Required overlap-check corpus missing: {path}")
        opener = bz2.open if path.suffix == ".bz2" else open
        count = 0
        with opener(path, "rt", encoding="utf-8-sig") as stream:
            for line in stream:
                if not line.strip():
                    continue
                if path.suffix == ".jsonl":
                    value = json.loads(line)["text"]
                elif "\t" in line:
                    fields = line.rstrip("\r\n").split("\t")
                    if len(fields) < 3:
                        raise ValueError(f"Invalid Tatoeba row: {path}")
                    value = fields[2]
                else:
                    value = line
                excluded.add(normalize(value))
                count += 1
        sources.append({"path": str(path.relative_to(ROOT)) if path.is_relative_to(ROOT) else str(path),
                        "sha256": sha256(path.read_bytes()), "rows": count})
    return excluded, sources


def trigrams(text: str) -> set[str]:
    return {text[i:i + 3] for i in range(len(text) - 2)}


def filter_rows(rows: list[dict], excluded: set[str], train_cap: int = 150, heldout_cap: int = 60):
    audit = []
    seen = {}
    unique = []
    for row in sorted(rows, key=lambda r: (r["split"] != "train", r["document_id"], r["sentence_id"])):
        text = normalize(row["text"])
        row = {**row, "text": text}
        reason = "existing_corpus_overlap" if text in excluded else "exact_duplicate" if text in seen else None
        if reason:
            audit.append({**row, "reason": reason, "matched_sentence_id": seen.get(text)})
        else:
            seen[text] = row["sentence_id"]
            unique.append(row)
    # Compare with all available new training prose, before sampling, so caps do
    # not allow a close paraphrase of a training document into the held-out set.
    train = [(r, trigrams(r["text"])) for r in unique if r["split"] == "train" and len(r["text"]) >= 20]
    clean = []
    for row in unique:
        match = None
        if row["split"] == "heldout" and len(row["text"]) >= 20:
            grams = trigrams(row["text"])
            for candidate, other in train:
                similarity = len(grams & other) / len(grams | other)
                if similarity >= .8:
                    match = {"matched_sentence_id": candidate["sentence_id"], "jaccard": similarity}
                    break
        if match:
            audit.append({**row, "reason": "near_training_duplicate", **match})
        else:
            clean.append(row)
    selected = []
    buckets = collections.defaultdict(list)
    for row in clean:
        buckets[(row["domain"], row["split"])].append(row)
    for (domain, split), bucket in sorted(buckets.items()):
        bucket.sort(key=lambda r: (sha256((SAMPLE_SALT + domain + ":" + r["text"]).encode()), r["sentence_id"]))
        cap = train_cap if split == "train" else heldout_cap
        selected.extend(bucket[:cap])
        audit.extend({**r, "reason": "domain_split_cap"} for r in bucket[cap:])
    selected.sort(key=lambda r: (r["document_id"], r["sentence_id"]))
    return selected, audit


def prepare(manifest_path: Path, raw_dir: Path, output: Path, primary: Path, old_corpora: list[Path], train_cap=150, heldout_cap=60):
    manifest = json.loads(manifest_path.read_text(encoding="utf-8-sig"))
    if manifest.get("version") != 1 or train_cap < 1 or heldout_cap < 1:
        raise ValueError("Expected manifest version 1 and positive caps")
    excluded, exclusion_sources = load_exclusions(primary, old_corpora)
    rows, documents = [], []
    groups, identifiers = {}, set()
    for source in manifest["documents"]:
        for required in ("document_id", "document_group", "domain", "url", "sha256", "format", "site_terms_url"):
            if not source.get(required):
                raise ValueError(f"Source lacks {required}")
        docid, group = source["document_id"], source["document_group"]
        if docid in identifiers:
            raise ValueError(f"Duplicate document ID: {docid}")
        identifiers.add(docid)
        split = source.get("split", group_split(group))
        if split not in {"train", "heldout"}:
            raise ValueError(f"Invalid split: {split}")
        if group in groups and groups[group] != (source["domain"], split):
            raise ValueError(f"Conflicting domain or split for group: {group}")
        groups[group] = (source["domain"], split)
        raw = raw_dir / source.get("cache_filename", docid + ".html")
        if not raw.resolve().is_relative_to(raw_dir.resolve()):
            raise ValueError("Raw cache path escapes directory")
        data = raw.read_bytes()
        if sha256(data).lower() != source["sha256"].lower():
            raise RuntimeError(f"SHA-256 mismatch: {docid}")
        sentences, extraction = extract_sentences(decode_html(data, source), source)
        documents.append({**source, "split": split, "bytes": len(data), "extracted_sentence_count": len(sentences), "extraction": extraction})
        for index, sentence in enumerate(sentences):
            rows.append({"text": sentence, "sentence_id": f"{docid}:{index}", "document_id": docid,
                         "document_group": group, "domain": source["domain"], "split": split,
                         "source_url": source["url"], "source_sha256": sha256(data),
                         "site_terms_url": source["site_terms_url"], "license": source.get("license", manifest.get("license", "PDL-1.0")),
                         "license_url": source.get("license_url", manifest.get("license_url", PDL_URL))})
    selected, audit = filter_rows(rows, excluded, train_cap, heldout_cap)
    output.mkdir(parents=True, exist_ok=True)
    for name, items in (("sentences", selected), ("train", [r for r in selected if r["split"] == "train"]),
                        ("heldout", [r for r in selected if r["split"] == "heldout"]), ("exclusions", audit)):
        (output / f"{name}.jsonl").write_text("".join(json.dumps(r, ensure_ascii=False) + "\n" for r in items), encoding="utf-8", newline="\n")
        if name != "exclusions":
            (output / f"{name}.txt").write_text("".join(r["text"] + "\n" for r in items), encoding="utf-8", newline="\n")
    stats = {"extractor_version": VERSION, "source_manifest_sha256": sha256(manifest_path.read_bytes()),
             "corpus_sha256": sha256((output / "sentences.jsonl").read_bytes()),
             "attribution": manifest.get("attribution", ""), "modifications": manifest.get("modifications", ""),
             "license": manifest.get("license", "PDL-1.0"), "license_url": manifest.get("license_url", PDL_URL),
             "fallback_split_salt": SPLIT_SALT, "sample_salt": SAMPLE_SALT,
             "split_policy": manifest.get("split_policy", manifest.get("selection_policy", "Explicit source split if present; otherwise hash of document_group, 20% heldout")),
             "caps": {"train_per_domain": train_cap, "heldout_per_domain": heldout_cap},
             "near_duplicate_policy": {"minimum_characters": 20, "character_ngram": 3, "jaccard_threshold": .8, "exclude": "heldout"},
             "raw_sentence_count": len(rows), "selected_sentence_count": len(selected),
             "sentence_counts": dict(collections.Counter(r["split"] for r in selected)),
             "domain_counts": {d: dict(collections.Counter(r["split"] for r in selected if r["domain"] == d)) for d in sorted({r["domain"] for r in rows})},
             "exclusion_counts": dict(collections.Counter(r["reason"] for r in audit)),
             "document_counts": dict(collections.Counter(d["split"] for d in documents)),
             "exclusion_sources": exclusion_sources, "documents": documents}
    (output / "provenance.json").write_text(json.dumps(stats, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")
    return stats


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--manifest", type=Path, default=ROOT / "tools/daily_corpus_sources.json")
    parser.add_argument("--raw-dir", type=Path, default=ROOT / "build/daily-corpus-evaluation/corpus/raw")
    parser.add_argument("--output-dir", type=Path, default=ROOT / "third_party/daily-corpus")
    parser.add_argument("--primary-corpus", type=Path, default=ROOT / "build/jpn_sentences_detailed.tsv.bz2")
    parser.add_argument("--exclude-corpus", type=Path, action="append", default=None)
    parser.add_argument("--train-cap", type=int, default=150)
    parser.add_argument("--heldout-cap", type=int, default=60)
    args = parser.parse_args()
    old = args.exclude_corpus if args.exclude_corpus is not None else [ROOT / "third_party/supplemental-corpus/sentences.jsonl"]
    stats = prepare(args.manifest, args.raw_dir, args.output_dir, args.primary_corpus, old, args.train_cap, args.heldout_cap)
    print(json.dumps({key: stats[key] for key in ("domain_counts", "exclusion_counts", "corpus_sha256")}, ensure_ascii=False, indent=2))


if __name__ == "__main__":
    main()
