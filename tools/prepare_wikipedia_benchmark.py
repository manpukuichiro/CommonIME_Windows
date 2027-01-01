#!/usr/bin/env python3
"""Build an independent Japanese Wikipedia conversion benchmark.

`fetch` samples random articles through the MediaWiki API once and freezes
their prose (with page and revision ids) under third_party/wikipedia-benchmark.
`build` is offline and deterministic: it reads that snapshot, derives readings
with UniDic, and writes cases.jsonl. Re-running `fetch` is a new benchmark.

The snapshot's page ids are also written to excluded_page_ids.txt; any future
Wikipedia-derived training data must drop those pages to keep the test unseen.
"""

from __future__ import annotations

import argparse
from collections import Counter
from datetime import datetime, timezone
import gzip
import hashlib
import html
import json
from pathlib import Path
import re
import sys
import time
import unicodedata
import urllib.error
import urllib.parse
import urllib.request

from conversion_benchmark import (is_plain_phrase, katakana_to_hiragana, sha256_file,
                                  split_bucket, write_cases)

ROOT = Path(__file__).resolve().parents[1]
DEFAULT_DIRECTORY = ROOT / "third_party" / "wikipedia-benchmark"
API_URL = "https://ja.wikipedia.org/w/api.php"
USER_AGENT = "CommonIME-benchmark/1 (offline IME evaluation; one-time snapshot)"
SPLIT_SALT = "commonime-wikipedia-benchmark-split-v1:"
SAMPLE_SALT = "commonime-wikipedia-benchmark-sample-v1:"
LICENSE = "CC BY-SA 4.0"
LICENSE_URL = "https://creativecommons.org/licenses/by-sa/4.0/"
STOP_SECTIONS = {"脚注", "注釈", "出典", "参考文献", "関連項目", "外部リンク", "関連書籍",
                 "参考資料", "注", "外部リンク・参考文献"}
REMOVED = ""
NAMESPACED = r"\s*(?:ファイル|画像|File|Image|Category|カテゴリ|Media|メディア|[a-z]{2,3})\s*:"
PUNCTUATION = set("、。「」『』（）・！？")
OPENING = {"「": "」", "『": "』", "（": "）"}
JAPANESE = re.compile(r"[\u3041-\u3096\u30a1-\u30fa\u30fc\u4e00-\u9fff\u3005\u3006\u30f6]")


def api(parameters: dict) -> dict:
    query = urllib.parse.urlencode({"format": "json", "formatversion": "2", "maxlag": "5", **parameters})
    request = urllib.request.Request(f"{API_URL}?{query}", headers={"User-Agent": USER_AGENT})
    for attempt in range(8):
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                payload = json.load(response)
        except urllib.error.HTTPError as error:
            if error.code != 429:
                raise
            # Honor the server's rate limit instead of retrying immediately.
            wait = int(error.headers.get("Retry-After") or 0) or 30 * (attempt + 1)
            print(f"rate limited; waiting {wait}s", flush=True)
            time.sleep(wait)
            continue
        if payload.get("error", {}).get("code") != "maxlag":
            if "error" in payload:
                raise RuntimeError(payload["error"])
            return payload
        time.sleep(5 * (attempt + 1))
    raise RuntimeError("Wikipedia API stayed rate limited or lagged")


def wikitext_paragraphs(wikitext: str) -> list[str]:
    """Conservative wikitext-to-prose conversion, stopping at reference sections.

    Anything that cannot be rendered faithfully (templates, files, external
    links, tags) becomes REMOVED. Sentences still containing it fail
    eligible_text, so a benchmark reference is never a sentence with a hole.
    """
    text = html.unescape(re.sub(r"<!--.*?-->", "", wikitext, flags=re.S))
    text = re.sub(r"<ref[^>/]*/>|<ref[^>]*>.*?</ref>", "", text, flags=re.S | re.I)
    while True:
        replaced = re.sub(r"\{\{[^{}]*\}\}", REMOVED, text)
        if replaced == text:
            break
        text = replaced
    while True:
        replaced = re.sub(
            r"\[\[([^\[\]]*)\]\]",
            lambda match: REMOVED if re.match(NAMESPACED, match.group(1)) else match.group(1).split("|")[-1],
            text)
        if replaced == text:
            break
        text = replaced
    text = re.sub(r"\[(?:https?:)?//[^\]]*\]|<[^>]+>", REMOVED, text)
    text = text.replace("'''", "").replace("''", "")
    # MediaWiki joins single-newline lines into one paragraph; a blank line ends it.
    # Prose right after a skipped block (list, quote, table, block template) may
    # continue a sentence that began inside that block, so its first sentence is
    # marked unusable rather than guessed.
    paragraphs, current, table_depth, after_block = [], [], 0, False

    def flush():
        if current:
            paragraphs.append("".join(current))
            current.clear()

    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("{|"):
            table_depth += 1
        if table_depth:
            table_depth -= stripped.startswith("|}")
            flush()
            after_block = True
            continue
        heading = re.fullmatch(r"(=+)\s*(.*?)\s*\1", stripped)
        if heading:
            flush()
            if heading.group(2) in STOP_SECTIONS:
                break
            after_block = False
            continue
        if not stripped:
            flush()
            after_block = False
            continue
        if not stripped.replace(REMOVED, "").strip():
            # A block template (infobox, navbox) does not hold running prose.
            flush()
            continue
        if stripped[0] in "*#:;|!" or stripped.startswith(("----", "__")):
            flush()
            after_block = True
            continue
        if not current and after_block:
            stripped = REMOVED + stripped
        after_block = False
        current.append(stripped)
    flush()
    return paragraphs


def split_sentences(paragraph: str) -> list[str]:
    """Split at 。！？ outside brackets; drop text with unbalanced brackets."""
    sentences, current, stack = [], [], []
    for character in paragraph:
        current.append(character)
        if character in OPENING:
            stack.append(OPENING[character])
        elif character in OPENING.values():
            if not stack or stack.pop() != character:
                return sentences
        if character in "。！？" and not stack:
            sentences.append("".join(current).strip())
            current = []
    return sentences


def eligible_text(sentence: str) -> bool:
    """Only characters a kana IME produces from romaji, without digits or Latin."""
    return 8 <= len(sentence) <= 120 and all(
        JAPANESE.match(character) or character in PUNCTUATION for character in sentence)


def article_sentences(wikitext: str) -> list[list[str]]:
    """Sentences grouped by paragraph, as the benchmark builder sees them."""
    return [sentences for sentences in
            (split_sentences(unicodedata.normalize("NFC", text)) for text in wikitext_paragraphs(wikitext))
            if sentences]


def fetch(args) -> None:
    directory = args.directory
    snapshot = directory / "articles.jsonl.gz"
    if snapshot.exists() and not args.replace:
        raise SystemExit(f"{snapshot} exists; a new fetch is a new benchmark (use --replace knowingly)")
    # Few requests: random page ids in large batches, then wikitext for 50 pages at a time.
    candidates, seen = [], set()
    for _ in range(20):
        if len(candidates) >= args.articles * 2:
            break
        listing = api({"action": "query", "generator": "random", "grnnamespace": "0", "grnlimit": "max",
                       "prop": "info|pageprops", "ppprop": "disambiguation"})
        for page in listing["query"]["pages"]:
            if (page["pageid"] not in seen and page.get("length", 0) >= args.minimum_bytes
                    and "disambiguation" not in page.get("pageprops", {}) and "一覧" not in page["title"]):
                seen.add(page["pageid"])
                candidates.append(page["pageid"])
        time.sleep(args.delay)
    articles = []
    for start in range(0, len(candidates), 50):
        if len(articles) >= args.articles:
            break
        batch = api({"action": "query", "pageids": "|".join(map(str, candidates[start:start + 50])),
                     "prop": "revisions", "rvprop": "ids|timestamp|content", "rvslots": "main"})
        for item in sorted(batch["query"]["pages"], key=lambda page: candidates.index(page["pageid"])):
            if "revisions" not in item or len(articles) >= args.articles:
                continue
            revision = item["revisions"][0]
            wikitext = revision["slots"]["main"]["content"]
            if sum(map(len, article_sentences(wikitext))) < 3:
                continue
            # Raw wikitext is frozen so cleaning can improve offline without a refetch.
            articles.append({
                "pageid": item["pageid"], "revid": revision["revid"], "timestamp": revision["timestamp"],
                "title": item["title"],
                "url": f"https://ja.wikipedia.org/w/index.php?oldid={revision['revid']}",
                "wikitext": wikitext,
            })
        print(f"{len(articles)}/{args.articles}", flush=True)
        time.sleep(args.delay)
    if len(articles) < args.articles:
        raise SystemExit(f"only {len(articles)} eligible articles; retry with a lower --articles")
    articles.sort(key=lambda article: article["pageid"])
    directory.mkdir(parents=True, exist_ok=True)
    # mtime=0 keeps the gzip bytes, and so the pinned SHA-256, reproducible.
    with gzip.GzipFile(snapshot, "wb", mtime=0) as output:
        for article in articles:
            output.write((json.dumps(article, ensure_ascii=False) + "\n").encode("utf-8"))
    (directory / "excluded_page_ids.txt").write_text(
        "".join(f"{article['pageid']}\n" for article in articles), encoding="utf-8", newline="\n")
    write_json(directory / "snapshot.json", {
        "source": "Japanese Wikipedia, MediaWiki API random namespace-0 pages (revision wikitext)",
        "api": API_URL, "fetched_utc": datetime.now(timezone.utc).isoformat(),
        "articles": len(articles), "minimum_page_bytes": args.minimum_bytes,
        "excluded": "disambiguation pages, titles containing 一覧, sections from 脚注/出典/参考文献/関連項目/外部リンク on, "
                    "lists, tables, and sentences that contained templates, files, external links or HTML tags",
        "license": LICENSE, "license_url": LICENSE_URL,
        "attribution": "Text from the Japanese Wikipedia revisions listed in articles.jsonl.gz (title, revid, url). "
                       "Stored as revision wikitext; cases.jsonl removes markup, applies NFC and splits sentences. Evaluation use only.",
        "snapshot_sha256": sha256_file(snapshot),
    })


def write_json(path: Path, value) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, ensure_ascii=False, indent=2) + "\n", encoding="utf-8", newline="\n")


def read_snapshot(path: Path) -> list[dict]:
    with gzip.open(path, "rt", encoding="utf-8") as source:
        return [json.loads(line) for line in source if line.strip()]


def analyze(tagger, sentence: str):
    """Return [(surface, reading, is_proper_noun)] or None when any reading is unreliable."""
    tokens = []
    for node in tagger(sentence):
        surface = node.surface
        if not surface:
            continue
        if all(character in PUNCTUATION for character in surface):
            tokens.append((surface, surface, False))
            continue
        kana = getattr(node.feature, "kana", None)
        if getattr(node, "is_unk", False) or not kana or kana == "*":
            return None
        reading = katakana_to_hiragana(kana)
        if not is_plain_phrase(reading):
            return None
        tokens.append((surface, reading, getattr(node.feature, "pos2", "") == "固有名詞"))
    return tokens


def clauses(tokens):
    """Punctuation-free token runs with their start offset in the sentence surface."""
    runs, current, offset, start = [], [], 0, 0
    for surface, reading, proper in tokens:
        if surface in PUNCTUATION or all(character in PUNCTUATION for character in surface):
            if current:
                runs.append((start, current))
            current = []
            offset += len(surface)
            start = offset
            continue
        current.append((surface, reading, proper))
        offset += len(surface)
    if current:
        runs.append((start, current))
    return runs


def rank_key(salt: str, *parts) -> bytes:
    return hashlib.sha256((salt + "\0".join(map(str, parts))).encode("utf-8")).digest()


def build(args) -> None:
    try:
        import fugashi
    except ImportError as error:
        raise SystemExit("fugashi is required: set PYTHONPATH=build/python-packages") from error
    snapshot = args.directory / "articles.jsonl.gz"
    articles = read_snapshot(snapshot)
    tagger = fugashi.Tagger(f'-r nul -d "{args.unidic.resolve()}"')
    sentence_cases, clause_cases, rejected = [], [], Counter()
    for article in articles:
        split = split_bucket(str(article["pageid"]), SPLIT_SALT)
        sentence_rows, clause_rows = [], []
        for paragraph_index, paragraph in enumerate(article_sentences(article["wikitext"])):
            for sentence_index, sentence in enumerate(paragraph):
                # IME context: same line (paragraph) text already committed before the caret.
                preceding = "".join(paragraph[:sentence_index])
                if not eligible_text(sentence):
                    rejected["characters_or_length"] += 1
                    continue
                tokens = analyze(tagger, sentence)
                if tokens is None:
                    rejected["unknown_or_unreadable_token"] += 1
                    continue
                if "".join(token[0] for token in tokens) != sentence:
                    rejected["tokenization_mismatch"] += 1
                    continue
                reading = "".join(token[1] for token in tokens)
                base = {"benchmark": "wikipedia", "split": split,
                        "source": {"pageid": article["pageid"], "revid": article["revid"],
                                   "title": article["title"], "url": article["url"]}}
                proper = any(token[2] for token in tokens)
                if 8 <= len(reading) <= args.maximum_sentence_reading:
                    sentence_rows.append({
                        **base, "id": f"wikipedia:{article['pageid']}:{paragraph_index}:{sentence_index}",
                        "kind": "sentence", "reading": reading, "context": preceding[-128:],
                        "references": [sentence], "tags": ["proper_noun"] if proper else []})
                for start, run in clauses(tokens):
                    surface = "".join(token[0] for token in run)
                    clause_reading = "".join(token[1] for token in run)
                    if not 3 <= len(clause_reading) <= 24 or surface == clause_reading:
                        continue
                    run_proper = any(token[2] for token in run)
                    clause_rows.append({
                        **base, "id": f"wikipedia:{article['pageid']}:{paragraph_index}:{sentence_index}:{start}",
                        "kind": "clause", "reading": clause_reading,
                        "context": (preceding + sentence[:start])[-128:],
                        "references": [surface], "tags": ["proper_noun"] if run_proper else []})
        # Cap per article so a few long pages cannot dominate the benchmark.
        sentence_rows.sort(key=lambda case: rank_key(SAMPLE_SALT, case["id"]))
        clause_rows.sort(key=lambda case: rank_key(SAMPLE_SALT, case["id"]))
        sentence_cases.extend(sentence_rows[:args.sentences_per_article])
        clause_cases.extend(clause_rows[:args.clauses_per_article])
    selected = []
    for kind, cases, limit in (("sentence", sentence_cases, args.sentences),
                               ("clause", clause_cases, args.clauses)):
        cases.sort(key=lambda case: rank_key(SAMPLE_SALT, kind, case["id"]))
        selected.extend(sorted(cases[:limit], key=lambda case: case["id"]))
    output = args.directory / "cases.jsonl"
    write_cases(output, selected)
    summary = Counter((case["kind"], case["split"]) for case in selected)
    write_json(args.directory / "cases.json", {
        "generated_utc": datetime.now(timezone.utc).isoformat(),
        "snapshot_sha256": sha256_file(snapshot), "cases_sha256": sha256_file(output),
        "unidic": str(args.unidic), "split_salt": SPLIT_SALT, "sample_salt": SAMPLE_SALT,
        "counts": {f"{kind}/{split}": count for (kind, split), count in sorted(summary.items())},
        "available": {"sentence": len(sentence_cases), "clause": len(clause_cases)},
        "rejected_sentences": dict(rejected),
        "reference_policy": "Single reference: the article surface. Readings are UniDic kana forms "
                            "(e.g. particle は as は), not human-checked; proper nouns are tagged.",
    })
    print(json.dumps({"cases": len(selected), "counts": {f"{k}/{s}": c for (k, s), c in sorted(summary.items())},
                      "rejected": dict(rejected)}, ensure_ascii=False))


def main() -> int:
    sys.stdout.reconfigure(encoding="utf-8")
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    fetch_parser = commands.add_parser("fetch")
    fetch_parser.add_argument("--directory", type=Path, default=DEFAULT_DIRECTORY)
    fetch_parser.add_argument("--articles", type=int, default=600)
    fetch_parser.add_argument("--minimum-bytes", type=int, default=3000)
    fetch_parser.add_argument("--delay", type=float, default=1.5)
    fetch_parser.add_argument("--replace", action="store_true")
    build_parser = commands.add_parser("build")
    build_parser.add_argument("--directory", type=Path, default=DEFAULT_DIRECTORY)
    build_parser.add_argument("--unidic", type=Path,
                              default=Path.home() / "Downloads" / "unidic-cwj-202512_full")
    build_parser.add_argument("--sentences", type=int, default=1000)
    build_parser.add_argument("--clauses", type=int, default=2000)
    build_parser.add_argument("--sentences-per-article", type=int, default=3)
    build_parser.add_argument("--clauses-per-article", type=int, default=6)
    build_parser.add_argument("--maximum-sentence-reading", type=int, default=100)
    args = parser.parse_args()
    fetch(args) if args.command == "fetch" else build(args)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
