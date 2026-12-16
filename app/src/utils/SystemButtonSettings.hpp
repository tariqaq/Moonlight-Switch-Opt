#pragma once

#include <borealis.hpp>
#include <string>
#include <vector>

inline std::vector<std::string> systemButtonOptions()
{
    using namespace brls::literals;
    return { "hints/off"_i18n, "settings/buttons/screenshot"_i18n, "settings/buttons/home"_i18n };
}
