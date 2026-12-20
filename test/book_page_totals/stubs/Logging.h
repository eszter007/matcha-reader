#pragma once

template <typename... Args>
void logNothing(const Args&...) {}

#define LOG_DBG(...) logNothing(__VA_ARGS__)
#define LOG_ERR(...) logNothing(__VA_ARGS__)
