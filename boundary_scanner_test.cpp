#include "../src/BoundaryScanner.hpp"
#include <cassert>
#include <iostream>
#include <vector>

int main() {
    using namespace fwc;
    std::vector<BoundarySample> good = {
        {-3, false, false}, {-2, true, false}, {-1, true, false},
        {0, true, false}, {1, true, false}, {2, false, false}
    };
    auto result = analyzeBoundarySamples(good, false);
    assert(result.hasAccepted);
    assert(result.contiguous);
    assert(result.lowerBracketed && result.upperBracketed);
    assert(result.acceptedFrames == 4);
    assert(result.minAccepted == -2 && result.maxAccepted == 1);
    assert(result.lowerTight && result.upperTight);

    std::vector<BoundarySample> partial = {{-1, true, false}, {0, true, false}};
    auto partialResult = analyzeBoundarySamples(partial, false);
    assert(partialResult.hasAccepted && partialResult.contiguous);
    assert(!partialResult.lowerBracketed && !partialResult.upperBracketed);

    std::vector<BoundarySample> gap = {
        {-2, false, false}, {-1, true, false}, {0, false, false},
        {1, true, false}, {2, false, false}
    };
    assert(!analyzeBoundarySamples(gap, false).contiguous);

    std::vector<BoundarySample> sparse = {
        {-6, false, false}, {-2, true, false}, {1, true, false}, {5, false, false}
    };
    auto sparseResult = analyzeBoundarySamples(sparse, false);
    assert(sparseResult.hasNextLowerProbe && sparseResult.nextLowerProbe == -4);
    assert(sparseResult.hasNextUpperProbe && sparseResult.nextUpperProbe == 3);
    assert(!sparseResult.lowerTight && !sparseResult.upperTight);

    std::vector<BoundarySample> conflict = {{0, true, false}, {0, false, false}};
    assert(analyzeBoundarySamples(conflict, false).inconsistent);

    std::cout << "BoundaryScanner tests passed\n";
}
