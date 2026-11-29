#ifndef DECOMP_H
#define DECOMP_H

#ifdef __MWERKS__
#define FORCE_LOCAL_INLINE _Pragma("push") _Pragma("force_active on") inline
#define END_FORCE_LOCAL_INLINE _Pragma("pop")
#else
// MSVC X360 has no `force_active` pragma; this MWCC matching hint expands to
// nothing on the real target compiler (inline-ness is decided by /Ob2).
#define FORCE_LOCAL_INLINE
#define END_FORCE_LOCAL_INLINE
#endif

// CPP_INLINE: a member DEFINED `inline` in its .cpp (the retail compilers' codegen
// for that TU depends on it: MWCC's `#pragma force_active on` + inline keeps an
// out-of-line weak copy; MSVC inlines it locally) while its header declares it
// non-inline and other TUs call it. C++ requires an inline function to be defined
// in every TU that uses it, so for any other compiler this is ill-formed: clang
// at -O0 happened to emit the out-of-line copy (the defining TU's own call was
// not inlined), but at -O2 every local use inlines, no copy is emitted and
// rb3-app's link fails with the callers' references undefined (13 symbols,
// 2026-11-29). Native gets an ordinary external definition; every other build
// keeps the retail `inline`, so the match build's tokens are unchanged.
#ifdef HX_NATIVE
#define CPP_INLINE
#else
#define CPP_INLINE inline
#endif

#ifdef VERSION_SZBE69_B8
#define UNPOOL_DATA _Pragma("push") _Pragma("pool_data off")
#define END_UNPOOL_DATA _Pragma("pop")
#else
#define UNPOOL_DATA
#define END_UNPOOL_DATA
#endif

/**
 * https://github.com/kiwi515/ogws/blob/master/include/decomp.h
 * Codewarrior tricks for matching decomp
 * (Macros generate prototypes to satisfy -requireprotos)
 */

#define __CONCAT(x, y) x##y
#define CONCAT(x, y) __CONCAT(x, y)

// Compile without matching hacks.
#if defined(NON_MATCHING) || !defined(__MWERKS__)
#define DECOMP_FORCEACTIVE(module, ...)
#define DECOMP_FORCELITERAL(module, ...)
#define DECOMP_FORCEFUNC(module, decl, ...)
#define DECOMP_FORCEFUNC_TEMPL(module, cls, func, ...)
#define DECOMP_FORCEDTOR(module, cls)
#define DECOMP_FORCEBLOCK(module, ...)
// Compile with matching hacks.
// (This version of CW does not support pragmas inside macros.)
#else
// Force reference specific data
#define DECOMP_FORCEACTIVE(module, ...)                                                  \
    void fake_function(...);                                                             \
    void CONCAT(FORCEACTIVE##module, __LINE__)(void);                                    \
    void CONCAT(FORCEACTIVE##module, __LINE__)(void) { fake_function(__VA_ARGS__); }

// Force literal ordering, such as floats in sdata2
#define DECOMP_FORCELITERAL(module, ...)                                                 \
    void CONCAT(FORCELITERAL##module, __LINE__)(void);                                   \
    void CONCAT(FORCELITERAL##module, __LINE__)(void) { (__VA_ARGS__); }

// Force referenced functions
#define DECOMP_FORCEFUNC(module, cls, func)                                              \
    void CONCAT(FORCEFUNC##module, __LINE__)(cls * dummy);                               \
    void CONCAT(FORCEFUNC##module, __LINE__)(cls * dummy) { dummy->func; }

// Force referenced functions using templates
#define DECOMP_FORCEFUNC_TEMPL(module, cls, func, ...)                                   \
    void CONCAT(FORCEFUNC##module, __LINE__)(cls<__VA_ARGS__> * dummy);                  \
    void CONCAT(FORCEFUNC##module, __LINE__)(cls<__VA_ARGS__> * dummy) { dummy->func; }

// Force referenced destructor
#define DECOMP_FORCEDTOR(module, cls) DECOMP_FORCEFUNC(module, cls, ~cls())

// For more complex forcing requirements
// Example usage: DECOMP_FORCEBLOCK(Module, (Class* dummy, int arg),
//     dummy->Method(arg);
// )
#define DECOMP_FORCEBLOCK(module, params, ...)                                           \
    void CONCAT(FORCEBLOCK##module, __LINE__) params;                                    \
    void CONCAT(FORCEBLOCK##module, __LINE__) params { __VA_ARGS__ }
#endif

/*
 * ASM macros, to prevent IDEs from complaining
 */
#if defined(__MWERKS__) && !defined(DECOMP_IDE_FLAG)
#define ASM_DECL asm
#define ASM_BLOCK asm
#else
#define ASM_DECL
#define ASM_BLOCK(...)
#endif

#endif
