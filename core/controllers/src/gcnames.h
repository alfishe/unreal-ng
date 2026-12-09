#pragma once

/// @file gcnames.h
/// @brief The ids of `gc:` devices (architecture.md §5): pads only GameController sees, on macOS next to IOHID
/// (iohidbackend.cpp) and on iOS for every pad (gcbackend.cpp). Both name them the same way, so a profile or an alias
/// written for `gc:dualsense-wireless-controller#1` on a Mac means the same pad on an iPad. Pure, tested on every OS.

#include <cctype>
#include <functional>
#include <string>

namespace controllers
{

/// `<vendor name>` in lower case, every run of other characters one '-'; "pad" when nothing is left
inline std::string GcSlug(const std::string& vendorName)
{
    std::string slug;
    for (unsigned char c : vendorName)
    {
        if (std::isalnum(c))
            slug.push_back(static_cast<char>(std::tolower(c)));
        else if (!slug.empty() && slug.back() != '-')
            slug.push_back('-');
    }
    while (!slug.empty() && slug.back() == '-')
        slug.pop_back();
    return slug.empty() ? "pad" : slug;
}

/// `gc:<slug>#<n>` with the first n from 1 that @p taken does not hold
inline std::string GcDeviceId(const std::string& vendorName, const std::function<bool(const std::string&)>& taken)
{
    const std::string base = "gc:" + GcSlug(vendorName) + "#";
    std::string id;
    for (int n = 1; id.empty() || taken(id); ++n)
        id = base + std::to_string(n);
    return id;
}

}  // namespace controllers
