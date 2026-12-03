#pragma once
#include <string>

// Keep the user's 1080p target, with a bounded 720p fallback after sustained
// missed frame budgets. Exclude loading/compilation spikes; never oscillate.
class RenderQuality {
    bool automatic_=true;
    unsigned width_=1920,samples_=0,slow_=0;
public:
    void configure(const std::string& mode) {
        automatic_=mode!="1080" && mode!="720";
        width_=mode=="720" ? 1280 : 1920;
        samples_=slow_=0;
    }
    unsigned width() const { return width_; }
    unsigned height() const { return width_==1920 ? 1080 : 720; }
    bool observe(double milliseconds,bool gameplay,bool loading=false) {
        if (!automatic_ || width_==1280 || !gameplay || loading || milliseconds<=0) return false;
        ++samples_; if (milliseconds>35.5) ++slow_;
        if (samples_<30) return false;
        const bool fallback=slow_>=24;
        samples_=slow_=0;
        if (fallback) width_=1280;
        return fallback;
    }
};
