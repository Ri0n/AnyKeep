#include <ggml-backend.h>

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <dlfcn.h>
#endif

#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#include <immintrin.h>
#endif

namespace AnyKeep::LocalSpeech {
namespace {
// Anchor the search to this plugin, including for standalone plugin tests.
// Do not scan the process working directory or honor GGML_BACKEND_PATH.
QString pluginDirectory()
{
    static const char anchor = 0;
#ifdef Q_OS_WIN
    HMODULE module = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&anchor), &module))
        return {};
    wchar_t path[32768];
    const auto size = GetModuleFileNameW(module, path, 32768);
    if (!size || size >= 32768)
        return {};
    return QFileInfo(QString::fromWCharArray(path, int(size))).absolutePath();
#else
    Dl_info info {};
    if (!dladdr(&anchor, &info) || !info.dli_fname)
        return {};
    return QFileInfo(QFile::decodeName(info.dli_fname)).absolutePath();
#endif
}

// GGML scores each module's required CPUID features before initialization.
// Additionally require OS support for saving the corresponding vector state.
#ifndef _MSC_VER
__attribute__((target("xsave")))
#endif
unsigned vectorState()
{
    return unsigned(_xgetbv(0));
}

unsigned enabledState()
{
#ifdef _MSC_VER
    int regs[4];
    __cpuid(regs, 1);
    const unsigned ecx = unsigned(regs[2]);
#else
    unsigned eax, ebx, ecx, edx;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx))
        return 0;
#endif
    return (ecx & (1u << 27)) ? vectorState() : 0;
}

bool loadCpu()
{
    const auto directory = pluginDirectory();
    if (directory.isEmpty())
        return false;
    const QDir backends(directory + QStringLiteral("/whisper-cpu"));
    const unsigned state = enabledState();
    struct Candidate { const char *name; unsigned requiredState; };
    constexpr Candidate candidates[] = {
        { "skylakex", 0xe6 }, { "alderlake", 0x06 }, { "haswell", 0x06 }, { "x64", 0 }
    };
    for (const auto &candidate : candidates) {
        if ((state & candidate.requiredState) != candidate.requiredState)
            continue;
        const auto file = backends.filePath(QStringLiteral("ggml-cpu-%1" ANYKEEP_CPU_SUFFIX)
                                                 .arg(QString::fromLatin1(candidate.name)));
        if (QFileInfo(file).isFile() && ggml_backend_load(file.toUtf8().constData())) {
            qInfo() << "Local Whisper CPU:" << candidate.name;
            return true;
        }
    }
    return false;
}
} // namespace

bool ensureCpuBackend()
{
    static const bool ready = loadCpu();
    return ready;
}
} // namespace AnyKeep::LocalSpeech
