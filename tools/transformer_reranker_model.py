"""Tiny Character-Level Transformer Encoder for CommonIME 2nd-stage reranking.

Architecture (designed for pure C++20 single-DLL & Android JNI portability):
- Character vocabulary (vocab_size = 4096):
    0: [PAD], 1: [UNK], 2: [CLS], 3: [SEP], 4: [MASK], 5..4095: frequent BMP chars
- Input sequence (max_seq_len = 64):
    [CLS] <context chars (tail up to 28)> [SEP] <candidate chars (up to 33)> [SEP]
- Pre-LN Transformer Encoder:
    d_model = 128, n_heads = 4, n_layers = 3, d_ff = 256, GELU
- Stage 1 (MLM): Linear(d_model -> vocab_size) tied or untied head
- Stage 2 (Reranker): concat([CLS], mean_pool(candidate_tokens)) -> Linear(2*d_model -> 1)
- Binary export format: CMTR v1 (per-row int8 quantized weights + float32 scales/biases)
"""

from __future__ import annotations

import math
import struct
from pathlib import Path
from typing import Dict, List, Sequence, Tuple

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

PAD_ID = 0
UNK_ID = 1
CLS_ID = 2
SEP_ID = 3
MASK_ID = 4
SPECIAL_COUNT = 5

BINARY_MAGIC = b"CMTR"
BINARY_VERSION = 1


class CharTokenizer:
    """Simple BMP character tokenizer that maps 1:1 to a C++ uint16_t table."""

    def __init__(self, chars: Sequence[str]) -> None:
        self.chars: List[str] = list(chars)
        self.char_to_id: Dict[str, int] = {
            ch: SPECIAL_COUNT + idx for idx, ch in enumerate(self.chars)
        }

    @property
    def vocab_size(self) -> int:
        return SPECIAL_COUNT + len(self.chars)

    def encode_text(self, text: str) -> List[int]:
        mapping = self.char_to_id
        return [mapping.get(ch, UNK_ID) for ch in text]

    def encode_pair(
        self, context: str, candidate: str, max_len: int = 64, max_ctx: int | None = None
    ) -> Tuple[List[int], int, int]:
        """Encode [CLS] ctx_tail [SEP] cand [SEP], returning (ids, cand_start, cand_end)."""
        if max_ctx is None:
            max_ctx = 48 if max_len >= 96 else 28
        ctx_ids = self.encode_text(context[-max_ctx:]) if context else []
        max_cand = max(1, max_len - len(ctx_ids) - 3)
        cand_ids = self.encode_text(candidate[:max_cand])
        ids = [CLS_ID] + ctx_ids + [SEP_ID]
        cand_start = len(ids)
        ids.extend(cand_ids)
        cand_end = len(ids)
        ids.append(SEP_ID)
        return ids, cand_start, cand_end

    def save(self, path: Path) -> None:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text("".join(self.chars), encoding="utf-8")

    @classmethod
    def load(cls, path: Path) -> "CharTokenizer":
        content = path.read_text(encoding="utf-8")
        return cls(list(content))


class TransformerBlock(nn.Module):
    def __init__(self, d_model: int, n_heads: int, d_ff: int, dropout: float = 0.1) -> None:
        super().__init__()
        assert d_model % n_heads == 0
        self.d_model = d_model
        self.n_heads = n_heads
        self.d_head = d_model // n_heads

        self.ln1 = nn.LayerNorm(d_model)
        self.qkv = nn.Linear(d_model, 3 * d_model)
        self.out_proj = nn.Linear(d_model, d_model)
        self.ln2 = nn.LayerNorm(d_model)
        self.ff1 = nn.Linear(d_model, d_ff)
        self.ff2 = nn.Linear(d_ff, d_model)
        self.dropout = nn.Dropout(dropout)

    def forward(self, x: torch.Tensor, pad_mask: torch.Tensor) -> torch.Tensor:
        # x: [B, L, D], pad_mask: [B, L] (True = valid, False = pad)
        B, L, D = x.shape
        h = self.ln1(x)
        qkv = self.qkv(h).view(B, L, 3, self.n_heads, self.d_head)
        q = qkv[:, :, 0].transpose(1, 2)  # [B, H, L, Dh]
        k = qkv[:, :, 1].transpose(1, 2)
        v = qkv[:, :, 2].transpose(1, 2)

        attn_mask = pad_mask[:, None, None, :]  # [B, 1, 1, L]
        attn = F.scaled_dot_product_attention(
            q, k, v, attn_mask=attn_mask, dropout_p=self.dropout.p if self.training else 0.0
        )
        attn = attn.transpose(1, 2).contiguous().view(B, L, D)
        x = x + self.dropout(self.out_proj(attn))

        h2 = self.ln2(x)
        h2 = self.ff2(self.dropout(F.gelu(self.ff1(h2), approximate="tanh")))
        x = x + self.dropout(h2)
        return x


class TinyTransformerEncoder(nn.Module):
    def __init__(
        self,
        vocab_size: int = 4096,
        max_seq_len: int = 64,
        d_model: int = 128,
        n_heads: int = 4,
        n_layers: int = 3,
        d_ff: int = 256,
        dropout: float = 0.1,
    ) -> None:
        super().__init__()
        self.vocab_size = vocab_size
        self.max_seq_len = max_seq_len
        self.d_model = d_model
        self.n_heads = n_heads
        self.n_layers = n_layers
        self.d_ff = d_ff

        self.token_emb = nn.Embedding(vocab_size, d_model, padding_idx=PAD_ID)
        self.pos_emb = nn.Embedding(max_seq_len, d_model)
        self.emb_drop = nn.Dropout(dropout)
        self.blocks = nn.ModuleList(
            [TransformerBlock(d_model, n_heads, d_ff, dropout) for _ in range(n_layers)]
        )
        self.ln_final = nn.LayerNorm(d_model)

        self._init_weights()

    def _init_weights(self) -> None:
        nn.init.normal_(self.token_emb.weight, mean=0.0, std=0.02)
        nn.init.normal_(self.pos_emb.weight, mean=0.0, std=0.02)
        with torch.no_grad():
            self.token_emb.weight[PAD_ID].zero_()
        for module in self.modules():
            if isinstance(module, nn.Linear):
                nn.init.normal_(module.weight, mean=0.0, std=0.02)
                if module.bias is not None:
                    nn.init.zeros_(module.bias)

    def forward(self, input_ids: torch.Tensor) -> torch.Tensor:
        B, L = input_ids.shape
        pos = torch.arange(L, device=input_ids.device).unsqueeze(0)
        x = self.emb_drop(self.token_emb(input_ids) + self.pos_emb(pos))
        pad_mask = input_ids != PAD_ID
        for block in self.blocks:
            x = block(x, pad_mask)
        return self.ln_final(x)


class TinyTransformerMLM(nn.Module):
    def __init__(self, encoder: TinyTransformerEncoder) -> None:
        super().__init__()
        self.encoder = encoder
        self.lm_head = nn.Linear(encoder.d_model, encoder.vocab_size, bias=True)
        # Weight tying with token embeddings
        self.lm_head.weight = encoder.token_emb.weight

    def forward(self, input_ids: torch.Tensor) -> torch.Tensor:
        hidden = self.encoder(input_ids)
        return self.lm_head(hidden)


class TinyTransformerReranker(nn.Module):
    def __init__(self, encoder: TinyTransformerEncoder) -> None:
        super().__init__()
        self.encoder = encoder
        self.score_head = nn.Linear(encoder.d_model * 2, 1)
        self.stage1_weight = nn.Parameter(torch.tensor(1.0))
        nn.init.normal_(self.score_head.weight, mean=0.0, std=0.02)
        nn.init.zeros_(self.score_head.bias)

    def score_sequences(
        self, input_ids: torch.Tensor, cand_mask: torch.Tensor
    ) -> torch.Tensor:
        """Return raw transformer score [N] for each (context, candidate) sequence."""
        hidden = self.encoder(input_ids)  # [N, L, D]
        cls_vec = hidden[:, 0, :]  # [N, D]
        mask_f = cand_mask.unsqueeze(-1).to(hidden.dtype)  # [N, L, 1]
        denom = mask_f.sum(dim=1).clamp(min=1.0)
        cand_mean = (hidden * mask_f).sum(dim=1) / denom  # [N, D]
        feat = torch.cat([cls_vec, cand_mean], dim=-1)  # [N, 2*D]
        return self.score_head(feat).squeeze(-1)


def _quantize_rows_int8(weight: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
    """Per-row symmetric int8 quantization: W[r, c] ~= q[r, c] * scale[r]."""
    w = np.asarray(weight, dtype=np.float32)
    max_abs = np.max(np.abs(w), axis=1)
    scales = np.where(max_abs > 1e-8, max_abs / 127.0, 1.0).astype(np.float32)
    q = np.clip(np.round(w / scales[:, None]), -127, 127).astype(np.int8)
    return q, scales


def export_reranker_binary(
    model: TinyTransformerReranker,
    tokenizer: CharTokenizer,
    output_path: Path,
    blend_alpha: float = 0.25,
) -> int:
    """Export TinyTransformerReranker to compact CMTR v1 int8 binary for C++20."""
    enc = model.encoder
    model.eval()
    chunks: List[bytes] = []

    # Header: magic(4), version(u32), vocab_size(u32), max_seq_len(u32),
    #         d_model(u32), n_heads(u32), n_layers(u32), d_ff(u32),
    #         blend_alpha(f32), stage1_weight(f32)
    chunks.append(BINARY_MAGIC)
    chunks.append(
        struct.pack(
            "<7I2f",
            BINARY_VERSION,
            enc.vocab_size,
            enc.max_seq_len,
            enc.d_model,
            enc.n_heads,
            enc.n_layers,
            enc.d_ff,
            float(blend_alpha),
            float(model.stage1_weight.detach().cpu().item()),
        )
    )

    # Vocabulary table: (vocab_size - SPECIAL_COUNT) uint16 BMP codepoints
    codepoints = np.array([ord(ch) for ch in tokenizer.chars], dtype=np.uint16)
    chunks.append(codepoints.tobytes())

    def write_qmat(tensor: torch.Tensor) -> None:
        q, scales = _quantize_rows_int8(tensor.detach().cpu().numpy())
        chunks.append(scales.tobytes())
        chunks.append(q.tobytes())

    def write_f32(tensor: torch.Tensor) -> None:
        arr = tensor.detach().cpu().numpy().astype(np.float32)
        chunks.append(arr.tobytes())

    # Embeddings
    write_qmat(enc.token_emb.weight)  # [V, D]
    write_f32(enc.pos_emb.weight)  # [max_seq_len, D]

    # Transformer blocks
    for block in enc.blocks:
        write_f32(block.ln1.weight)
        write_f32(block.ln1.bias)
        write_qmat(block.qkv.weight)  # [3*D, D]
        write_f32(block.qkv.bias)
        write_qmat(block.out_proj.weight)  # [D, D]
        write_f32(block.out_proj.bias)
        write_f32(block.ln2.weight)
        write_f32(block.ln2.bias)
        write_qmat(block.ff1.weight)  # [d_ff, D]
        write_f32(block.ff1.bias)
        write_qmat(block.ff2.weight)  # [D, d_ff]
        write_f32(block.ff2.bias)

    # Final LayerNorm & Score head
    write_f32(enc.ln_final.weight)
    write_f32(enc.ln_final.bias)
    write_f32(model.score_head.weight.squeeze(0))  # [2*D]
    write_f32(model.score_head.bias)  # [1]

    blob = b"".join(chunks)
    output_path.parent.mkdir(parents=True, exist_ok=True)
    output_path.write_bytes(blob)
    return len(blob)
