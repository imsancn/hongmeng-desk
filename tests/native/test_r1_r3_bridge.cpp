// SPDX-License-Identifier: AGPL-3.0-only
// Cross-layer C++ -> Rust -> loopback TCP -> Receiver joint integration test for R1, R2, R3.
// Spawns the controller receiver as a truly independent process image via fork() + execv()
// so it does not inherit the host's Rust ACTIVE global state or multithreaded runtime,
// preserving the unified app's in-process role mutual exclusion (`hm_begin` vs `ctrl_connect`).
#include "../../ohos/entry/src/main/cpp/controller/ctrl.h"
#include "../../ohos/entry/src/main/cpp/host/capture_path.h"
#include "../../ohos/entry/src/main/cpp/host/host.h"
#include "../../ohos/entry/src/main/cpp/shared/perf_obs.h"

#include <arpa/inet.h>
#include <cerrno>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kSnapshotVer = 1;
constexpr int kCtrlStreaming = 5;
constexpr int kCtrlEnded = 6;
constexpr int kCtrlFailed = 7;
constexpr int kCtrlBusy = 2;
constexpr int kCtrlTcp = 3;
constexpr int kCtrlHandshake = 9;
constexpr int kCtrlNoReply = 13;
constexpr int kCtrlDisconnected = 14;
constexpr int kHostFailureHandshake = 9;
constexpr int kHostFailureDisconnected = 16;

void writeAll(int fd, const void* buf, size_t len) {
    const auto* p = static_cast<const uint8_t*>(buf);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::write(fd, p + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        assert(n > 0);
        off += static_cast<size_t>(n);
    }
}

void readAll(int fd, void* buf, size_t len) {
    auto* p = static_cast<uint8_t*>(buf);
    size_t off = 0;
    while (off < len) {
        const ssize_t n = ::read(fd, p + off, len - off);
        if (n < 0 && errno == EINTR)
            continue;
        assert(n > 0);
        off += static_cast<size_t>(n);
    }
}

void writeU32(int fd, uint32_t v) { writeAll(fd, &v, sizeof(v)); }

uint32_t readU32(int fd) {
    uint32_t v = 0;
    readAll(fd, &v, sizeof(v));
    return v;
}

void writeStr(int fd, const std::string& s) {
    assert(s.size() <= 65536);
    writeU32(fd, static_cast<uint32_t>(s.size()));
    if (!s.empty())
        writeAll(fd, s.data(), s.size());
}

std::string readStr(int fd) {
    const uint32_t n = readU32(fd);
    assert(n <= 65536);
    std::string s(n, '\0');
    if (n > 0)
        readAll(fd, s.data(), n);
    return s;
}

void writeByte(int fd, char b) { writeAll(fd, &b, 1); }

char readByte(int fd) {
    char b = 0;
    readAll(fd, &b, 1);
    return b;
}

std::string resolveSelfPath(const char* argv0) {
    char buf[4096]{};
    const ssize_t n = ::readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return std::string(buf, static_cast<size_t>(n));
    }
    assert(argv0 && argv0[0] != '\0');
    return std::string(argv0);
}

// Synthetic Annex-B SPS + PPS + IDR + numbered non-sensitive card payload.
std::vector<uint8_t> makeH264Card(const char* label) {
    static constexpr uint8_t kHdr[] = {
        0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E,
        0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
        0x00, 0x00, 0x00, 0x01, 0x65, 0x88,
    };
    std::vector<uint8_t> out(kHdr, kHdr + sizeof(kHdr));
    const size_t n = std::strlen(label);
    out.insert(out.end(), label, label + n);
    return out;
}

std::vector<uint8_t> makeVp8Card(const char* label) {
    const size_t n = std::strlen(label);
    return std::vector<uint8_t>(label, label + n);
}

std::string readHmText(int32_t field) {
    char buf[1024]{};
    const size_t n = hm_text(field, reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    return std::string(buf, n);
}

uint16_t findFreePort() {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    const int brc = ::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr));
    assert(brc == 0);
    socklen_t len = sizeof(addr);
    const int grc = ::getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len);
    assert(grc == 0);
    const uint16_t port = ntohs(addr.sin_port);
    ::close(fd);
    assert(port >= 1024);
    return port;
}

bool waitUntil(int timeoutMs, const std::function<bool()>& pred) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

HostAuthSnapshotV1 getAuthSnap() {
    HostAuthSnapshotV1 snap{};
    snap.version = kSnapshotVer;
    snap.struct_size = sizeof(HostAuthSnapshotV1);
    assert(hm_auth_snapshot(&snap));
    return snap;
}

HostPerfSnapshotV1 getPerfSnap(bool reset = false) {
    HostPerfSnapshotV1 snap{};
    snap.version = kSnapshotVer;
    snap.struct_size = sizeof(HostPerfSnapshotV1);
    assert(hm_perf_snapshot(&snap, reset));
    return snap;
}

struct TxObsState {
    std::atomic<uint32_t> calls{0};
    std::atomic<uint32_t> lastEpoch{0};
    std::atomic<uint64_t> lastTxOk{0};
    std::atomic<uint64_t> lastBytes{0};
};

void onTxObs(uint32_t epoch, uint64_t txOk, uint64_t bytes, void* ud) {
    auto* st = static_cast<TxObsState*>(ud);
    st->lastEpoch.store(epoch);
    st->lastTxOk.store(txOk);
    st->lastBytes.store(bytes);
    st->calls.fetch_add(1);
}

// Mirrors Desktop::submitEncodedFrame in capture.h using the real C++ AuthGateState and Rust FFI.
bool bridgeSubmit(hm::AuthGateState& gate, int codecId, const std::vector<uint8_t>& pkt, int64_t ptsMs,
                  bool key, uint64_t pktGen, uint32_t pktEpoch, bool started, bool discard,
                  uint64_t liveCaptureGen, bool* outAdmitted = nullptr) {
    if (outAdmitted)
        *outAdmitted = false;
    const HostAuthSnapshotV1 auth = getAuthSnap();
    const bool isIndepKey =
        (codecId == 264) ? (key && hm::AuthGateState::hasH264SpsPpsAndIdr(pkt.data(), pkt.size())) : key;
    if (auth.unattended && auth.phase == ARMING) {
        if (started && !discard && pktGen == liveCaptureGen && isIndepKey) {
            (void)hm_frame_tagged(codecId, pkt.data(), pkt.size(), ptsMs, true, pktGen, pktEpoch);
        }
        return false;
    }
    hm::AuthGateState::GateInput gi{};
    gi.pktCaptureGen = pktGen;
    gi.pktSendEpoch = pktEpoch;
    gi.liveSendEpoch = auth.epoch;
    gi.started = started;
    gi.discard = discard;
    gi.phaseAuthorized = (auth.phase == CAPTURING || auth.phase == SHARING) && auth.os_capture != 0 &&
                         auth.codec == codecId;
    gi.unattended = (auth.unattended != 0);
    gi.requireEncrypted = (auth.require_encrypted != 0);
    gi.leaseOk = (auth.lease_active != 0 && auth.peer_present != 0);
    gi.encryptedOk = (auth.encrypted != 0);
    gi.isKey = key;
    gi.isIndependentlyDecodable = isIndepKey;
    if (gate.evaluate(gi) != hm::AuthGateState::GateResult::Allow)
        return false;
    const bool admitted =
        hm_frame_tagged(codecId, pkt.data(), pkt.size(), ptsMs, key, pktGen, pktEpoch);
    if (outAdmitted)
        *outAdmitted = admitted;
    return admitted;
}

bool containsLabel(const uint8_t* data, size_t len, const char* label) {
    const size_t ln = std::strlen(label);
    if (len < ln)
        return false;
    for (size_t i = 0; i + ln <= len; ++i) {
        if (std::memcmp(data + i, label, ln) == 0)
            return true;
    }
    return false;
}

int childReceiverMain(int toParentFd, int fromParentFd) {
    // Must execute in a fresh process image with zero inherited host role state.
    if (hm_status().phase != 0)
        return 9;

    const int method = static_cast<int>(readU32(fromParentFd));
    const bool forceVp8 = (readU32(fromParentFd) != 0);
    const std::string addr = readStr(fromParentFd);
    const std::string hostPk = readStr(fromParentFd);
    const std::string hostId = readStr(fromParentFd);
    const std::string pw = readStr(fromParentFd);
    const std::string selector = readStr(fromParentFd);
    const std::string e1Label = readStr(fromParentFd);
    const std::string e2Label = readStr(fromParentFd);
    const std::string staleLabel = readStr(fromParentFd);
    const std::string lateE1Label = readStr(fromParentFd);

    const int codecId = forceVp8 ? 8 : 264;
    const int32_t connRc = ctrl_connect(method, addr.c_str(), "", hostPk.c_str(), hostId.c_str(),
                                        pw.c_str(), selector.c_str(), forceVp8 ? 2 : 0, true, false);
    if (connRc != 0) {
        std::fprintf(stderr, "child ctrl_connect failed rc=%d\n", connRc);
        return 10;
    }

    std::vector<uint8_t> rxBuf(4096);
    int32_t rxCodec = 0;
    int32_t rxKey = 0;

    if (!waitUntil(4000, [] { return ctrl_pending_video() >= 1; }))
        return 11;
    const CtrlStatus cs = ctrl_status();
    if (cs.phase != kCtrlStreaming || cs.encrypted != (method == 1 ? 1 : 0))
        return 12;
    const int32_t got1 = ctrl_pop_video(rxBuf.data(), rxBuf.size(), &rxCodec, &rxKey);
    if (got1 <= 0 || rxCodec != codecId || rxKey != 1)
        return 13;
    if (!containsLabel(rxBuf.data(), static_cast<size_t>(got1), e1Label.c_str()))
        return 14;
    if (containsLabel(rxBuf.data(), static_cast<size_t>(got1), staleLabel.c_str()))
        return 15;

    writeByte(toParentFd, '1');
    if (readByte(fromParentFd) != '2')
        return 16;

    if (!waitUntil(4000, [] { return ctrl_pending_video() >= 1; }))
        return 17;
    const int32_t got2 = ctrl_pop_video(rxBuf.data(), rxBuf.size(), &rxCodec, &rxKey);
    if (got2 <= 0 || rxCodec != codecId || rxKey != 1)
        return 18;
    if (!containsLabel(rxBuf.data(), static_cast<size_t>(got2), e2Label.c_str()))
        return 19;
    if (containsLabel(rxBuf.data(), static_cast<size_t>(got2), lateE1Label.c_str()))
        return 20;

    writeByte(toParentFd, 'D');
    ctrl_disconnect();
    return 0;
}

int childMismatchMain(int fromParentFd) {
    if (hm_status().phase != 0)
        return 9;

    const int32_t method = static_cast<int32_t>(readU32(fromParentFd));
    const std::string addr = readStr(fromParentFd);
    const std::string hostPk = readStr(fromParentFd);
    const std::string hostId = readStr(fromParentFd);
    const std::string pw = readStr(fromParentFd);
    const std::string selector = readStr(fromParentFd);

    const int32_t rc = ctrl_connect(method, addr.c_str(), "", hostPk.c_str(), hostId.c_str(),
                                    pw.c_str(), selector.c_str(), 0, true, false);
    if (rc != 0) {
        std::fprintf(stderr, "FAIL: mismatch child method=%d ctrl_connect rc=%d\n", method, rc);
        return 31;
    }
    const bool reached = waitUntil(4000, [] {
        const int p = ctrl_status().phase;
        return p == kCtrlStreaming || p == kCtrlEnded || p == kCtrlFailed;
    });
    const CtrlStatus cs = ctrl_status();
    ctrl_disconnect();
    if (!reached) {
        std::fprintf(stderr, "FAIL: mismatch child method=%d timed out phase=%d err=%d\n", method,
                     cs.phase, cs.error);
        return 32;
    }
    if (cs.phase == kCtrlStreaming)
        return 99;
    if (cs.phase != kCtrlFailed) {
        std::fprintf(stderr, "FAIL: mismatch child method=%d unexpected phase=%d err=%d\n", method,
                     cs.phase, cs.error);
        return 33;
    }
    const bool errOk =
        (method == 0) ? (cs.error == kCtrlDisconnected || cs.error == kCtrlHandshake)
                      : (cs.error == kCtrlHandshake);
    if (!errOk || cs.error == kCtrlTcp || cs.error == kCtrlNoReply) {
        std::fprintf(stderr, "FAIL: mismatch child method=%d unexpected error=%d (phase=%d)\n",
                     method, cs.error, cs.phase);
        return 34;
    }
    if (cs.encrypted != 0 || cs.rx != 0 || cs.video_bytes != 0) {
        std::fprintf(stderr, "FAIL: mismatch child method=%d leaked enc=%d rx=%u bytes=%llu\n",
                     method, cs.encrypted, cs.rx, static_cast<unsigned long long>(cs.video_bytes));
        return 35;
    }
    return 0;
}

pid_t spawnChildReceiver(const std::string& selfPath, int toParentFd, int fromParentFd) {
    char toBuf[32]{};
    char fromBuf[32]{};
    std::snprintf(toBuf, sizeof(toBuf), "%d", toParentFd);
    std::snprintf(fromBuf, sizeof(fromBuf), "%d", fromParentFd);

    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        char* const childArgv[] = {
            const_cast<char*>(selfPath.c_str()),
            const_cast<char*>("--child-receiver"),
            toBuf,
            fromBuf,
            nullptr,
        };
        ::execv(selfPath.c_str(), childArgv);
        ::_exit(127);
    }
    return pid;
}

pid_t spawnChildMismatch(const std::string& selfPath, int fromParentFd) {
    char fromBuf[32]{};
    std::snprintf(fromBuf, sizeof(fromBuf), "%d", fromParentFd);

    const pid_t pid = ::fork();
    assert(pid >= 0);
    if (pid == 0) {
        char* const childArgv[] = {
            const_cast<char*>(selfPath.c_str()),
            const_cast<char*>("--child-mismatch"),
            fromBuf,
            nullptr,
        };
        ::execv(selfPath.c_str(), childArgv);
        ::_exit(127);
    }
    return pid;
}

void runUnattendedScenario(const std::string& selfPath, int method, bool forceVp8, const char* filesDir,
                           const char* tag, bool verifyInProcessMutex) {
    const char* selector = "ctrl-r1r3test0001";
    const int codecId = forceVp8 ? 8 : 264;
    const uint64_t captureGen = forceVp8 ? 200ULL : 100ULL;
    const uint16_t port = findFreePort();
    const std::string addr = std::string("127.0.0.1:") + std::to_string(port);

    TxObsState txObs;
    hm_set_tx_observer(&onTxObs, &txObs);

    const int32_t beginRc =
        hm_begin(method, addr.c_str(), "", "", filesDir, 640, 360, forceVp8, selector, 30);
    assert(beginRc == 0);
    const std::string pw = readHmText(0);
    assert(pw.size() == 6 && pw.find_first_not_of("0123456789") == std::string::npos);
    const std::string hostId = readHmText(1);
    const std::string hostPk = (method == 1) ? readHmText(3) : std::string();

    if (verifyInProcessMutex) {
        // Same process must still reject concurrent controller start with Busy (2).
        const int32_t busyRc =
            ctrl_connect(method, addr.c_str(), "", hostPk.c_str(), hostId.c_str(), pw.c_str(), selector,
                         forceVp8 ? 2 : 0, true, false);
        assert(busyRc == kCtrlBusy);
    }

    assert(hm_arm());
    hm_set_capture_gen(captureGen);
    hm_started();

    const HostAuthSnapshotV1 armSnap = getAuthSnap();
    assert(armSnap.unattended == 1 && armSnap.phase == ARMING && armSnap.capture_gen == captureGen);
    assert(armSnap.require_encrypted == (method == 1 ? 1 : 0));

    hm::AuthGateState gate;
    gate.resetSession(captureGen, armSnap.epoch);

    const auto probePkt = forceVp8 ? makeVp8Card("PROBE-KEY") : makeH264Card("PROBE-KEY");
    bool admitted = false;
    assert(!bridgeSubmit(gate, codecId, probePkt, 0, true, captureGen, armSnap.epoch, true, false,
                         captureGen, &admitted));
    assert(!admitted);
    assert(getAuthSnap().phase == LEASE_READY);
    assert(getPerfSnap().tx_admitted == 0);
    assert(txObs.calls.load() == 0);

    // Positive unauthorized_tx test via direct tagged submit while still READY (not authorized).
    const auto unauthPkt = forceVp8 ? makeVp8Card("UNAUTH") : makeH264Card("UNAUTH");
    assert(!hm_frame_tagged(codecId, unauthPkt.data(), unauthPkt.size(), 1, true, captureGen, armSnap.epoch));
    assert(getPerfSnap().unauthorized_tx >= 1);

    assert(hm_activate(false));
    assert(waitUntil(3000, [] { return getAuthSnap().phase == 2; })); // Waiting

    const std::string staleLabel = std::string("CARD-STALE-") + tag;
    const std::string e1Label = std::string("CARD-E1-") + tag;
    const std::string lateE1Label = std::string("CARD-LATE-E1-") + tag;
    const std::string e2Label = std::string("CARD-E2-") + tag;

    int c2p[2]{-1, -1};
    int p2c[2]{-1, -1};
    assert(::pipe(c2p) == 0);
    assert(::pipe(p2c) == 0);

    const pid_t pid = spawnChildReceiver(selfPath, c2p[1], p2c[0]);
    ::close(c2p[1]);
    ::close(p2c[0]);

    // Deliver scenario parameters over private anonymous pipe (never via argv).
    writeU32(p2c[1], static_cast<uint32_t>(method));
    writeU32(p2c[1], forceVp8 ? 1U : 0U);
    writeStr(p2c[1], addr);
    writeStr(p2c[1], hostPk);
    writeStr(p2c[1], hostId);
    writeStr(p2c[1], pw);
    writeStr(p2c[1], selector);
    writeStr(p2c[1], e1Label);
    writeStr(p2c[1], e2Label);
    writeStr(p2c[1], staleLabel);
    writeStr(p2c[1], lateE1Label);

    assert(waitUntil(4000, [] { return getAuthSnap().phase == CAPTURING; }));

    const HostAuthSnapshotV1 capSnap = getAuthSnap();
    assert(capSnap.encrypted == (method == 1 ? 1 : 0));
    assert(capSnap.require_encrypted == (method == 1 ? 1 : 0));
    assert(capSnap.lease_active == 1 && capSnap.peer_present == 1);
    const uint32_t e1 = capSnap.epoch;
    assert(e1 > armSnap.epoch);
    gate.onEpochChange(e1);

    // R2: Delayed frame tagged with old epoch (armSnap.epoch) must be dropped by C++ gate AND never delivered.
    const auto stalePkt = forceVp8 ? makeVp8Card(staleLabel.c_str()) : makeH264Card(staleLabel.c_str());
    hm::InFlightTagTracker tracker;
    tracker.recordInput(100, captureGen, armSnap.epoch);
    uint64_t tGen = 0;
    uint32_t tEpoch = 0;
    assert(tracker.consumeOutput(100, tGen, tEpoch));
    assert(!bridgeSubmit(gate, codecId, stalePkt, 10, true, tGen, tEpoch, true, false, captureGen, &admitted));
    assert(!admitted);
    assert(gate.stats().droppedStaleEpoch >= 1);

    // R3: Valid epoch-1 keyframe passes C++ gate -> Rust admit -> real socket write -> tx observer -> receiver.
    const auto e1Pkt = forceVp8 ? makeVp8Card(e1Label.c_str()) : makeH264Card(e1Label.c_str());
    assert(bridgeSubmit(gate, codecId, e1Pkt, 20, true, captureGen, e1, true, false, captureGen, &admitted));
    assert(admitted);
    assert(readByte(c2p[0]) == '1');
    assert(waitUntil(2000, [&] { return txObs.calls.load() >= 1 && txObs.lastEpoch.load() == e1; }));
    assert(txObs.lastTxOk.load() == 1);

    const HostPerfSnapshotV1 perf = getPerfSnap();
    assert(perf.tx_admitted >= 1 && perf.tx_attempts >= 1 && perf.tx_ok >= 1 && perf.tx_bytes > 0);
    assert(perf.unauthorized_tx >= 1);

    // R2: Advance epoch (simulate resume/reconnect barrier) and verify old epoch-1 output is rejected.
    hm_resume_active();
    const uint32_t e2 = hm_current_epoch();
    assert(e2 > e1);
    gate.onEpochChange(e2);
    const auto lateE1Pkt = forceVp8 ? makeVp8Card(lateE1Label.c_str()) : makeH264Card(lateE1Label.c_str());
    assert(!bridgeSubmit(gate, codecId, lateE1Pkt, 30, true, captureGen, e1, true, false, captureGen,
                         &admitted));
    assert(!admitted);
    const auto e2Pkt = forceVp8 ? makeVp8Card(e2Label.c_str()) : makeH264Card(e2Label.c_str());
    assert(bridgeSubmit(gate, codecId, e2Pkt, 40, true, captureGen, e2, true, false, captureGen, &admitted));
    assert(admitted);
    writeByte(p2c[1], '2');
    assert(readByte(c2p[0]) == 'D');
    assert(waitUntil(2000, [&] { return txObs.lastEpoch.load() == e2 && txObs.lastTxOk.load() >= 2; }));

    ::close(c2p[0]);
    ::close(p2c[1]);
    int status = 0;
    assert(::waitpid(pid, &status, 0) == pid);
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        std::fprintf(stderr, "FAIL: %s child exit=%d\n", tag,
                     WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        std::abort();
    }

    // Revocation barrier: after lease expiry/end, no further frames are accepted.
    hm_end(LEASE_EXPIRED);
    const HostAuthSnapshotV1 endSnap = getAuthSnap();
    assert(endSnap.phase == 7 || endSnap.phase == 8);
    assert(!bridgeSubmit(gate, codecId, e2Pkt, 50, true, captureGen, endSnap.epoch, true, false, captureGen,
                         &admitted));
    assert(!admitted);

    hm_close();
    hm_set_tx_observer(nullptr, nullptr);
    assert(getAuthSnap().phase == 0);
}

void runModeMismatchScenario(const std::string& selfPath, const char* filesDir) {
    const char* selector = "ctrl-r1r3test0001";

    // Case A: Encrypted Pinned host (method=1) rejects plaintext LAN client (method=0).
    std::string hostId;
    std::string hostPk;
    {
        const uint16_t port = findFreePort();
        const std::string addr = std::string("127.0.0.1:") + std::to_string(port);
        TxObsState txObs;
        hm_set_tx_observer(&onTxObs, &txObs);

        assert(hm_begin(1, addr.c_str(), "", "", filesDir, 640, 360, false, selector, 30) == 0);
        const std::string pw = readHmText(0);
        hostId = readHmText(1);
        hostPk = readHmText(3);
        assert(hm_arm());
        hm_set_capture_gen(300ULL);
        hm_started();
        const auto probe = makeH264Card("PROBE-MM-A");
        assert(!hm_frame_tagged(264, probe.data(), probe.size(), 0, true, 300ULL, hm_current_epoch()));
        assert(hm_activate(false));
        assert(waitUntil(3000, [] { return getAuthSnap().phase == 2; }));

        const HostStatus beforeStatus = hm_status();
        const HostAuthSnapshotV1 beforeAuth = getAuthSnap();
        assert(beforeStatus.lastIssue == 0 && beforeStatus.sessions == 0);
        assert(beforeAuth.require_encrypted == 1);

        int p2c[2]{-1, -1};
        assert(::pipe(p2c) == 0);
        const pid_t pid = spawnChildMismatch(selfPath, p2c[0]);
        ::close(p2c[0]);
        writeU32(p2c[1], 0U);
        writeStr(p2c[1], addr);
        writeStr(p2c[1], "");
        writeStr(p2c[1], "");
        writeStr(p2c[1], pw);
        writeStr(p2c[1], selector);
        ::close(p2c[1]);

        int status = 0;
        assert(::waitpid(pid, &status, 0) == pid);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::fprintf(stderr, "FAIL: MODE-MISMATCH-A child exit=%d\n",
                         WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            std::abort();
        }
        // Prove the host actually received and rejected the plaintext handshake (never pass unreached).
        assert(waitUntil(3000, [&] {
            const HostStatus hs = hm_status();
            const HostAuthSnapshotV1 as = getAuthSnap();
            return hs.lastIssue == kHostFailureHandshake && as.epoch > beforeAuth.epoch;
        }));
        const HostStatus afterStatus = hm_status();
        const HostAuthSnapshotV1 afterAuth = getAuthSnap();
        const HostPerfSnapshotV1 afterPerf = getPerfSnap();
        assert(afterStatus.lastIssue == kHostFailureHandshake);
        assert(afterStatus.sessions == 0 && afterStatus.sent == 0);
        assert(afterStatus.phase == RECONNECTING || afterStatus.phase == 2);
        assert(afterAuth.epoch > beforeAuth.epoch);
        assert(afterAuth.encrypted == 0 && afterAuth.peer_present == 0);
        assert(afterPerf.tx_admitted == 0 && afterPerf.tx_attempts == 0 && afterPerf.tx_ok == 0);
        assert(txObs.calls.load() == 0);

        hm_close();
        hm_set_tx_observer(nullptr, nullptr);
    }

    // Case B: Encrypted Pinned client (method=1) rejects plaintext LAN host (method=0).
    {
        const uint16_t port = findFreePort();
        const std::string addr = std::string("127.0.0.1:") + std::to_string(port);
        TxObsState txObs;
        hm_set_tx_observer(&onTxObs, &txObs);

        assert(hm_begin(0, addr.c_str(), "", "", "", 640, 360, false, selector, 30) == 0);
        const std::string pw = readHmText(0);
        assert(hm_arm());
        hm_set_capture_gen(301ULL);
        hm_started();
        const auto probe = makeH264Card("PROBE-MM-B");
        assert(!hm_frame_tagged(264, probe.data(), probe.size(), 0, true, 301ULL, hm_current_epoch()));
        assert(hm_activate(false));
        assert(waitUntil(3000, [] { return getAuthSnap().phase == 2; }));

        const HostStatus beforeStatus = hm_status();
        const HostAuthSnapshotV1 beforeAuth = getAuthSnap();
        assert(beforeStatus.lastIssue == 0 && beforeStatus.sessions == 0);
        assert(beforeAuth.require_encrypted == 0);

        int p2c[2]{-1, -1};
        assert(::pipe(p2c) == 0);
        const pid_t pid = spawnChildMismatch(selfPath, p2c[0]);
        ::close(p2c[0]);
        writeU32(p2c[1], 1U);
        writeStr(p2c[1], addr);
        writeStr(p2c[1], hostPk);
        writeStr(p2c[1], hostId);
        writeStr(p2c[1], pw);
        writeStr(p2c[1], selector);
        ::close(p2c[1]);

        int status = 0;
        assert(::waitpid(pid, &status, 0) == pid);
        if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            std::fprintf(stderr, "FAIL: MODE-MISMATCH-B child exit=%d\n",
                         WIFEXITED(status) ? WEXITSTATUS(status) : -1);
            std::abort();
        }
        assert(waitUntil(3000, [&] {
            const HostStatus hs = hm_status();
            const HostAuthSnapshotV1 as = getAuthSnap();
            return (hs.lastIssue == kHostFailureDisconnected || hs.lastIssue == kHostFailureHandshake) &&
                   as.epoch > beforeAuth.epoch;
        }));
        const HostStatus afterStatus = hm_status();
        const HostAuthSnapshotV1 afterAuth = getAuthSnap();
        const HostPerfSnapshotV1 afterPerf = getPerfSnap();
        assert(afterStatus.sessions == 0 && afterStatus.sent == 0);
        assert(afterAuth.epoch > beforeAuth.epoch);
        assert(afterAuth.encrypted == 0 && afterAuth.peer_present == 0);
        assert(afterPerf.tx_admitted == 0 && afterPerf.tx_attempts == 0 && afterPerf.tx_ok == 0);
        assert(txObs.calls.load() == 0);

        hm_close();
        hm_set_tx_observer(nullptr, nullptr);
    }
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "--child-receiver") == 0) {
        assert(argc == 4);
        const int toParentFd = std::atoi(argv[2]);
        const int fromParentFd = std::atoi(argv[3]);
        return childReceiverMain(toParentFd, fromParentFd);
    }
    if (argc >= 2 && std::strcmp(argv[1], "--child-mismatch") == 0) {
        assert(argc == 3);
        const int fromParentFd = std::atoi(argv[2]);
        return childMismatchMain(fromParentFd);
    }

    const std::string selfPath = resolveSelfPath(argc > 0 ? argv[0] : nullptr);

    // Verify default build keeps queue-age policy OFF.
    assert(!ctrl_queue_age_enabled());

    const std::string tmpDir = std::string("/data/local/tmp/hmdesk-bridge-id-") + std::to_string(::getpid());
    ::mkdir(tmpDir.c_str(), 0700);

    runUnattendedScenario(selfPath, 0, false, "", "LAN-H264", true);
    runUnattendedScenario(selfPath, 0, true, "", "LAN-VP8", false);
    runUnattendedScenario(selfPath, 1, false, tmpDir.c_str(), "PIN-H264", false);
    runUnattendedScenario(selfPath, 1, true, tmpDir.c_str(), "PIN-VP8", false);
    runModeMismatchScenario(selfPath, tmpDir.c_str());

    const std::string idFile = tmpDir + "/host-v1.identity";
    ::unlink(idFile.c_str());
    ::rmdir(tmpDir.c_str());

    std::printf(
        "PASS: test_r1_r3_bridge (dual-process execv: LAN-H264, LAN-VP8, PIN-H264, PIN-VP8, MODE-MISMATCH-BIDIR, IN-PROC-BUSY)\n");
    return 0;
}
