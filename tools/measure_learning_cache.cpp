#include "CandidateLearning.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <vector>

// Isolated synthetic benchmark: no dictionary, UI, or real user learning file.
int main() {
    using namespace commonime;
    const auto directory = std::filesystem::temp_directory_path() /
        (L"CommonIME-CacheBench-" + std::to_wstring(GetCurrentProcessId()) +
         L"-" + std::to_wstring(GetTickCount64()));
    const auto path = directory / L"learning.bin";
    CandidateLearning learning{path, L"Local\\" + directory.filename().wstring()};
    std::vector<LearnedCandidate> entries;
    for (int i = 0; i < 1000; ++i) {
        entries.push_back({L"reading" + std::to_wstring(i), L"text" + std::to_wstring(i), {}});
    }
    if (!learning.Learn(entries) || !learning.Refresh()) return 1;
    std::vector<ConversionCandidate> source;
    for (int i = 0; i < 24; ++i) {
        ConversionCandidate candidate;
        candidate.text = L"text" + std::to_wstring(i);
        source.push_back(std::move(candidate));
    }
    std::vector<double> reload_times, cached_times;
    for (int i = -10; i < 500; ++i) {
        // Alternate order to reduce systematic timing bias.
        for (int j = 0; j < 2; ++j) {
            const bool cached = (i + j) % 2 == 0;
            auto candidates = source;
            const auto start = std::chrono::steady_clock::now();
            if (cached) learning.ReorderCached(L"reading23", candidates);
            else learning.Reorder(L"reading23", candidates);
            const double us = std::chrono::duration<double, std::micro>(
                std::chrono::steady_clock::now() - start).count();
            if (candidates.front().text != L"text23") return 2;
            if (i >= 0) (cached ? cached_times : reload_times).push_back(us);
        }
    }
    std::ranges::sort(reload_times);
    std::ranges::sort(cached_times);
    std::cout << "entries=1000 candidates=24 samples=500\n"
              << "reload_median_us=" << reload_times[250] << '\n'
              << "cached_median_us=" << cached_times[250] << '\n';
    std::filesystem::remove(path);
    std::filesystem::remove(directory);
}
