#pragma once

#include <atomic>

namespace mongo {

// Tunable query settings; MongoDB declares them in query_knobs.idl and changes them with
// setParameter.

// A read query yields its locks after this many work() calls...
inline std::atomic<int> internalQueryExecYieldIterations{1000};

// ...or after running this long, whichever comes first.
inline std::atomic<int> internalQueryExecYieldPeriodMS{10};

} // namespace mongo
