#include "llamafile/sgemm.h"

#include <cpuid.h>

extern "C" decltype(llamafile_sgemm) anykeep_sgemm_avx2;

namespace {
bool supportsAvx2Kernel()
{
    // The compiler's AVX2 check includes OS support for saving YMM state.
    // Clang does not accept "f16c" in __builtin_cpu_supports on all versions.
    unsigned eax, ebx, ecx, edx;
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("fma")
        && __get_cpuid(1, &eax, &ebx, &ecx, &edx) && (ecx & bit_F16C);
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
