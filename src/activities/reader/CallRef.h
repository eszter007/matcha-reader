#pragma once

// A callable passed by reference as a context and function pair, so the code that calls it is compiled
// once for all callers. The callable must outlive the call it is passed to.
template <typename Result>
class CallRef {
 public:
  template <typename F>
  explicit CallRef(const F& callable)
      : ctx(&callable), fn([](const void* c) -> Result { return (*static_cast<const F*>(c))(); }) {}
  Result operator()() const { return fn(ctx); }

 private:
  const void* ctx;
  Result (*fn)(const void*);
};
