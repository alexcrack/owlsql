// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QStringView>

#include <optional>

namespace owl::app {

// A fuzzy match of typed text in a title (decision 220): the typed characters in order, case
// ignored, not necessarily adjacent. "tbp" matches "Toggle Bottom Panel".
struct FuzzyMatch
{
    // Higher is better: matches at word starts and runs of adjacent characters count most,
    // skipped characters cost a little.
    int score = 0;
    // Where each typed character matched in the title (for highlighting).
    QList<int> positions;
};

// The best match of `pattern` in `text`, or nothing when the characters aren't all there in
// order. An empty pattern matches with score 0. Spaces in the pattern are ignored.
std::optional<FuzzyMatch> fuzzyMatch(QStringView pattern, QStringView text);

} // namespace owl::app
