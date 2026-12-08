#pragma once
#include <algorithm>
#include <cmath>
namespace veyra::engine {
class AmeFgPolicy {
    unsigned fullRatePairs_{};
public:
    struct Choice { bool bypass; unsigned multiplier; };
    Choice update(double content,double target,unsigned ceiling,bool boundary) {
        if(boundary)fullRatePairs_=0;
        if(!(content>0 && target>0 && ceiling>=2 && std::isfinite(content) && std::isfinite(target))){
            fullRatePairs_=0;return {false,ceiling};
        }
        // Let confirmed new pictures fill the screen themselves. A 119.88/120
        // mismatch is one rate family. Exit immediately when content slows down.
        if(content>=target*0.995) fullRatePairs_=std::min(8u,fullRatePairs_+1);
        else fullRatePairs_=0;
        const double ratio=std::clamp(target/content-0.005,1.0,double(ceiling));
        return {fullRatePairs_>=8,std::clamp(static_cast<unsigned>(std::ceil(ratio)),2u,ceiling)};
    }
};
}
