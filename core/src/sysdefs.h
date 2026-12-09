#pragma once

#ifndef _INCLUDE_SYSDEFS_H_
#define _INCLUDE_SYSDEFS_H_

#ifdef _MSC_VER
	// Microsoft Visual Studio
	#include <intrin.h>			// CPUID capability
	#if defined(_M_IX86) || defined(_M_X64)
	#include <immintrin.h>		// AVX intrinsics
	#endif
#elif __x86_64__
    // GCC/CLang
	#include <cpuid.h>			// _cpuid()
	#include <x86intrin.h>		// _mm_pause()
	#include <immintrin.h>		// AVX intrinsics
#endif

// Cross-compiler version of force inline
#ifndef __forceinline
    #if defined(__clang__)
        #define __forceinline __attribute__((always_inline)) inline
    #elif defined(__GNUC__) || defined(__GNUG__)
        #define __forceinline __attribute__((always_inline)) inline
    #elif defined(_MSC_VER)
        #if _MSC_VER < 1900
            #ifndef __forceinline
                #define __forceinline inline
            #endif
        #endif
    #elif defined(__MINGW32__)
        #define __forceinline __attribute__((always_inline))
    #else
        #define __forceinline inline
    #endif
#endif

// Cross-compiler no-inline: a rare call that must not grow its hot caller
#if defined(_MSC_VER)
    #define UNREAL_NOINLINE __declspec(noinline)
#else
    #define UNREAL_NOINLINE __attribute__((noinline))
#endif

// gcc's interprocedural passes see through noinline (IPA-SRA turns a const reference into a value, moving the load into
// the caller): a function that must do its own memory access takes noipa there too. clang has no such pass
#if defined(__GNUC__) && !defined(__clang__)
    #define UNREAL_NOIPA __attribute__((noipa))
#else
    #define UNREAL_NOIPA
#endif

// A function ThreadSanitizer does not instrument: its own memory accesses are invisible to it (the callers' are not).
// Nothing in a build without TSan
#if defined(__clang__) || (defined(__GNUC__) && __GNUC__ >= 8)
    #define UNREAL_NO_TSAN __attribute__((no_sanitize("thread")))
#else
    #define UNREAL_NO_TSAN
#endif

#ifdef __cplusplus
/// A live read of a scalar another thread writes, where a value one step older or newer is fine (a status read of a
/// running machine: its clock multiplier, its position inside a frame). The frame number is not read this way:
/// Core::BoundaryFrame publishes it without a race. Never for containers or pointers to storage that can be freed;
/// not for a bit-field either (the argument would be a copy read by the caller: read the word that holds it).
/// ThreadSanitizer does not see the read (UNREAL_NO_TSAN): no report, no suppression, so no wait on the symbolizer,
/// and a plain read of the same field elsewhere is still reported
template <typename T>
UNREAL_NOINLINE UNREAL_NOIPA UNREAL_NO_TSAN T LiveRead(const T& value)
{
    return value;
}
#endif

// A ThreadSanitizer build (tools/sanitize/configure.sh tsan)
#if defined(__SANITIZE_THREAD__)
    #define UNREAL_TSAN 1
#elif defined(__has_feature)
    #if __has_feature(thread_sanitizer)
        #define UNREAL_TSAN 1
    #endif
#endif

#ifdef __cplusplus
#ifdef UNREAL_TSAN
// The dynamic annotations of the TSan runtime (gcc's libtsan and clang's alike)
extern "C" void AnnotateIgnoreReadsBegin(const char* file, int line);
extern "C" void AnnotateIgnoreReadsEnd(const char* file, int line);
#endif
/// LiveRead for a whole report: while it lives, ThreadSanitizer does not see this thread's memory accesses, the
/// callees' included (a device's state report that reads dozens of fields of a running device through its accessors,
/// each a byte or an aligned scalar where a value one step older or newer is fine). Only for code that reads the
/// running device: its writes go to the report alone. Nothing in a build without TSan
class LiveReadScope
{
public:
#ifdef UNREAL_TSAN
    LiveReadScope() { AnnotateIgnoreReadsBegin(__FILE__, __LINE__); }
    ~LiveReadScope() { AnnotateIgnoreReadsEnd(__FILE__, __LINE__); }
#else
    LiveReadScope() {}  // user-provided: a scope variable is not "unused"
#endif
    LiveReadScope(const LiveReadScope&) = delete;
    LiveReadScope& operator=(const LiveReadScope&) = delete;
};
#endif

// Cross-compiler version for fastcall (Parameters in registers)
// See more: https://en.wikipedia.org/wiki/X86_calling_conventions
#if defined(_MSC_VER)
	#ifndef fastcall
		#define fastcall __fastcall
	#endif
#else
	#define fastcall
#endif

#define countof(a)  (sizeof(a) / sizeof(a[0]))

#ifdef _MSC_VER
	#define ATTR_ALIGN(x) __declspec(align(x))
#endif

// Compatibility between MSVC and GCC function name macros
#ifdef _MSC_VER
	#define __PRETTY_FUNCTION__ __FUNCSIG__
#endif

// High precision time counter (CPU HW based)
// TODO: find similar functionality for ARM CPUs. Only Intel 32/64 bits supported for now
#if  defined(__GNUC__)
#if defined(__i386__)
	static __inline__ unsigned long long rdtsc(void)
	{
		unsigned long long int x;
		__asm__ volatile (".byte 0x0f, 0x31" : "=A" (x));
		return x;
	}
#elif defined(__x86_64__)
	static __inline__ unsigned long long rdtsc(void)
	{
		unsigned hi, lo;
		__asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
		return ((unsigned long long)lo) | (((unsigned long long)hi) << 32);
	}
#endif
#elif defined(_MSC_VER) && (defined(_M_IX86) || defined(_M_X64))
	#define rdtsc __rdtsc
#endif

// Optimized bit rotation
#if (__ICL >= 1000 || defined(__GNUC__)) && defined __x86_64__
	static inline uint8_t rol8(uint8_t val, uint8_t shift)
	{
		__asm__ volatile ("rolb %1,%0" : "=r"(val) : "cI"(shift), "0"(val));
		return val;
	}

	static inline uint8_t ror8(uint8_t val, uint8_t shift)
	{
		__asm__ volatile ("rorb %1,%0" : "=r"(val) : "cI"(shift), "0"(val));
		return val;
	}

	//static inline void _mm_pause() { __asm__("pause"); }
#elif defined(_MSC_VER)
	extern "C" unsigned char __cdecl _rotr8(unsigned char value, unsigned char shift);
	extern "C" unsigned char __cdecl _rotl8(unsigned char value, unsigned char shift);
	#pragma intrinsic(_rotr8)
	#pragma intrinsic(_rotl8)
	static inline uint8_t rol8(uint8_t val, uint8_t shift) { return _rotl8(val, shift); }
	static inline uint8_t ror8(uint8_t val, uint8_t shift) { return _rotr8(val, shift); }

	#if defined(_M_IX86) || defined(_M_X64)
	extern "C" void	_mm_pause(void);
	#pragma intrinsic(_mm_pause)
	#endif
#endif

#if defined(_MSC_VER) && _MSC_VER < 1300
	static inline u16 _byteswap_ushort(u16 i){return (i>>8)|(i<<8);}
	static inline u32 _byteswap_ulong(u32 i){return _byteswap_ushort((u16)(i>>16))|(_byteswap_ushort((u16)i)<<16);};
#endif

// Inline assembly accelerators for x86
#if defined __GNUC__ && !defined _WIN32 && defined __x86_64__
	static __inline__ void __debugbreak(void)
	{
	  __asm__ __volatile__ ("int $3");
	}

	static __inline__ unsigned short _byteswap_ushort(uint16_t x)
	{
		__asm__("xchgb %b0,%h0" : "=q"(x) :  "0"(x));
		return x;
	}
#endif // __GNUC__ && !defined _WIN32

// ARM architecture fallbacks
#if defined(__arm__) || defined(__aarch64__)
    static inline uint16_t _byteswap_ushort(uint16_t x)
    {
        return __builtin_bswap16(x);
    }

    /*
    static inline uint16_t _byteswap_ushort(uint16_t x)
	{
	    uint8_t hiByte = x >> 8;
	    uint16_t loByte = x & 0x00FF;

	    return (loByte << 8) | hiByte;
	}
    */

    static inline uint64_t rdtsc()
    {
        uint64_t final_tsc;

#if __aarch64__
        // AARCH64 has CNTPCT register for incrementing clock counter
        asm volatile("mrs %0, cntpct_el0" : "=r" (final_tsc));
#else
        // Read PMCCNTR co-processor register
        asm volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(tsc));
#endif // __aarch64__

        return (uint64_t)final_tsc;
    }

    static inline void _mm_pause()
    {
#ifdef __aarch64__
        asm volatile ("yield");
#else
        asm volatile ("nop");
#endif
    }
#endif

// Cross-platform GCC-related (both x86 and ARM)
#if defined __GNUC__
    #define ATTR_ALIGN(x) __attribute__((aligned(x)))
    #define __assume(x)
#endif // __GNUC__

#if !defined _countof
    #define _countof(x) (sizeof(x)/sizeof((x)[0]))
#endif // _countof

#endif // _INCLUDE_SYSDEFS_H_
