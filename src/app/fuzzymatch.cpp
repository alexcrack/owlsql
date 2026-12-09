// SPDX-License-Identifier: GPL-3.0-or-later
#include "fuzzymatch.h"

#include <QString>

#include <algorithm>
#include <limits>
#include <vector>

namespace owl::app {

namespace {

constexpr int Match = 1;
constexpr int WordStart = 8;
constexpr int Adjacent = 8;
constexpr int FirstCharacter = 4; // the title starts with the first typed character
constexpr int GapCost = 1; // per skipped character between two matches
constexpr int MaxGapCost = 5;
constexpr int LeadingGapCost = 1; // per character before the first match
constexpr int MaxLeadingGapCost = 3;
constexpr int None = std::numeric_limits<int>::min() / 2;

// The first character of a word: after a separator, or an upper-case letter after a lower-case
// one ("toggleSidebar").
bool isWordStart(QStringView text, qsizetype i)
{
    if (i == 0)
        return true;
    const QChar previous = text.at(i - 1);
    const QChar current = text.at(i);
    if (!previous.isLetterOrNumber())
        return current.isLetterOrNumber();
    return previous.isLower() && current.isUpper();
}

} // namespace

std::optional<FuzzyMatch> fuzzyMatch(QStringView pattern, QStringView text)
{
    QString needle;
    needle.reserve(pattern.size());
    for (const QChar c : pattern) {
        if (!c.isSpace())
            needle.append(c.toCaseFolded());
    }
    if (needle.isEmpty())
        return FuzzyMatch{};
    const qsizetype n = needle.size();
    const qsizetype m = text.size();
    if (n > m)
        return std::nullopt;

    // best[i][j]: the best score with needle[i] matched at text[j]; from[i][j]: where needle[i-1]
    // matched on that path. Titles are short, so O(n·m²) is fine.
    const auto at = [m](qsizetype i, qsizetype j) {
        return (i * m) + j;
    };
    std::vector<int> best(static_cast<size_t>(n * m), None);
    std::vector<qsizetype> from(static_cast<size_t>(n * m), -1);
    QString folded;
    folded.reserve(m);
    for (const QChar c : text)
        folded.append(c.toCaseFolded());

    for (qsizetype j = 0; j < m; ++j) {
        if (folded.at(j) != needle.at(0))
            continue;
        int score = Match + (isWordStart(text, j) ? WordStart : 0) + (j == 0 ? FirstCharacter : 0);
        score -= static_cast<int>(std::min<qsizetype>(j * LeadingGapCost, MaxLeadingGapCost));
        best[static_cast<size_t>(at(0, j))] = score;
    }
    for (qsizetype i = 1; i < n; ++i) {
        for (qsizetype j = i; j < m; ++j) {
            if (folded.at(j) != needle.at(i))
                continue;
            const int here = Match + (isWordStart(text, j) ? WordStart : 0);
            int top = None;
            qsizetype source = -1;
            for (qsizetype k = i - 1; k < j; ++k) {
                const int previous = best[static_cast<size_t>(at(i - 1, k))];
                if (previous == None)
                    continue;
                const int gap = static_cast<int>(j - k - 1);
                const int score = previous + here
                    + (gap == 0 ? Adjacent : -std::min(gap * GapCost, MaxGapCost));
                if (score > top) {
                    top = score;
                    source = k;
                }
            }
            best[static_cast<size_t>(at(i, j))] = top;
            from[static_cast<size_t>(at(i, j))] = source;
        }
    }

    int top = None;
    qsizetype end = -1;
    for (qsizetype j = n - 1; j < m; ++j) {
        if (const int score = best[static_cast<size_t>(at(n - 1, j))]; score > top) {
            top = score;
            end = j;
        }
    }
    if (end < 0)
        return std::nullopt;
    FuzzyMatch match;
    match.score = top;
    match.positions.resize(n);
    qsizetype j = end;
    for (qsizetype i = n - 1; i >= 0; --i) {
        match.positions[i] = static_cast<int>(j);
        j = from[static_cast<size_t>(at(i, j))];
    }
    return match;
}

} // namespace owl::app
