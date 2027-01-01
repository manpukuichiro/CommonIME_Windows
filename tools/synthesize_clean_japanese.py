"""Synthesize diverse, natural Japanese everyday/business/dialogue/homophone sentences
using llm-jp/llm-jp-3-3.7b (Apache 2.0) locally on RTX 3060.

Output: build/clean-corpora/synthetic_llmjp37b.jsonl (100% Apache 2.0 license-clean).
"""

from __future__ import annotations

import argparse
import json
import random
import re
import time
from pathlib import Path
from typing import List

import torch
from transformers import AutoModelForCausalLM, AutoTokenizer

SENT_SPLIT_RE = re.compile(r"(?<=[。！？])\s*|\n+")
CLEAN_JA_RE = re.compile(r"^[\u3041-\u3096\u30A1-\u30F6\u30FC\u3400-\u4DBF\u4E00-\u9FFF々〆ヶ、。！？「」・ー0-9０-９A-Za-z（）]+$")

PROMPT_TEMPLATES = [
    # Business email / report / meeting
    ("synth_business", "ビジネスメールの例文:\n1. いつもお世話になっております。先ほどお送りいただいた見積書の内容を確認いたしました。\n2. 来週の定例会議の議題について、事前に共有させていただきます。\n3. "),
    ("synth_business", "社内連絡・業務報告の例文:\n1. 新システムの移行作業は予定通り完了し、現在安定して稼働しております。\n2. 納期調整の件につきまして、関係部署と協議した結果を報告いたします。\n3. "),
    ("synth_business", "企画書・仕様書の例文:\n1. 本プロジェクトでは、顧客満足度の向上と業務効率化の両立を目指します。\n2. 現行の運用体制を見直し、障害発生時の迅速な対応フローを整備する。\n3. "),
    ("synth_business", "問い合わせ・回答の例文:\n1. ご質問いただいた契約更新の手続きについて、以下の通りご案内いたします。\n2. 資料の修正箇所を反映した最新版を添付しておりますので、ご確認をお願いいたします。\n3. "),
    # Everyday conversation / casual / diary
    ("synth_daily", "日常会話の自然な例文:\n1. 今日は朝から雨が降っていて少し肌寒いので、温かい飲み物が欲しくなる。\n2. 週末は久しぶりに友達と駅前のカフェでランチを食べてゆっくり話した。\n3. "),
    ("synth_daily", "生活・買い物・料理の例文:\n1. スーパーで新鮮な野菜が安くなっていたので、今夜は具だくさんの鍋を作ることにした。\n2. 洗濯物を取り込んでから、駅前の薬局に寄って日用品を買って帰ろう。\n3. "),
    ("synth_daily", "旅行・趣味・休日の例文:\n1. 来月の連休に温泉旅行を計画していて、今から旅館の予約サイトを見ている。\n2. 最近読み始めた小説がとても面白くて、通勤電車の時間が楽しみになった。\n3. "),
    ("synth_daily", "健康・天気・季節の例文:\n1. 季節の変わり目は体調を崩しやすいので、睡眠時間をしっかり確保したい。\n2. 予報では明日から一気に気温が下がるらしいので、厚手のコートを出しておいた。\n3. "),
    # Homophone-rich natural sentences
    ("synth_homophone", "同音異義語を正しく使い分ける自然な日本語の例文:\n1. 音楽を聴きながら散歩するのが好きで、今朝も公園を一周してきた。\n2. 記事の校正作業を終えてから、新しい構成案をチームに共有した。\n3. 強い意志を持って挑戦を続ければ、きっと道は開けると信じている。\n4. "),
    ("synth_homophone", "漢字の使い分けが重要な日本語の例文:\n1. 製品の品質を保証するため、出荷前にすべての機能を厳しく検査している。\n2. 会場の開放時間に合わせて、スタッフ全員が受け入れ態勢を整えた。\n3. 担当部署の異動に伴い、来月から新しいプロジェクトの制作に携わることになった。\n4. "),
    ("synth_homophone", "ビジネスや日常で変換ミスしやすい語を含む例文:\n1. 顧客の意向を丁寧に聞き取り、新しい料金体系の改定案をまとめた。\n2. 問題の核心を追求するうちに、想定していなかった原因が明らかになった。\n3. 既存の設備を最大限に活用して、生産効率のさらなる向上を図る。\n4. "),
    ("synth_homophone", "ニュース・社会・技術分野の自然な日本語の例文:\n1. 再生可能エネルギーの導入が進む中、電力網の安定運用が重要な課題となっている。\n2. 人工知能を活用した翻訳精度の向上により、多言語での情報共有が容易になった。\n3. "),
]


def extract_clean_sentences(text: str) -> List[str]:
    out: List[str] = []
    for line in text.splitlines():
        line = re.sub(r"^\s*\d+[\.\)．、]\s*", "", line).strip()
        for seg in SENT_SPLIT_RE.split(line):
            seg = seg.strip()
            if not (12 <= len(seg) <= 85):
                continue
            if not seg.endswith(("。", "！", "？")):
                continue
            if not CLEAN_JA_RE.match(seg):
                continue
            # Require at least 2 kanji so we get rich kanji-conversion examples
            kanji_cnt = sum(1 for ch in seg if "\u4e00" <= ch <= "\u9fff")
            if kanji_cnt < 2:
                continue
            out.append(seg)
    return out


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--model", type=str, default="llm-jp/llm-jp-3-3.7b")
    parser.add_argument("--out", type=Path, default=Path("build/clean-corpora/synthetic_llmjp37b.jsonl"))
    parser.add_argument("--target", type=int, default=8000)
    parser.add_argument("--batch-size", type=int, default=32)
    parser.add_argument("--seed", type=int, default=20270101)
    args = parser.parse_args()

    t0 = time.time()
    torch.manual_seed(args.seed)
    rng = random.Random(args.seed)

    print(f"Loading {args.model} (Apache 2.0, bfloat16, use_kernels=False)...", flush=True)
    tok = AutoTokenizer.from_pretrained(args.model, padding_side="left")
    if tok.pad_token_id is None:
        tok.pad_token = tok.eos_token
    device = torch.device("cuda" if torch.cuda.is_available() else "cpu")
    model = AutoModelForCausalLM.from_pretrained(
        args.model, dtype=torch.bfloat16, use_kernels=False
    ).to(device)
    model.eval()

    seen = set()
    records: List[dict] = []
    if args.out.exists():
        with args.out.open("r", encoding="utf-8") as f:
            for line in f:
                if not line.strip():
                    continue
                rec = json.loads(line)
                if rec["text"] not in seen:
                    seen.add(rec["text"])
                    records.append(rec)
        print(f"Resumed {len(records):,} existing synthetic sentences", flush=True)

    args.out.parent.mkdir(parents=True, exist_ok=True)
    step = 0
    while len(records) < args.target:
        batch_items = [rng.choice(PROMPT_TEMPLATES) for _ in range(args.batch_size)]
        domains = [d for d, _ in batch_items]
        prompts = [p for _, p in batch_items]

        enc = tok(prompts, return_tensors="pt", padding=True).to(device)
        in_len = enc["input_ids"].shape[1]
        with torch.no_grad():
            gen = model.generate(
                **enc,
                max_new_tokens=96,
                do_sample=True,
                temperature=0.88,
                top_p=0.92,
                repetition_penalty=1.08,
                pad_token_id=tok.pad_token_id,
                use_cache=True,
            )
        new_tokens = gen[:, in_len:]
        texts = tok.batch_decode(new_tokens, skip_special_tokens=True)

        added = 0
        new_batch: List[dict] = []
        for dom, txt in zip(domains, texts):
            for sent in extract_clean_sentences(txt):
                if sent not in seen:
                    seen.add(sent)
                    rec = {"text": sent, "domain": dom}
                    records.append(rec)
                    new_batch.append(rec)
                    added += 1

        if new_batch:
            with args.out.open("a", encoding="utf-8") as f:
                for rec in new_batch:
                    f.write(json.dumps(rec, ensure_ascii=False) + "\n")

        step += 1
        if step % 5 == 0 or len(records) >= args.target:
            el = time.time() - t0
            rate = len(records) / max(el, 1e-6)
            print(
                f"  step {step:3d} | {len(records):,}/{args.target:,} sentences (+{added}) | {rate:.1f} sent/s | {el:.0f}s",
                flush=True,
            )

    print(f"Done! Saved {len(records):,} synthetic Apache-2.0 sentences -> {args.out}", flush=True)


if __name__ == "__main__":
    main()
