#pragma once

#include <algorithm>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace fwc {

struct BoundarySample {
    int offsetFrames = 0;
    bool accepted = false;
    bool player2 = false;
};

struct BoundaryResult {
    bool hasAccepted = false;
    bool contiguous = false;
    bool lowerBracketed = false;
    bool upperBracketed = false;
    bool lowerTight = false;
    bool upperTight = false;
    bool hasNextLowerProbe = false;
    bool hasNextUpperProbe = false;
    int nextLowerProbe = 0;
    int nextUpperProbe = 0;
    bool inconsistent = false;
    int minAccepted = 0;
    int maxAccepted = 0;
    int nearestRejectedBelow = 0;
    int nearestRejectedAbove = 0;
    int acceptedFrames = 0;
};

// Analyze measured trial outcomes around a target input frame. This does not
// invent outcomes: the CSV must explicitly label each trial accepted/rejected.
inline BoundaryResult analyzeBoundarySamples(std::vector<BoundarySample> const& samples, bool player2) {
    BoundaryResult result;
    std::map<int, int> outcomes; // -1 rejected, 1 accepted, 0 contradictory

    for (auto const& sample : samples) {
        if (sample.player2 != player2) continue;
        auto [it, inserted] = outcomes.emplace(sample.offsetFrames, sample.accepted ? 1 : -1);
        if (!inserted && it->second != (sample.accepted ? 1 : -1)) it->second = 0;
    }

    for (auto const& [offset, outcome] : outcomes) {
        if (outcome == 0) result.inconsistent = true;
        if (outcome == 1) {
            if (!result.hasAccepted) result.minAccepted = result.maxAccepted = offset;
            else {
                result.minAccepted = std::min(result.minAccepted, offset);
                result.maxAccepted = std::max(result.maxAccepted, offset);
            }
            result.hasAccepted = true;
        }
    }

    if (!result.hasAccepted || result.inconsistent) return result;

    result.acceptedFrames = result.maxAccepted - result.minAccepted + 1;
    result.contiguous = true;
    for (int frame = result.minAccepted; frame <= result.maxAccepted; ++frame) {
        auto it = outcomes.find(frame);
        if (it == outcomes.end() || it->second != 1) {
            result.contiguous = false;
            break;
        }
    }

    for (auto const& [offset, outcome] : outcomes) {
        if (outcome != -1) continue;
        if (offset < result.minAccepted &&
            (!result.lowerBracketed || offset > result.nearestRejectedBelow)) {
            result.lowerBracketed = true;
            result.nearestRejectedBelow = offset;
        }
        if (offset > result.maxAccepted &&
            (!result.upperBracketed || offset < result.nearestRejectedAbove)) {
            result.upperBracketed = true;
            result.nearestRejectedAbove = offset;
        }
    }
    result.lowerTight = result.lowerBracketed && result.nearestRejectedBelow == result.minAccepted - 1;
    result.upperTight = result.upperBracketed && result.nearestRejectedAbove == result.maxAccepted + 1;
    if (result.lowerBracketed && !result.lowerTight &&
        result.minAccepted - result.nearestRejectedBelow > 1) {
        result.hasNextLowerProbe = true;
        result.nextLowerProbe = result.nearestRejectedBelow +
            (result.minAccepted - result.nearestRejectedBelow) / 2;
    }
    if (result.upperBracketed && !result.upperTight &&
        result.nearestRejectedAbove - result.maxAccepted > 1) {
        result.hasNextUpperProbe = true;
        result.nextUpperProbe = result.maxAccepted +
            (result.nearestRejectedAbove - result.maxAccepted) / 2;
    }
    return result;
}

inline std::string formatBoundaryResult(BoundaryResult const& r, char const* playerLabel) {
    std::ostringstream out;
    out << playerLabel << "\n";
    if (r.inconsistent) {
        out << "INCONSISTENT: same offset has both accepted and rejected trials.\n\n";
        return out.str();
    }
    if (!r.hasAccepted) {
        out << "No accepted trials recorded.\n\n";
        return out.str();
    }
    out << "Accepted offsets: " << r.minAccepted << " to " << r.maxAccepted << " frames\n";
    out << "Observed accepted-frame count: " << r.acceptedFrames << "\n";
    out << "Contiguous accepted range: " << (r.contiguous ? "yes" : "NO - missing/rejected offsets") << "\n";
    out << "Lower boundary: ";
    if (r.lowerBracketed) {
        out << "between " << r.nearestRejectedBelow << " (rejected) and " << r.minAccepted << " (accepted)";
        if (r.lowerTight) out << " [adjacent/exact]";
        out << "\n";
        if (r.hasNextLowerProbe) out << "  Next lower probe: " << r.nextLowerProbe << " frames\n";
    } else out << "not bracketed - add a rejected trial below the accepted range\n";
    out << "Upper boundary: ";
    if (r.upperBracketed) {
        out << "between " << r.maxAccepted << " (accepted) and " << r.nearestRejectedAbove << " (rejected)";
        if (r.upperTight) out << " [adjacent/exact]";
        out << "\n";
        if (r.hasNextUpperProbe) out << "  Next upper probe: " << r.nextUpperProbe << " frames\n";
    } else out << "not bracketed - add a rejected trial above the accepted range\n";
    if (r.contiguous && r.lowerTight && r.upperTight)
        out << "\nRESULT: measured discrete window = " << r.acceptedFrames << " frames\n\n";
    else
        out << "\nRESULT: partial measurement; follow the suggested probes and collect missing boundary trials.\n\n";
    return out.str();
}

} // namespace fwc
