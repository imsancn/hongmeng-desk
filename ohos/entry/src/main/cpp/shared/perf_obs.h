// SPDX-License-Identifier: AGPL-3.0-only
// Header-only performance histogram & structured perf.v1 event/window logger.
// Zero duplicate global symbols across host_napi.cpp and controller_napi.cpp.
// Never records peer IDs, IP addresses, passwords, tokens, keys, clipboard, or pixel content.
#pragma once
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <fcntl.h>
#include <string>
#include <unistd.h>

#ifndef HMDESK_PERF_OBS
#define HMDESK_PERF_OBS 1
#endif

#if HMDESK_PERF_OBS && !defined(HMDESK_PERF_NO_HILOG)
#include <hilog/log.h>
#endif

namespace perf {

inline constexpr uint32_t kSnapshotVersion = 1;
inline constexpr size_t kFiniteBuckets = 214;
inline constexpr size_t kTotalBuckets = kFiniteBuckets + 1;

// Must stay strictly identical to core/src/perf.rs::PERF_HIST_BOUNDS_US.
inline constexpr std::array<uint32_t, kFiniteBuckets> kHistBoundsUs = {
    1000,    2000,    3000,    4000,    5000,    6000,    7000,    8000,    9000,    10000,   11000,
    12000,   13000,   14000,   15000,   16000,   16667,   17000,   18000,   19000,   20000,   21000,
    22000,   23000,   24000,   25000,   26000,   27000,   28000,   29000,   30000,   31000,   32000,
    33000,   33300,   33333,   33334,   34000,   35000,   36000,   37000,   38000,   39000,   40000,
    41000,   42000,   43000,   44000,   45000,   46000,   47000,   48000,   49000,   50000,   51000,
    52000,   53000,   54000,   55000,   56000,   57000,   58000,   59000,   60000,   61000,   62000,
    63000,   64000,   65000,   66000,   67000,   68000,   69000,   70000,   71000,   72000,   73000,
    74000,   75000,   76000,   77000,   78000,   79000,   80000,   81000,   82000,   83000,   84000,
    85000,   86000,   87000,   88000,   89000,   90000,   91000,   92000,   93000,   94000,   95000,
    96000,   97000,   98000,   99000,   100000,  105000,  110000,  115000,  120000,  125000,  130000,
    135000,  140000,  145000,  150000,  155000,  160000,  165000,  170000,  175000,  180000,  185000,
    190000,  195000,  200000,  205000,  210000,  215000,  220000,  225000,  230000,  235000,  240000,
    245000,  250000,  255000,  260000,  265000,  270000,  275000,  280000,  285000,  290000,  295000,
    300000,  305000,  310000,  315000,  320000,  325000,  330000,  335000,  340000,  345000,  350000,
    355000,  360000,  365000,  370000,  375000,  380000,  385000,  390000,  395000,  400000,  405000,
    410000,  415000,  420000,  425000,  430000,  435000,  440000,  445000,  450000,  455000,  460000,
    465000,  470000,  475000,  480000,  485000,  490000,  495000,  500000,  550000,  600000,  650000,
    700000,  750000,  800000,  850000,  900000,  950000,  1000000, 1050000, 1100000, 1150000, 1200000,
    1250000, 1300000, 1350000, 1400000, 1450000, 1500000, 1550000, 1600000, 1650000, 1700000, 1750000,
    1800000, 1850000, 1900000, 1950000, 2000000,
};

struct Hist {
    uint32_t buckets[kTotalBuckets]{};

    void record(int64_t us) {
        if (us < 0)
            us = 0;
        size_t idx = kFiniteBuckets;
        if (us <= 2000000) {
            const uint32_t v = static_cast<uint32_t>(us);
            const auto it = std::lower_bound(kHistBoundsUs.begin(), kHistBoundsUs.end(), v);
            idx = static_cast<size_t>(it - kHistBoundsUs.begin());
        }
        if (buckets[idx] != UINT32_MAX)
            ++buckets[idx];
    }

    void reset() {
        for (size_t i = 0; i < kTotalBuckets; ++i)
            buckets[i] = 0;
    }

    void drainTo(Hist& out) {
        for (size_t i = 0; i < kTotalBuckets; ++i) {
            out.buckets[i] = buckets[i];
            buckets[i] = 0;
        }
    }

    void addFrom(const Hist& other) {
        for (size_t i = 0; i < kTotalBuckets; ++i) {
            const uint64_t sum = static_cast<uint64_t>(buckets[i]) + other.buckets[i];
            buckets[i] = sum > UINT32_MAX ? UINT32_MAX : static_cast<uint32_t>(sum);
        }
    }

    bool empty() const {
        for (size_t i = 0; i < kTotalBuckets; ++i) {
            if (buckets[i] != 0)
                return false;
        }
        return true;
    }

    void appendJson(std::string& out) const {
        out.push_back('[');
        bool first = true;
        for (size_t i = 0; i < kFiniteBuckets; ++i) {
            if (buckets[i] == 0)
                continue;
            if (!first)
                out.push_back(',');
            first = false;
            char buf[48];
            const int n = std::snprintf(buf, sizeof(buf), "[%u,%u]", kHistBoundsUs[i], buckets[i]);
            if (n > 0)
                out.append(buf, static_cast<size_t>(n));
        }
        if (buckets[kFiniteBuckets] != 0) {
            if (!first)
                out.push_back(',');
            char buf[48];
            const int n = std::snprintf(buf, sizeof(buf), "[null,%u]", buckets[kFiniteBuckets]);
            if (n > 0)
                out.append(buf, static_cast<size_t>(n));
        }
        out.push_back(']');
    }
};

inline std::string newRunId() {
    uint32_t val = 0;
#if defined(__linux__) || defined(__OHOS__)
    const int fd = ::open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        const ssize_t n = ::read(fd, &val, sizeof(val));
        ::close(fd);
        if (n != static_cast<ssize_t>(sizeof(val)))
            val = 0;
    }
#endif
    if (val == 0) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        val = static_cast<uint32_t>(now ^ (now >> 32) ^ static_cast<uint64_t>(::getpid()));
    }
    char hex[16];
    std::snprintf(hex, sizeof(hex), "%08x", val);
    return std::string(hex);
}

inline int64_t nowUsSince(std::chrono::steady_clock::time_point origin) {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - origin)
        .count();
}

inline void emitLine([[maybe_unused]] const std::string& line) {
#if HMDESK_PERF_OBS && !defined(HMDESK_PERF_NO_HILOG)
    constexpr size_t kChunk = 880;
    if (line.size() <= kChunk) {
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3205, "HMDeskPerf", "%{public}s", line.c_str());
        return;
    }
    const size_t parts = (line.size() + kChunk - 1) / kChunk;
    for (size_t i = 0; i < parts; ++i) {
        const size_t off = i * kChunk;
        const size_t len = std::min(kChunk, line.size() - off);
        const std::string slice = line.substr(off, len);
        OH_LOG_Print(LOG_APP, LOG_INFO, 0x3205, "HMDeskPerf", "chunk %{public}zu/%{public}zu %{public}s",
                     i + 1, parts, slice.c_str());
    }
#endif
}

inline void emitEvent(const std::string& runId, const char* role, const char* part, uint64_t gen,
                      uint32_t epoch, const char* event, int64_t tUs, const std::string& extraFields = {}) {
#if HMDESK_PERF_OBS
    std::string line;
    line.reserve(256 + extraFields.size());
    line.append("{\"v\":\"perf.v1\",\"run\":\"");
    line.append(runId);
    line.append("\",\"role\":\"");
    line.append(role);
    line.append("\",\"part\":\"");
    line.append(part);
    char hdr[192];
    const int n = std::snprintf(
        hdr, sizeof(hdr),
        "\",\"gen\":%llu,\"epoch\":%u,\"kind\":\"event\",\"event\":\"%s\",\"t_us\":%lld",
        static_cast<unsigned long long>(gen), epoch, event, static_cast<long long>(tUs));
    if (n > 0)
        line.append(hdr, static_cast<size_t>(n));
    if (!extraFields.empty()) {
        line.push_back(',');
        line.append(extraFields);
    }
    line.push_back('}');
    emitLine(line);
#else
    (void)runId;
    (void)role;
    (void)part;
    (void)gen;
    (void)epoch;
    (void)event;
    (void)tUs;
    (void)extraFields;
#endif
}

inline void emitWindow(const std::string& runId, const char* role, const char* part, uint64_t gen,
                       uint32_t epoch, const char* segment, uint64_t winIndex, int64_t tUs, int64_t dtUs,
                       const std::string& nJson, const std::string& gJson, const std::string& hJson) {
#if HMDESK_PERF_OBS
    std::string line;
    line.reserve(256 + nJson.size() + gJson.size() + hJson.size());
    line.append("{\"v\":\"perf.v1\",\"run\":\"");
    line.append(runId);
    line.append("\",\"role\":\"");
    line.append(role);
    line.append("\",\"part\":\"");
    line.append(part);
    char hdr[224];
    const int n = std::snprintf(
        hdr, sizeof(hdr),
        "\",\"gen\":%llu,\"epoch\":%u,\"kind\":\"window\",\"segment\":\"%s\",\"i\":%llu,\"t_us\":%lld,"
        "\"dt_us\":%lld,\"n\":{",
        static_cast<unsigned long long>(gen), epoch, segment, static_cast<unsigned long long>(winIndex),
        static_cast<long long>(tUs), static_cast<long long>(dtUs));
    if (n > 0)
        line.append(hdr, static_cast<size_t>(n));
    line.append(nJson);
    line.append("},\"g\":{");
    line.append(gJson);
    line.append("},\"h\":{");
    line.append(hJson);
    line.append("}}");
    emitLine(line);
#else
    (void)runId;
    (void)role;
    (void)part;
    (void)gen;
    (void)epoch;
    (void)segment;
    (void)winIndex;
    (void)tUs;
    (void)dtUs;
    (void)nJson;
    (void)gJson;
    (void)hJson;
#endif
}

inline void appendHistField(std::string& out, bool& needComma, const char* key, const Hist& h) {
    if (h.empty())
        return;
    if (needComma)
        out.push_back(',');
    needComma = true;
    out.push_back('"');
    out.append(key);
    out.append("\":");
    h.appendJson(out);
}

} // namespace perf
