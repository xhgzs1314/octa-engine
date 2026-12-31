#include "security/sealed.h"

namespace octa::security {

bool DecoyField::init(u32 count, u32 low, u32 high)
{
    if (count == 0 || high < low) return false;
    low_ = low;
    high_ = high;
    seed_ = Entropy::mix();
    entries_.resize(count);
    refresh();
    for (Entry &e : entries_) e.original = e.value;
    return true;
}

void DecoyField::refresh()
{
    u64 rng = seed_;
    const u32 span = high_ - low_ + 1;
    for (Entry &e : entries_) {
        const u32 v = low_ + static_cast<u32>(splitmix64(rng) % span);
        e.value = v;
        e.mirror = v ^ 0x5a5a5a5au;  // 异址、异值镜像，避免一眼识别
    }
}

bool DecoyField::check_tamper(u32 &touched_index) const
{
    touched_index = 0;
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        const Entry &e = entries_[i];
        if ((e.value ^ 0x5a5a5a5au) != e.mirror || e.value != e.original) {
            touched_index = static_cast<u32>(i);
            return true;
        }
    }
    return false;
}

u32 DecoyField::value(u32 index) const
{
    return index < entries_.size() ? entries_[index].value : 0;
}

u32 DecoyField::count() const { return static_cast<u32>(entries_.size()); }

const void *DecoyField::address_of(u32 index) const
{
    return index < entries_.size() ? static_cast<const void *>(&entries_[index].value)
                                   : nullptr;
}

}  // namespace octa::security
