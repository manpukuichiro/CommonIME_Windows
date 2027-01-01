#include "ConversionSession.h"
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>

using namespace commonime;
std::wstring Wide(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}
std::string Utf8(std::wstring_view w) {
    if (w.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}
std::vector<std::byte> Read(const char* path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) throw std::runtime_error(path);
    std::vector<std::byte> b(static_cast<size_t>(in.tellg()));
    in.seekg(0); in.read(reinterpret_cast<char*>(b.data()), b.size()); return b;
}
struct Case { std::string group; std::wstring reading, context, expected; };
void Open(ConversionSession& session, const Case& c, KanaKanjiConverter& converter, CandidateLearning& learning, bool idle) {
#ifndef BASELINE
    learning.Refresh();
#endif
    auto ordinary = converter.Convert(c.reading, c.context);
#ifndef BASELINE
    learning.ReorderCached(c.reading, ordinary, c.context);
#endif
    auto page = ordinary;
    if (page.size() > 8) page.resize(8);
    const bool ready = idle && c.reading.size() >= 3 && c.reading.size() <= 24;
    if (ready) {
        page = converter.Suggest(c.reading, ordinary, {}, false, c.context);
#ifndef BASELINE
        learning.ReorderCached(c.reading, page, c.context);
#endif
        if (page.size() > 8) page.resize(8);
    }
    const auto preferred = page.empty() ? std::wstring{} : page.front().text;
    if (!ready) page.clear();
    if (!session.BeginFromPreview(c.reading, converter, &learning, c.context, preferred, page))
        throw std::runtime_error("BeginFromPreview failed");
}
int Rank(const ConversionSession& s, std::wstring_view expected) {
    const auto& candidates = s.ActiveCandidates();
    const auto found = std::ranges::find(candidates, expected, &ConversionCandidate::text);
    return found == candidates.end() ? 0 : static_cast<int>(found - candidates.begin()) + 1;
}
int main(int argc, char** argv) {
    if (argc != 4) return 2;
    auto dict = Read("assets/commonime-unidic.bin"), lm = Read("assets/commonime-language-model.bin"),
         linear = Read("assets/commonime-reranker.bin"), neural = Read("assets/commonime-neural-reranker.bin");
    KanaKanjiConverter converter(dict);
    if (!converter.IsReady() || !converter.ResetLanguageModel(lm) || !converter.ResetReranker(linear) || !converter.ResetNeuralReranker(neural)) return 3;
    std::ifstream input(argv[1]);
    std::ofstream output(argv[2]);
    const std::filesystem::path store = argv[3];
    if (std::filesystem::exists(store)) throw std::runtime_error("Use a fresh learning directory");
    std::filesystem::create_directories(store);
    output << "group\treading\tcontext\texpected\tmode\tphase\trank\tmedian_ms\tp95_ms\tfirst\n";
    std::string line;
    int id = 0;
    while (std::getline(input, line)) {
        std::istringstream row(line); std::string g, r, c, e;
        std::getline(row,g,'\t'); std::getline(row,r,'\t'); std::getline(row,c,'\t'); std::getline(row,e,'\t');
        if (g.empty() || e.empty()) continue;
        const Case item{g, Wide(r), Wide(c), Wide(e)};
        for (bool idle : {false, true}) {
            const auto key = std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(++id);
            CandidateLearning learning(store / (key + L".bin"), L"Local\\CommonIME.Measure." + key);
            for (int phase = 0; phase < 2; ++phase) {
                ConversionSession session;
                Open(session, item, converter, learning, idle); // warmup
                std::vector<double> times;
                for (int n = 0; n < 15; ++n) {
                    const auto start = std::chrono::steady_clock::now();
                    Open(session, item, converter, learning, idle);
                    times.push_back(std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-start).count());
                }
                std::ranges::sort(times);
                const int rank = Rank(session, item.expected);
                output << g << '\t' << r << '\t' << c << '\t' << e << '\t' << (idle ? "idle" : "immediate")
                       << '\t' << phase << '\t' << rank << '\t' << times[7] << '\t' << times[14]
                       << '\t' << Utf8(session.DisplayText()) << '\n';
                if (phase == 0 && rank > 1) {
                    for (int n = 1; n < rank; ++n) session.SelectCandidate(1);
                    if (session.DisplayText() != item.expected || !session.LearnSelectedCandidates()) return 4;
                }
            }
        }
    }
    // Deliberate tail-only alternate choices: evaluate context recording, not language accuracy.
    std::ofstream tail(std::filesystem::path(argv[2]).replace_extension("tail.tsv"));
    tail << "reading\tchosen\tcontext_count\tglobal_count\treplay_rank\n";
    for (const auto reading : {L"ぎたーをひく", L"じしょをひく", L"しゃしんをとる", L"びょうきをなおす", L"ほんをよむ", L"えきにいく"}) {
        const auto key = std::to_wstring(GetCurrentProcessId()) + L".tail." + std::to_wstring(++id);
        CandidateLearning learning(store / (key + L".bin"), L"Local\\CommonIME.Measure." + key);
        ConversionSession s;
        if (!s.Begin(reading, converter, &learning) || s.SegmentCount() != 2) return 5;
        const auto context = s.ActiveCandidates().at(s.SelectedCandidateIndex()).text;
        s.MoveActiveSegment(1);
        if (s.ActiveCandidates().size() < 2) return 6;
        s.SelectCandidate(1);
        const auto expected = s.ActiveCandidates().at(s.SelectedCandidateIndex()).text;
        const auto tail_reading = std::wstring(s.ActiveReading());
        if (!s.LearnSelectedCandidates()) return 7;
        s.Begin(reading, converter, &learning); s.MoveActiveSegment(1);
        tail << Utf8(reading) << '\t' << Utf8(expected) << '\t' << learning.LearnedCount(tail_reading, expected, context)
             << '\t' << learning.LearnedCount(tail_reading, expected) << '\t' << Rank(s, expected) << '\n';
    }
}
