/**
 * @file llstartspan.h
 * @brief Startup trace for libraries that cannot call newview (research/413)
 *
 * Header only. Logs the milliseconds of one step under the "StartTrace" tag,
 * next to plus::loginfast::startMark lines (those give time since process
 * start; this gives the length of the step). Startup only: one call per step.
 */
#ifndef LL_LLSTARTSPAN_H
#define LL_LLSTARTSPAN_H

#include "llerror.h"
#include "llstring.h"
#include "lltimer.h"

class LLStartSpan
{
public:
    // Logs "<what>: N ms" and restarts the span.
    void done(const char* what)
    {
        const F64 ms = (LLTimer::getTotalSeconds() - mStart) * 1000.0;
        LL_INFOS("StartTrace") << llformat("  %-54s %8.1f ms (step)", what, ms) << LL_ENDL;
        mStart = LLTimer::getTotalSeconds();
    }

private:
    F64 mStart = LLTimer::getTotalSeconds();
};

#endif
