#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace commonime {

// Pure C++20 int8 inference engine for the CommonIME 2nd-stage Tiny Transformer
// Encoder reranker (CMTR v1 binary format). Zero external runtime dependencies;
// portable across Windows x64/Win32 (AVX2+FMA / SSE2) and Android ARM64 (NEON).
class TransformerReranker {
public:
    TransformerReranker() = default;

    // Parse and bind to a memory-mapped or owned CMTR v1 binary buffer.
    // The buffer must remain valid for the lifetime of this object.
    bool Reset(std::span<const std::byte> data) noexcept;

    [[nodiscard]] bool IsReady() const noexcept { return ready_; }
    [[nodiscard]] float BlendAlpha() const noexcept { return blend_alpha_; }
    [[nodiscard]] float Stage1Weight() const noexcept { return stage1_weight_; }
    [[nodiscard]] std::uint32_t VocabSize() const noexcept { return vocab_size_; }
    [[nodiscard]] std::uint32_t MaxSeqLen() const noexcept { return max_seq_len_; }
    [[nodiscard]] std::uint32_t ModelDim() const noexcept { return d_model_; }
    [[nodiscard]] std::uint32_t NumHeads() const noexcept { return n_heads_; }
    [[nodiscard]] std::uint32_t NumLayers() const noexcept { return n_layers_; }
    [[nodiscard]] std::uint32_t FeedForwardDim() const noexcept { return d_ff_; }

    // Score a single (left_context, candidate_surface) pair. Higher = more natural.
    [[nodiscard]] float Score(
        std::wstring_view left_context,
        std::wstring_view candidate_surface) const noexcept;

private:
    struct QMatrixView {
        std::vector<float> scales;
        const std::int8_t* data = nullptr;
        std::uint32_t rows = 0;
        std::uint32_t cols = 0;
    };

    struct BlockView {
        std::vector<float> ln1_w;
        std::vector<float> ln1_b;
        QMatrixView qkv_w;
        std::vector<float> qkv_b;
        QMatrixView out_w;
        std::vector<float> out_b;
        std::vector<float> ln2_w;
        std::vector<float> ln2_b;
        QMatrixView ff1_w;
        std::vector<float> ff1_b;
        QMatrixView ff2_w;
        std::vector<float> ff2_b;
    };

    bool ready_ = false;
    std::uint64_t generation_ = 0;
    std::uint32_t vocab_size_ = 0;
    std::uint32_t max_seq_len_ = 0;
    std::uint32_t d_model_ = 0;
    std::uint32_t n_heads_ = 0;
    std::uint32_t n_layers_ = 0;
    std::uint32_t d_ff_ = 0;
    float blend_alpha_ = 0.25F;
    float stage1_weight_ = 1.0F;

    std::vector<std::uint16_t> char_to_id_;  // 65536-entry BMP direct lookup
    QMatrixView token_emb_;
    std::vector<float> pos_emb_;
    std::vector<BlockView> blocks_;
    std::vector<float> ln_final_w_;
    std::vector<float> ln_final_b_;
    std::vector<float> score_w_;
    std::vector<float> score_b_;
};

}  // namespace commonime
