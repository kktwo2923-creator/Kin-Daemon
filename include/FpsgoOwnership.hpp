#pragma once
#include <string>

namespace kin {
class FpsgoOwnership {
public:
    template<class Read, class Write>
    bool update(bool requested, Read read, Write write) {
        if (!requested) {
            engaged_ = false;
            if (original_.empty()) return false;
            const auto live = read();
            if (live.empty()) return false;  // try again on the next normal tick
            if (live != "1") { original_.clear(); return false; }
            if (!write(original_)) return false;
            const auto after = read();
            if (after.empty() || after == "1") return false;
            const bool restored = after == original_;
            original_.clear();
            return restored;
        }
        if (engaged_) return false;  // one claim per game window, don't reclaim behind the ROM
        const auto live = read();
        if (!original_.empty() && (live.empty() || live == "1")) {
            engaged_ = true;  // old restore is pending or the node is still ours
            return false;
        }
        original_.clear();
        if (live == "1") { engaged_ = true; return false; } // never restore another owner's 1
        if (live != "0" && live != "2") return false;
        if (!write("1")) return false;
        engaged_ = true;
        const auto after = read();
        if (after.empty() || after == "1") original_ = live;
        return after == "1";
    }
private:
    bool engaged_ = false;
    std::string original_;
};
}  // namespace kin
