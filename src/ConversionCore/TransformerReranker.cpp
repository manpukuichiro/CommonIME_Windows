#include "TransformerReranker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>

#if defined(__aarch64__)
#include <arm_neon.h>
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
#include <immintrin.h>
#include <intrin.h>
#endif

namespace commonime {

namespace {

constexpr std::uint16_t kUnkId = 1;
constexpr std::uint16_t kClsId = 2;
constexpr std::uint16_t kSepId = 3;
constexpr std::uint32_t kSpecialCount = 5;
constexpr std::uint32_t kSupportedVersion = 1;
constexpr std::size_t kMaxContextChars = 28;
constexpr float kLayerNormEps = 1.0e-5F;
constexpr float kSqrt2OverPi = 0.7978845608028654F;

struct BinaryReader {
    const std::byte* base = nullptr;
    std::size_t size = 0;
    std::size_t offset = 0;

    template <typename T>
    bool ReadScalar(T& out) noexcept {
        if (offset + sizeof(T) > size) {
            return false;
        }
        std::memcpy(&out, base + offset, sizeof(T));
        offset += sizeof(T);
        return true;
    }

    template <typename T>
    const T* ReadBytesAs(std::size_t count) noexcept {
        const std::size_t bytes = count * sizeof(T);
        if (count > 0 && bytes / sizeof(T) != count) {
            return nullptr;
        }
        if (offset + bytes > size) {
            return nullptr;
        }
        const auto* ptr = reinterpret_cast<const T*>(base + offset);
        offset += bytes;
        return ptr;
    }

    bool ReadFloats(std::size_t count, std::vector<float>& out) noexcept {
        const std::size_t bytes = count * sizeof(float);
        if (count > 0 && bytes / sizeof(float) != count) {
            return false;
        }
        if (offset + bytes > size) {
            return false;
        }
        try {
            out.resize(count);
        } catch (...) {
            return false;
        }
        if (bytes > 0) {
            std::memcpy(out.data(), base + offset, bytes);
        }
        offset += bytes;
        return true;
    }
};

void LayerNorm(
    const float* __restrict input,
    const float* __restrict weight,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t dim) noexcept {
    float mean = 0.0F;
    for (std::uint32_t i = 0; i < dim; ++i) {
        mean += input[i];
    }
    mean /= static_cast<float>(dim);

    float var = 0.0F;
    for (std::uint32_t i = 0; i < dim; ++i) {
        const float d = input[i] - mean;
        var += d * d;
    }
    var /= static_cast<float>(dim);
    const float inv_std = 1.0F / std::sqrt(var + kLayerNormEps);

    for (std::uint32_t i = 0; i < dim; ++i) {
        output[i] = (input[i] - mean) * inv_std * weight[i] + bias[i];
    }
}

#if defined(__aarch64__)

void LinearQSingle(
    const float* __restrict input,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    const std::uint32_t vec_end = cols & ~15u;
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float32x4_t acc0 = vdupq_n_f32(0.0F);
        float32x4_t acc1 = vdupq_n_f32(0.0F);
        for (std::uint32_t c = 0; c < vec_end; c += 16) {
            const int8x16_t q16 = vld1q_s8(row_q + c);
            const int16x8_t q_lo = vmovl_s8(vget_low_s8(q16));
            const int16x8_t q_hi = vmovl_s8(vget_high_s8(q16));
            const float32x4_t w0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q_lo)));
            const float32x4_t w1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q_lo)));
            const float32x4_t w2 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q_hi)));
            const float32x4_t w3 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q_hi)));
            acc0 = vfmaq_f32(acc0, vld1q_f32(input + c), w0);
            acc1 = vfmaq_f32(acc1, vld1q_f32(input + c + 4), w1);
            acc0 = vfmaq_f32(acc0, vld1q_f32(input + c + 8), w2);
            acc1 = vfmaq_f32(acc1, vld1q_f32(input + c + 12), w3);
        }
        float acc = vaddvq_f32(vaddq_f32(acc0, acc1));
        for (std::uint32_t c = vec_end; c < cols; ++c) {
            acc += input[c] * static_cast<float>(row_q[c]);
        }
        output[r] = acc * scales[r] + bias[r];
    }
}

void LinearQBatch4(
    const float* __restrict in0,
    const float* __restrict in1,
    const float* __restrict in2,
    const float* __restrict in3,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict out0,
    float* __restrict out1,
    float* __restrict out2,
    float* __restrict out3,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    const std::uint32_t vec_end = cols & ~15u;
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float32x4_t acc0 = vdupq_n_f32(0.0F);
        float32x4_t acc1 = vdupq_n_f32(0.0F);
        float32x4_t acc2 = vdupq_n_f32(0.0F);
        float32x4_t acc3 = vdupq_n_f32(0.0F);
        for (std::uint32_t c = 0; c < vec_end; c += 16) {
            const int8x16_t q16 = vld1q_s8(row_q + c);
            const int16x8_t q_lo = vmovl_s8(vget_low_s8(q16));
            const int16x8_t q_hi = vmovl_s8(vget_high_s8(q16));
            const float32x4_t w0 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q_lo)));
            const float32x4_t w1 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q_lo)));
            const float32x4_t w2 = vcvtq_f32_s32(vmovl_s16(vget_low_s16(q_hi)));
            const float32x4_t w3 = vcvtq_f32_s32(vmovl_s16(vget_high_s16(q_hi)));

            acc0 = vfmaq_f32(acc0, vld1q_f32(in0 + c), w0);
            acc1 = vfmaq_f32(acc1, vld1q_f32(in1 + c), w0);
            acc2 = vfmaq_f32(acc2, vld1q_f32(in2 + c), w0);
            acc3 = vfmaq_f32(acc3, vld1q_f32(in3 + c), w0);

            acc0 = vfmaq_f32(acc0, vld1q_f32(in0 + c + 4), w1);
            acc1 = vfmaq_f32(acc1, vld1q_f32(in1 + c + 4), w1);
            acc2 = vfmaq_f32(acc2, vld1q_f32(in2 + c + 4), w1);
            acc3 = vfmaq_f32(acc3, vld1q_f32(in3 + c + 4), w1);

            acc0 = vfmaq_f32(acc0, vld1q_f32(in0 + c + 8), w2);
            acc1 = vfmaq_f32(acc1, vld1q_f32(in1 + c + 8), w2);
            acc2 = vfmaq_f32(acc2, vld1q_f32(in2 + c + 8), w2);
            acc3 = vfmaq_f32(acc3, vld1q_f32(in3 + c + 8), w2);

            acc0 = vfmaq_f32(acc0, vld1q_f32(in0 + c + 12), w3);
            acc1 = vfmaq_f32(acc1, vld1q_f32(in1 + c + 12), w3);
            acc2 = vfmaq_f32(acc2, vld1q_f32(in2 + c + 12), w3);
            acc3 = vfmaq_f32(acc3, vld1q_f32(in3 + c + 12), w3);
        }
        float s0 = vaddvq_f32(acc0);
        float s1 = vaddvq_f32(acc1);
        float s2 = vaddvq_f32(acc2);
        float s3 = vaddvq_f32(acc3);
        for (std::uint32_t c = vec_end; c < cols; ++c) {
            const float w = static_cast<float>(row_q[c]);
            s0 += in0[c] * w;
            s1 += in1[c] * w;
            s2 += in2[c] * w;
            s3 += in3[c] * w;
        }
        const float sc = scales[r];
        const float b = bias[r];
        out0[r] = s0 * sc + b;
        out1[r] = s1 * sc + b;
        out2[r] = s2 * sc + b;
        out3[r] = s3 * sc + b;
    }
}

[[nodiscard]] float DotProduct(const float* __restrict a, const float* __restrict b, std::uint32_t dim) noexcept {
    const std::uint32_t vec_end = dim & ~3u;
    float32x4_t acc = vdupq_n_f32(0.0F);
    for (std::uint32_t d = 0; d < vec_end; d += 4) {
        acc = vfmaq_f32(acc, vld1q_f32(a + d), vld1q_f32(b + d));
    }
    float sum = vaddvq_f32(acc);
    for (std::uint32_t d = vec_end; d < dim; ++d) {
        sum += a[d] * b[d];
    }
    return sum;
}

void Axpy(float* __restrict dst, const float* __restrict src, float weight, std::uint32_t dim) noexcept {
    const std::uint32_t vec_end = dim & ~3u;
    for (std::uint32_t d = 0; d < vec_end; d += 4) {
        vst1q_f32(dst + d, vfmaq_n_f32(vld1q_f32(dst + d), vld1q_f32(src + d), weight));
    }
    for (std::uint32_t d = vec_end; d < dim; ++d) {
        dst[d] += weight * src[d];
    }
}

#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))

[[nodiscard]] bool DetectAvx2Fma() noexcept {
    int info[4]{};
    __cpuid(info, 0);
    if (info[0] < 7) {
        return false;
    }
    __cpuid(info, 1);
    const bool has_osxsave = (info[2] & (1 << 27)) != 0;
    const bool has_avx = (info[2] & (1 << 28)) != 0;
    const bool has_fma = (info[2] & (1 << 12)) != 0;
    if (!has_osxsave || !has_avx || !has_fma) {
        return false;
    }
    const unsigned long long xcr0 = _xgetbv(0);
    if ((xcr0 & 0x6ULL) != 0x6ULL) {
        return false;
    }
    __cpuidex(info, 7, 0);
    return (info[1] & (1 << 5)) != 0;  // AVX2
}

[[nodiscard]] bool SupportsAvx2Fma() noexcept {
    static const bool supported = DetectAvx2Fma();
    return supported;
}

[[nodiscard]] inline float HorizontalSum256(__m256 v) noexcept {
    const __m128 lo = _mm256_castps256_ps128(v);
    const __m128 hi = _mm256_extractf128_ps(v, 1);
    __m128 sum = _mm_add_ps(lo, hi);
    __m128 shuf = _mm_movehdup_ps(sum);
    sum = _mm_add_ps(sum, shuf);
    shuf = _mm_movehl_ps(shuf, sum);
    sum = _mm_add_ss(sum, shuf);
    return _mm_cvtss_f32(sum);
}

void LinearQSingleAvx2(
    const float* __restrict input,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    const std::uint32_t vec_end = cols & ~15u;
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        __m256 acc0 = _mm256_setzero_ps();
        __m256 acc1 = _mm256_setzero_ps();
        for (std::uint32_t c = 0; c < vec_end; c += 16) {
            const __m128i q16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row_q + c));
            const __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q16));
            const __m256 w1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(q16, 8)));
            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(input + c), w0, acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(input + c + 8), w1, acc1);
        }
        float acc = HorizontalSum256(_mm256_add_ps(acc0, acc1));
        for (std::uint32_t c = vec_end; c < cols; ++c) {
            acc += input[c] * static_cast<float>(row_q[c]);
        }
        output[r] = acc * scales[r] + bias[r];
    }
}

void LinearQBatch4Avx2(
    const float* __restrict in0,
    const float* __restrict in1,
    const float* __restrict in2,
    const float* __restrict in3,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict out0,
    float* __restrict out1,
    float* __restrict out2,
    float* __restrict out3,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    const std::uint32_t vec_end = cols & ~15u;
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        __m256 acc0 = _mm256_setzero_ps();
        __m256 acc1 = _mm256_setzero_ps();
        __m256 acc2 = _mm256_setzero_ps();
        __m256 acc3 = _mm256_setzero_ps();
        for (std::uint32_t c = 0; c < vec_end; c += 16) {
            const __m128i q16 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(row_q + c));
            const __m256 w0 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(q16));
            const __m256 w1 = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_srli_si128(q16, 8)));

            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(in0 + c), w0, acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(in1 + c), w0, acc1);
            acc2 = _mm256_fmadd_ps(_mm256_loadu_ps(in2 + c), w0, acc2);
            acc3 = _mm256_fmadd_ps(_mm256_loadu_ps(in3 + c), w0, acc3);

            acc0 = _mm256_fmadd_ps(_mm256_loadu_ps(in0 + c + 8), w1, acc0);
            acc1 = _mm256_fmadd_ps(_mm256_loadu_ps(in1 + c + 8), w1, acc1);
            acc2 = _mm256_fmadd_ps(_mm256_loadu_ps(in2 + c + 8), w1, acc2);
            acc3 = _mm256_fmadd_ps(_mm256_loadu_ps(in3 + c + 8), w1, acc3);
        }
        float s0 = HorizontalSum256(acc0);
        float s1 = HorizontalSum256(acc1);
        float s2 = HorizontalSum256(acc2);
        float s3 = HorizontalSum256(acc3);
        for (std::uint32_t c = vec_end; c < cols; ++c) {
            const float w = static_cast<float>(row_q[c]);
            s0 += in0[c] * w;
            s1 += in1[c] * w;
            s2 += in2[c] * w;
            s3 += in3[c] * w;
        }
        const float sc = scales[r];
        const float b = bias[r];
        out0[r] = s0 * sc + b;
        out1[r] = s1 * sc + b;
        out2[r] = s2 * sc + b;
        out3[r] = s3 * sc + b;
    }
}

[[nodiscard]] float DotProductAvx2(
    const float* __restrict a,
    const float* __restrict b,
    std::uint32_t dim) noexcept {
    const std::uint32_t vec_end = dim & ~7u;
    __m256 acc = _mm256_setzero_ps();
    for (std::uint32_t d = 0; d < vec_end; d += 8) {
        acc = _mm256_fmadd_ps(_mm256_loadu_ps(a + d), _mm256_loadu_ps(b + d), acc);
    }
    float sum = HorizontalSum256(acc);
    for (std::uint32_t d = vec_end; d < dim; ++d) {
        sum += a[d] * b[d];
    }
    return sum;
}

void AxpyAvx2(
    float* __restrict dst,
    const float* __restrict src,
    float weight,
    std::uint32_t dim) noexcept {
    const std::uint32_t vec_end = dim & ~7u;
    const __m256 vw = _mm256_set1_ps(weight);
    for (std::uint32_t d = 0; d < vec_end; d += 8) {
        const __m256 vd = _mm256_loadu_ps(dst + d);
        const __m256 vs = _mm256_loadu_ps(src + d);
        _mm256_storeu_ps(dst + d, _mm256_fmadd_ps(vs, vw, vd));
    }
    for (std::uint32_t d = vec_end; d < dim; ++d) {
        dst[d] += weight * src[d];
    }
}

void LinearQSingleScalar(
    const float* __restrict input,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float acc = 0.0F;
        for (std::uint32_t c = 0; c < cols; ++c) {
            acc += input[c] * static_cast<float>(row_q[c]);
        }
        output[r] = acc * scales[r] + bias[r];
    }
}

void LinearQBatch4Scalar(
    const float* __restrict in0,
    const float* __restrict in1,
    const float* __restrict in2,
    const float* __restrict in3,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict out0,
    float* __restrict out1,
    float* __restrict out2,
    float* __restrict out3,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float s0 = 0.0F, s1 = 0.0F, s2 = 0.0F, s3 = 0.0F;
        for (std::uint32_t c = 0; c < cols; ++c) {
            const float w = static_cast<float>(row_q[c]);
            s0 += in0[c] * w;
            s1 += in1[c] * w;
            s2 += in2[c] * w;
            s3 += in3[c] * w;
        }
        const float sc = scales[r];
        const float b = bias[r];
        out0[r] = s0 * sc + b;
        out1[r] = s1 * sc + b;
        out2[r] = s2 * sc + b;
        out3[r] = s3 * sc + b;
    }
}

void LinearQSingle(
    const float* __restrict input,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    if (SupportsAvx2Fma()) {
        LinearQSingleAvx2(input, scales, qdata, bias, output, rows, cols);
    } else {
        LinearQSingleScalar(input, scales, qdata, bias, output, rows, cols);
    }
}

void LinearQBatch4(
    const float* __restrict in0,
    const float* __restrict in1,
    const float* __restrict in2,
    const float* __restrict in3,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict out0,
    float* __restrict out1,
    float* __restrict out2,
    float* __restrict out3,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    if (SupportsAvx2Fma()) {
        LinearQBatch4Avx2(in0, in1, in2, in3, scales, qdata, bias, out0, out1, out2, out3, rows, cols);
    } else {
        LinearQBatch4Scalar(in0, in1, in2, in3, scales, qdata, bias, out0, out1, out2, out3, rows, cols);
    }
}

[[nodiscard]] float DotProduct(const float* __restrict a, const float* __restrict b, std::uint32_t dim) noexcept {
    if (SupportsAvx2Fma()) {
        return DotProductAvx2(a, b, dim);
    }
    float sum = 0.0F;
    for (std::uint32_t d = 0; d < dim; ++d) {
        sum += a[d] * b[d];
    }
    return sum;
}

void Axpy(float* __restrict dst, const float* __restrict src, float weight, std::uint32_t dim) noexcept {
    if (SupportsAvx2Fma()) {
        AxpyAvx2(dst, src, weight, dim);
        return;
    }
    for (std::uint32_t d = 0; d < dim; ++d) {
        dst[d] += weight * src[d];
    }
}

#else

void LinearQSingle(
    const float* __restrict input,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float acc = 0.0F;
        for (std::uint32_t c = 0; c < cols; ++c) {
            acc += input[c] * static_cast<float>(row_q[c]);
        }
        output[r] = acc * scales[r] + bias[r];
    }
}

void LinearQBatch4(
    const float* __restrict in0,
    const float* __restrict in1,
    const float* __restrict in2,
    const float* __restrict in3,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict out0,
    float* __restrict out1,
    float* __restrict out2,
    float* __restrict out3,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    for (std::uint32_t r = 0; r < rows; ++r) {
        const std::int8_t* __restrict row_q = qdata + static_cast<std::size_t>(r) * cols;
        float s0 = 0.0F, s1 = 0.0F, s2 = 0.0F, s3 = 0.0F;
        for (std::uint32_t c = 0; c < cols; ++c) {
            const float w = static_cast<float>(row_q[c]);
            s0 += in0[c] * w;
            s1 += in1[c] * w;
            s2 += in2[c] * w;
            s3 += in3[c] * w;
        }
        const float sc = scales[r];
        const float b = bias[r];
        out0[r] = s0 * sc + b;
        out1[r] = s1 * sc + b;
        out2[r] = s2 * sc + b;
        out3[r] = s3 * sc + b;
    }
}

[[nodiscard]] float DotProduct(const float* __restrict a, const float* __restrict b, std::uint32_t dim) noexcept {
    float sum = 0.0F;
    for (std::uint32_t d = 0; d < dim; ++d) {
        sum += a[d] * b[d];
    }
    return sum;
}

void Axpy(float* __restrict dst, const float* __restrict src, float weight, std::uint32_t dim) noexcept {
    for (std::uint32_t d = 0; d < dim; ++d) {
        dst[d] += weight * src[d];
    }
}

#endif

void LinearQSequence(
    const float* __restrict input,
    std::uint32_t seq_len,
    const float* __restrict scales,
    const std::int8_t* __restrict qdata,
    const float* __restrict bias,
    float* __restrict output,
    std::uint32_t rows,
    std::uint32_t cols) noexcept {
    std::uint32_t t = 0;
    for (; t + 4 <= seq_len; t += 4) {
        LinearQBatch4(
            input + static_cast<std::size_t>(t) * cols,
            input + static_cast<std::size_t>(t + 1) * cols,
            input + static_cast<std::size_t>(t + 2) * cols,
            input + static_cast<std::size_t>(t + 3) * cols,
            scales,
            qdata,
            bias,
            output + static_cast<std::size_t>(t) * rows,
            output + static_cast<std::size_t>(t + 1) * rows,
            output + static_cast<std::size_t>(t + 2) * rows,
            output + static_cast<std::size_t>(t + 3) * rows,
            rows,
            cols);
    }
    for (; t < seq_len; ++t) {
        LinearQSingle(
            input + static_cast<std::size_t>(t) * cols,
            scales,
            qdata,
            bias,
            output + static_cast<std::size_t>(t) * rows,
            rows,
            cols);
    }
}

[[nodiscard]] float GeluTanh(float x) noexcept {
    const float x3 = x * x * x;
    const float inner = kSqrt2OverPi * (x + 0.044715F * x3);
    return 0.5F * x * (1.0F + std::tanh(inner));
}

struct ScoreCacheEntry {
    std::uint64_t generation = 0;
    std::wstring context;
    std::wstring candidate;
    float score = 0.0F;
};

struct InferenceScratch {
    std::vector<float> x;
    std::vector<float> norm_buf;
    std::vector<float> qkv;
    std::vector<float> attn_out;
    std::vector<float> ff_buf;
    std::vector<float> proj_buf;
    std::vector<float> cand_mean;
    std::vector<float> scores;
    std::array<ScoreCacheEntry, 128> cache;
};

[[nodiscard]] std::size_t HashPair(std::wstring_view a, std::wstring_view b) noexcept {
    std::uint64_t h = 1469598103934665603ULL;
    for (const wchar_t ch : a) {
        h ^= static_cast<std::uint64_t>(ch);
        h *= 1099511628211ULL;
    }
    h ^= 0x9E3779B97F4A7C15ULL;
    for (const wchar_t ch : b) {
        h ^= static_cast<std::uint64_t>(ch);
        h *= 1099511628211ULL;
    }
    return static_cast<std::size_t>(h ^ (h >> 32));
}

}  // namespace

bool TransformerReranker::Reset(std::span<const std::byte> data) noexcept {
    ready_ = false;
    ++generation_;
    blocks_.clear();
    char_to_id_.clear();

    if (data.size() < 40) {
        return false;
    }
    if (std::memcmp(data.data(), "CMTR", 4) != 0) {
        return false;
    }

    BinaryReader reader{data.data(), data.size(), 4};
    std::uint32_t version = 0;
    if (!reader.ReadScalar(version) || version != kSupportedVersion ||
        !reader.ReadScalar(vocab_size_) || !reader.ReadScalar(max_seq_len_) ||
        !reader.ReadScalar(d_model_) || !reader.ReadScalar(n_heads_) ||
        !reader.ReadScalar(n_layers_) || !reader.ReadScalar(d_ff_) ||
        !reader.ReadScalar(blend_alpha_) || !reader.ReadScalar(stage1_weight_)) {
        return false;
    }

    if (vocab_size_ <= kSpecialCount || vocab_size_ > 65536 ||
        max_seq_len_ < 8 || max_seq_len_ > 256 ||
        d_model_ == 0 || d_model_ > 512 ||
        n_heads_ == 0 || (d_model_ % n_heads_) != 0 ||
        n_layers_ == 0 || n_layers_ > 12 ||
        d_ff_ == 0 || d_ff_ > 2048) {
        return false;
    }

    const std::uint32_t char_count = vocab_size_ - kSpecialCount;
    const std::size_t codepoint_bytes = static_cast<std::size_t>(char_count) * sizeof(std::uint16_t);
    if (reader.offset + codepoint_bytes > reader.size) {
        return false;
    }
    try {
        char_to_id_.assign(65536, kUnkId);
        for (std::uint32_t i = 0; i < char_count; ++i) {
            std::uint16_t cp = 0;
            std::memcpy(&cp, reader.base + reader.offset + static_cast<std::size_t>(i) * 2, 2);
            char_to_id_[cp] = static_cast<std::uint16_t>(kSpecialCount + i);
        }
        reader.offset += codepoint_bytes;
    } catch (...) {
        return false;
    }

    const auto read_qmat = [&](QMatrixView& mat, std::uint32_t rows, std::uint32_t cols) -> bool {
        mat.rows = rows;
        mat.cols = cols;
        if (!reader.ReadFloats(rows, mat.scales)) {
            return false;
        }
        mat.data = reader.ReadBytesAs<std::int8_t>(static_cast<std::size_t>(rows) * cols);
        return mat.data != nullptr;
    };

    if (!read_qmat(token_emb_, vocab_size_, d_model_)) {
        return false;
    }
    if (!reader.ReadFloats(static_cast<std::size_t>(max_seq_len_) * d_model_, pos_emb_)) {
        return false;
    }

    try {
        blocks_.resize(n_layers_);
    } catch (...) {
        return false;
    }
    for (std::uint32_t layer = 0; layer < n_layers_; ++layer) {
        BlockView& b = blocks_[layer];
        if (!reader.ReadFloats(d_model_, b.ln1_w) ||
            !reader.ReadFloats(d_model_, b.ln1_b) ||
            !read_qmat(b.qkv_w, 3 * d_model_, d_model_) ||
            !reader.ReadFloats(3 * d_model_, b.qkv_b) ||
            !read_qmat(b.out_w, d_model_, d_model_) ||
            !reader.ReadFloats(d_model_, b.out_b) ||
            !reader.ReadFloats(d_model_, b.ln2_w) ||
            !reader.ReadFloats(d_model_, b.ln2_b) ||
            !read_qmat(b.ff1_w, d_ff_, d_model_) ||
            !reader.ReadFloats(d_ff_, b.ff1_b) ||
            !read_qmat(b.ff2_w, d_model_, d_ff_) ||
            !reader.ReadFloats(d_model_, b.ff2_b)) {
            return false;
        }
    }

    if (!reader.ReadFloats(d_model_, ln_final_w_) ||
        !reader.ReadFloats(d_model_, ln_final_b_) ||
        !reader.ReadFloats(2 * d_model_, score_w_) ||
        !reader.ReadFloats(1, score_b_)) {
        return false;
    }

    ready_ = true;
    return true;
}

float TransformerReranker::Score(
    std::wstring_view left_context,
    std::wstring_view candidate_surface) const noexcept {
    if (!ready_ || candidate_surface.empty()) {
        return 0.0F;
    }

    const std::size_t max_ctx_chars = max_seq_len_ >= 96 ? 48 : kMaxContextChars;
    const std::size_t ctx_len = (std::min)(left_context.size(), max_ctx_chars);
    const std::wstring_view ctx_tail = left_context.substr(left_context.size() - ctx_len);

    thread_local InferenceScratch scratch;
    const std::size_t cache_slot = HashPair(ctx_tail, candidate_surface) & (scratch.cache.size() - 1);
    ScoreCacheEntry& cached = scratch.cache[cache_slot];
    if (cached.generation == generation_ &&
        cached.context == ctx_tail &&
        cached.candidate == candidate_surface) {
        return cached.score;
    }

    // Encode [CLS] ctx_tail [SEP] cand [SEP] up to max_seq_len_
    std::uint16_t ids[256];
    std::uint32_t seq_len = 0;
    ids[seq_len++] = kClsId;

    for (std::size_t i = 0; i < ctx_tail.size() && seq_len + 3 < max_seq_len_; ++i) {
        const auto cp = static_cast<std::uint32_t>(ctx_tail[i]);
        ids[seq_len++] = cp <= 0xFFFFu ? char_to_id_[cp] : kUnkId;
    }
    ids[seq_len++] = kSepId;

    const std::uint32_t cand_start = seq_len;
    const std::uint32_t max_cand = max_seq_len_ > seq_len + 1 ? max_seq_len_ - seq_len - 1 : 0;
    const std::size_t cand_len = (std::min)(candidate_surface.size(), static_cast<std::size_t>(max_cand));
    for (std::size_t i = 0; i < cand_len; ++i) {
        const auto cp = static_cast<std::uint32_t>(candidate_surface[i]);
        ids[seq_len++] = cp <= 0xFFFFu ? char_to_id_[cp] : kUnkId;
    }
    const std::uint32_t cand_end = seq_len;
    ids[seq_len++] = kSepId;

    if (cand_end <= cand_start) {
        return 0.0F;
    }

    const std::uint32_t D = d_model_;
    const std::uint32_t H = n_heads_;
    const std::uint32_t Dh = D / H;
    const float inv_sqrt_dh = 1.0F / std::sqrt(static_cast<float>(Dh));

    try {
        const std::size_t seq_d = static_cast<std::size_t>(seq_len) * D;
        const std::size_t seq_ff = static_cast<std::size_t>(seq_len) * d_ff_;
        if (scratch.x.size() < seq_d) scratch.x.resize(seq_d);
        if (scratch.norm_buf.size() < seq_d) scratch.norm_buf.resize(seq_d);
        if (scratch.qkv.size() < seq_d * 3) scratch.qkv.resize(seq_d * 3);
        if (scratch.attn_out.size() < seq_d) scratch.attn_out.resize(seq_d);
        if (scratch.ff_buf.size() < seq_ff) scratch.ff_buf.resize(seq_ff);
        if (scratch.proj_buf.size() < D) scratch.proj_buf.resize(D);
        if (scratch.cand_mean.size() < D) scratch.cand_mean.resize(D);
        if (scratch.scores.size() < seq_len) scratch.scores.resize(seq_len);

        float* __restrict x = scratch.x.data();
        float* __restrict norm_buf = scratch.norm_buf.data();
        float* __restrict qkv = scratch.qkv.data();
        float* __restrict attn_out = scratch.attn_out.data();
        float* __restrict ff_buf = scratch.ff_buf.data();
        float* __restrict proj_buf = scratch.proj_buf.data();
        float* __restrict cand_mean = scratch.cand_mean.data();
        float* __restrict scores = scratch.scores.data();

        // Token + positional embedding lookup
        for (std::uint32_t t = 0; t < seq_len; ++t) {
            const std::uint16_t tok = ids[t];
            const float scale = token_emb_.scales[tok];
            const std::int8_t* qrow = token_emb_.data + static_cast<std::size_t>(tok) * D;
            const float* prow = pos_emb_.data() + static_cast<std::size_t>(t) * D;
            float* dst = x + static_cast<std::size_t>(t) * D;
            for (std::uint32_t c = 0; c < D; ++c) {
                dst[c] = static_cast<float>(qrow[c]) * scale + prow[c];
            }
        }

        for (std::uint32_t layer = 0; layer < n_layers_; ++layer) {
            const BlockView& b = blocks_[layer];

            // Pre-LN1 across sequence + batched QKV projection
            for (std::uint32_t t = 0; t < seq_len; ++t) {
                LayerNorm(
                    x + static_cast<std::size_t>(t) * D,
                    b.ln1_w.data(),
                    b.ln1_b.data(),
                    norm_buf + static_cast<std::size_t>(t) * D,
                    D);
            }
            LinearQSequence(
                norm_buf,
                seq_len,
                b.qkv_w.scales.data(),
                b.qkv_w.data,
                b.qkv_b.data(),
                qkv,
                3 * D,
                D);

            // Multi-head self-attention
            std::fill_n(attn_out, seq_d, 0.0F);
            for (std::uint32_t h = 0; h < H; ++h) {
                const std::uint32_t h_off = h * Dh;
                for (std::uint32_t i = 0; i < seq_len; ++i) {
                    const float* qi = qkv + static_cast<std::size_t>(i) * 3 * D + h_off;
                    float max_s = -1.0e30F;
                    for (std::uint32_t j = 0; j < seq_len; ++j) {
                        const float* kj = qkv + static_cast<std::size_t>(j) * 3 * D + D + h_off;
                        const float s = DotProduct(qi, kj, Dh) * inv_sqrt_dh;
                        scores[j] = s;
                        if (s > max_s) {
                            max_s = s;
                        }
                    }
                    float sum_exp = 0.0F;
                    for (std::uint32_t j = 0; j < seq_len; ++j) {
                        scores[j] = std::exp(scores[j] - max_s);
                        sum_exp += scores[j];
                    }
                    const float inv_sum = 1.0F / sum_exp;
                    float* out_i = attn_out + static_cast<std::size_t>(i) * D + h_off;
                    for (std::uint32_t j = 0; j < seq_len; ++j) {
                        const float w = scores[j] * inv_sum;
                        const float* vj = qkv + static_cast<std::size_t>(j) * 3 * D + 2 * D + h_off;
                        Axpy(out_i, vj, w, Dh);
                    }
                }
            }

            // Batched output projection + residual add
            LinearQSequence(
                attn_out,
                seq_len,
                b.out_w.scales.data(),
                b.out_w.data,
                b.out_b.data(),
                norm_buf,
                D,
                D);
            for (std::size_t i = 0; i < seq_d; ++i) {
                x[i] += norm_buf[i];
            }

            // Pre-LN2 across sequence + batched FFN (ff1 -> GELU -> ff2) + residual add
            for (std::uint32_t t = 0; t < seq_len; ++t) {
                LayerNorm(
                    x + static_cast<std::size_t>(t) * D,
                    b.ln2_w.data(),
                    b.ln2_b.data(),
                    norm_buf + static_cast<std::size_t>(t) * D,
                    D);
            }
            LinearQSequence(
                norm_buf,
                seq_len,
                b.ff1_w.scales.data(),
                b.ff1_w.data,
                b.ff1_b.data(),
                ff_buf,
                d_ff_,
                D);
            for (std::size_t i = 0; i < seq_ff; ++i) {
                ff_buf[i] = GeluTanh(ff_buf[i]);
            }
            LinearQSequence(
                ff_buf,
                seq_len,
                b.ff2_w.scales.data(),
                b.ff2_w.data,
                b.ff2_b.data(),
                norm_buf,
                D,
                d_ff_);
            for (std::size_t i = 0; i < seq_d; ++i) {
                x[i] += norm_buf[i];
            }
        }

        // Final LayerNorm on [CLS] and candidate tokens
        LayerNorm(x, ln_final_w_.data(), ln_final_b_.data(), proj_buf, D);
        std::fill_n(cand_mean, D, 0.0F);
        for (std::uint32_t t = cand_start; t < cand_end; ++t) {
            LayerNorm(
                x + static_cast<std::size_t>(t) * D,
                ln_final_w_.data(),
                ln_final_b_.data(),
                norm_buf,
                D);
            for (std::uint32_t c = 0; c < D; ++c) {
                cand_mean[c] += norm_buf[c];
            }
        }
        const float inv_cand = 1.0F / static_cast<float>(cand_end - cand_start);
        for (std::uint32_t c = 0; c < D; ++c) {
            cand_mean[c] *= inv_cand;
        }

        float score = score_b_[0];
        for (std::uint32_t c = 0; c < D; ++c) {
            score += proj_buf[c] * score_w_[c] + cand_mean[c] * score_w_[D + c];
        }

        cached.generation = generation_;
        cached.context.assign(ctx_tail.data(), ctx_tail.size());
        cached.candidate.assign(candidate_surface.data(), candidate_surface.size());
        cached.score = score;
        return score;
    } catch (...) {
        return 0.0F;
    }
}

}  // namespace commonime
