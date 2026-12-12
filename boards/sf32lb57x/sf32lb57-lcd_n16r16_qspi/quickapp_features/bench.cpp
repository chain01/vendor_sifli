// SPDX-License-Identifier: Apache-2.0
#include <string.h>
#include "sf57_bench.h"

extern "C" uint64_t sf57_bench_us(void);
extern "C" int sf57_bench_snapshot(char* out, size_t size);
extern "C" int64_t sf57_bench_fingerprint(void);

void system_bench_onRegister(const char*) {}
void system_bench_onCreate(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_bench_onRequired(FeatureRuntimeContext, FeatureInstanceHandle) {}
void system_bench_onDetached(FeatureRuntimeContext, FeatureInstanceHandle) {}
void system_bench_onDestroy(FeatureRuntimeContext, FeatureProtoHandle) {}
void system_bench_onUnregister(const char*) {}

FtDouble system_bench_wrap_now(FeatureInstanceHandle, AppendData)
{
    return static_cast<FtDouble>(sf57_bench_us());
}

FtDouble system_bench_wrap_fingerprint(FeatureInstanceHandle, AppendData)
{
    return static_cast<FtDouble>(sf57_bench_fingerprint());
}

FtString system_bench_wrap_snapshot(FeatureInstanceHandle, AppendData)
{
    char buf[192];
    int n = sf57_bench_snapshot(buf, sizeof(buf));
    if (n < 0 || static_cast<size_t>(n) >= sizeof(buf)) return nullptr;
    char* result = static_cast<char*>(FeatureMalloc(n + 1, FT_STRING));
    if (result) memcpy(result, buf, n + 1);
    return result;
}
