#ifndef MtkBuildDiag_hpp
#define MtkBuildDiag_hpp

#include <IOKit/IOService.h>

/*
 * Debug/Release diagnostic gating helpers.
 *
 * MTK_DIAG is defined for the Debug variant only (tools/build.sh ... debug).
 * Release builds drop diagnostic IORegistry properties (the helper becomes a
 * no-op so callers and their string literals are optimized away) while Debug
 * builds keep the full diagnostic surface.
 */
#ifndef MTK_BUILD_VARIANT
#ifdef MTK_DIAG
#define MTK_BUILD_VARIANT "debug"
#else
#define MTK_BUILD_VARIANT "release"
#endif
#endif

template <typename Obj, typename... Args>
static inline bool mtkDiagSetProp(Obj *obj, const char *key, Args... args)
{
#ifdef MTK_DIAG
    return obj->setProperty(key, args...);
#else
    (void)obj;
    (void)key;
    (void)sizeof...(Args);
    return true;
#endif
}

#endif /* MtkBuildDiag_hpp */
