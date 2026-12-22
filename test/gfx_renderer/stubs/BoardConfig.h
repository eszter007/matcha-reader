#pragma once

namespace BoardConfig {
struct ViewableInsets {
  int top = 0, right = 0, bottom = 0, left = 0;
};
struct Profile {
  ViewableInsets viewableInsets;
};
inline constexpr Profile ACTIVE{};
}  // namespace BoardConfig
