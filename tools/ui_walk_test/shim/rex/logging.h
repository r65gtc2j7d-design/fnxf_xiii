// tools/ui_walk_test: no log
#pragma once
template <class... A> inline void NoLog(const char *, const A &...) {}
#define REXLOG_INFO(...) NoLog(__VA_ARGS__)
