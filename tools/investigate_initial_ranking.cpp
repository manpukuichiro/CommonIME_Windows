// Read-only ranking probe. Run from the repository root, with a UTF-8 TSV
// (id, reading, target) argument. No CandidateLearning or user profile access.
#include <Windows.h>
#include "KanaKanjiConverter.h"
#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
using namespace commonime;
static std::vector<std::byte> Read(const char* path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error(path);
    std::vector<std::byte> bytes(static_cast<size_t>(f.tellg()));
    f.seekg(0); f.read(reinterpret_cast<char*>(bytes.data()), bytes.size());
    if (!f) throw std::runtime_error("short read");
    return bytes;
}
static std::wstring Wide(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (!n) throw std::runtime_error("invalid UTF-8");
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n); return w;
}
static std::string Utf(std::wstring_view w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr); return s;
}
int main(int argc, char** argv) try {
    if (argc != 2) return 2;
    auto d = Read("assets/commonime-unidic.bin"), l = Read("assets/commonime-language-model.bin"),
         r = Read("assets/commonime-reranker.bin"), n = Read("assets/commonime-neural-reranker.bin");
    KanaKanjiConverter full{d}, linear{d}, no_lm{d};
    if (!full.ResetLanguageModel(l) || !full.ResetReranker(r) || !full.ResetNeuralReranker(n) ||
        !linear.ResetLanguageModel(l) || !linear.ResetReranker(r) || !no_lm.ResetReranker(r)) return 3;
    std::ifstream cases(argv[1]); if (!cases) return 4;
    std::cout << "id\treading\ttarget\tmode\trank\tsurface\tscore\tword\tconnection\tgrammar\tlm\tsemantic\tstructure\tflags\n";
    std::string line;
    while (std::getline(cases, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream row(line); std::string id, reading, target;
        if (!std::getline(row, id, '\t') || !std::getline(row, reading, '\t') || !std::getline(row, target)) return 5;
        auto y = Wide(reading);
        for (const std::string mode : {"current", "beam48", "linear", "no_lm", "pool48", "suggest"}) {
            auto& c = mode == "linear" ? linear : mode == "no_lm" ? no_lm : full;
            auto v = c.Convert(y, {}, mode == "pool48" ? 48 : 24, mode == "beam48" ? 48 : 32);
            if (mode == "suggest") v = c.Suggest(y, std::move(v));
            for (size_t i = 0; i < v.size(); ++i) {
                const auto& a = v[i];
                std::cout << id << '\t' << reading << '\t' << target << '\t' << mode << '\t' << i + 1
                          << '\t' << Utf(a.text) << '\t' << a.score;
                for (auto value : a.reranker_features) std::cout << '\t' << value;
                std::cout << '\t' << a.ui_flags << '\n';
            }
        }
    }
    return 0;
} catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
