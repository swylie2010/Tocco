/**
 * EuclideanRhythm provides Bjorklund's algorithm for generating Euclidean rhythms E(k, n).
 */
#pragma once
#include <vector>
#include <algorithm>
#include <numeric>

namespace MusiqueBox {

/**
 * Generate Euclidean rhythm binary sequence of length n with k pulses.
 * E(3,8) produces tresillo: [1, 0, 0, 1, 0, 0, 1, 0].
 */
inline std::vector<int> generateEuclideanRhythm(int k, int n, int rotation = 0) {
    if (n <= 0) return {};
    if (k <= 0) return std::vector<int>(n, 0);
    if (k >= n) return std::vector<int>(n, 1);

    std::vector<std::vector<int>> mainSeqs(k, std::vector<int>{1});
    std::vector<std::vector<int>> remSeqs(n - k, std::vector<int>{0});

    while (remSeqs.size() > 1) {
        size_t count1 = mainSeqs.size();
        size_t count2 = remSeqs.size();
        size_t minCount = (std::min)(count1, count2);

        std::vector<std::vector<int>> newMain;
        newMain.reserve(minCount);
        for (size_t i = 0; i < minCount; ++i) {
            std::vector<int> combined = mainSeqs[i];
            combined.insert(combined.end(), remSeqs[i].begin(), remSeqs[i].end());
            newMain.push_back(combined);
        }

        std::vector<std::vector<int>> newRem;
        if (count1 > count2) {
            for (size_t i = minCount; i < count1; ++i) {
                newRem.push_back(mainSeqs[i]);
            }
        } else if (count2 > count1) {
            for (size_t i = minCount; i < count2; ++i) {
                newRem.push_back(remSeqs[i]);
            }
        }

        mainSeqs = std::move(newMain);
        remSeqs = std::move(newRem);
    }

    std::vector<int> result;
    for (const auto& seq : mainSeqs) {
        result.insert(result.end(), seq.begin(), seq.end());
    }
    for (const auto& seq : remSeqs) {
        result.insert(result.end(), seq.begin(), seq.end());
    }

    if (rotation != 0 && !result.empty()) {
        int rot = ((rotation % static_cast<int>(result.size())) + static_cast<int>(result.size())) % static_cast<int>(result.size());
        std::rotate(result.begin(), result.begin() + rot, result.end());
    }

    return result;
}

} // namespace MusiqueBox
