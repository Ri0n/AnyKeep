#include "llamafile/sgemm.h"

#include <cpuid.h>
#include <immintrin.h>

extern "C" decltype(llamafile_sgemm) anykeep_sgemm_avx2;

namespace {
__attribute__((target("xsave"))) bool osSavesAvxState()
{
    // XCR0 must enable both XMM and YMM state.
    return (_xgetbv(0) & 0x6) == 0x6;
}

bool supportsAvx2Kernel()
{
    // Avoid a dependency on compiler-rt's __cpu_model in osxcross builds.
    unsigned eax, ebx, ecx, edx;
    constexpr unsigned required = bit_OSXSAVE | bit_AVX | bit_FMA | bit_F16C;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx) || (ecx & required) != required)
        return false;
    return __get_cpuid_count(7, 0, &eax, &ebx, &ecx, &edx) && (ebx & bit_AVX2) && osSavesAvxState();
}
} // namespace

extern "C" bool llamafile_sgemm(const ggml_compute_params *params, int64_t m, int64_t n, int64_t k,
                                const void *a, int64_t lda, const void *b, int64_t ldb, void *c, int64_t ldc,
                                int typeA, int typeB, int typeC)
{
    // Returning false asks ggml to use its portable matrix multiplication.
    static const bool supported = supportsAvx2Kernel();
    return supported && anykeep_sgemm_avx2(params, m, n, k, a, lda, b, ldb, c, ldc, typeA, typeB, typeC);
}
