#pragma once
#include <cstdlib>
#include <cmath>

// One policy for connected-order pruning and final order scoring. Units are
// index row visits. Pressure is a penalty, not a promise of a spill operator.
namespace ScaleCost {
inline double setting(const char* key, double fallback, double lo, double hi) {
  const char* s = std::getenv(key);
  if (!s || !*s) return fallback;
  char* end = nullptr;
  double v = std::strtod(s, &end);
  return !*end && v >= lo && v <= hi ? v : fallback;
}
struct Model {
  bool on = setting("SE_TOP1",0,0,1)==1;
  double cache = setting("SE_LLC_MB",12,1,65536)*1048576;
  double budget = setting("SE_BUDGET_MB",1024,1,16777216)*1048576;
  double workers = setting("SE_WORKERS",1,1,4096);
  double partitions = setting("SE_PARTITIONS",1,1,65536);
  double active() const { return workers < partitions ? workers : partitions; }
  double miss(double bytes) const { return bytes / (cache + bytes); }
  double step(double table, double probes, double read, double out) const {
    if (!on || table <= 1 || !std::isfinite(read+out+probes)) return read + probes;
    // Fan-out from grid statistics already includes NDV. Do not apply
    // selectivity twice. Charge random probes and stream materialisation.
    double bytes = 32*table*active()/partitions;
    double live = 32*out*active()/partitions;
    double excess = live > budget ? (live-budget)/32 : 0;
    return read + probes*(1 + miss(bytes)) + 0.125*out*miss(live) + 4*excess;
  }
  bool walk(double rows, double seen, double entries, double slotBytes) const {
    if (!on) return (rows+seen)*150 >= entries;
    double slots = 1024;
    while (slots < 2*rows) slots *= 2;
    double build = slots*slotBytes + rows*4;
    if (build*active() > budget) return false;
    double random = 50 + 100*miss(entries*32*active());
    double sequential = entries*(1 + 0.25*miss(build*active())) + rows*2;
    return (rows+seen)*random >= sequential;
  }
};
inline const Model& model() { static const Model m; return m; }
}
