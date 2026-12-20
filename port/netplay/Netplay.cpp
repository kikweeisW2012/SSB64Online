/*
 * Online VS Mode, automatic.
 *
 * How it plays: there is no online menu. Once the player enters VS Mode, the
 * instance finds the other instances in the background. Each machine shows
 * the solo character select, and each player picks one fighter.
 *
 * Two modes:
 *   Online 1v1  - 2 players, stock rules.
 *   Online FFA  - 4 players, 3 minute timed, no items.
 *
 * Pairing, in order:
 *   1. Same-machine channel: a small file (netplay.channel) next to the exe
 *      that every instance on this PC opens at the same time. No network
 *      permission and no sockets are needed. It holds up to 4 players.
 *   2. LAN discovery: multicast/broadcast probes on UDP 25999 for players on
 *      other PCs. All players on the LAN see each other, sort by instance id
 *      and take the lowest 2 (1v1) or 4 (FFA) players. The lowest id is host.
 *
 * The battle then runs on the engine's own peer transport (sys/netpeer.c)
 * with the tick-0 barrier. For FFA the host relays the other clients' inputs
 * so every machine sees all four seats on the same tick.
 */

#include "Netplay.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <process.h>
#include <share.h>
#include <sys/stat.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <ctime>

#include "port_log.h"

/* Decomp C surface used by this module. */
extern "C" {
int syNetPeerStartOnlineSession(int local_player, int remote_player, const char *bind_address,
                                const char *peer_address, int is_host, unsigned int input_delay);
int syNetPeerStartOnlineSessionMulti(int local_player, int player_count, const char *bind_address,
                                     int is_host, unsigned int input_delay, int peer_count,
                                     const int *peer_players, const char *const *peer_addresses);
int syNetPeerIsOnlineSessionActive(void);
void syNetPeerStopOnlineSession(void);
void syNetInputGetLocalPad(unsigned short *out_buttons, signed char *out_stick_x, signed char *out_stick_y);
void syNetInputSetLocalPadDevice(int device);
void syNetInputSetRelayPad(int device, unsigned short buttons, signed char stick_x, signed char stick_y);
void syUtilsSetRandomSeed(int seed);
}

namespace ssb64::netplay {
namespace {

#ifdef _WIN32
using Socket = SOCKET;
using SockLen = int;
constexpr Socket kBadSocket = INVALID_SOCKET;
#else
using Socket = int;
using SockLen = socklen_t;
constexpr Socket kBadSocket = -1;
#endif

constexpr int kMaxPlayers = 4;
constexpr unsigned short kDiscoveryPort = 25999;
constexpr const char *kDiscoveryGroup = "239.255.64.64";
constexpr unsigned short kGamePortBase = 26000;
/* Keep the old client port constant name for the 1v1 legacy path. */
constexpr unsigned short kHostGamePort = 26000;
constexpr unsigned short kClientGamePort = 26001;
constexpr unsigned short kProtocolVersion = 1;
constexpr unsigned short kProbeVersion = 2;
constexpr int kProbeIntervalFrames = 10;
constexpr int kProbeBytes = 24;
constexpr int kInputDelayFrames = 0;

/* Same-machine channel: header plus four 32-byte slots. Every instance on
 * this PC maps the same file in the game folder, so no socket and no
 * firewall rule is needed. */
constexpr const char *kChannelPath = "netplay.channel";
constexpr int kChannelBytes = 8 + kMaxPlayers * 32;
constexpr int kSlotBase = 8;
constexpr int kSlotSize = 32;
constexpr int kSlotOffsetId = 0;
constexpr int kSlotOffsetHeartbeat = 4;
constexpr int kSlotOffsetSeed = 8;
constexpr int kSlotOffsetButtons = 12;
constexpr int kSlotOffsetStickX = 14;
constexpr int kSlotOffsetStickY = 15;
constexpr int kSlotOffsetFighter = 16;
constexpr int kSlotOffsetReady = 17;
constexpr int kSlotOffsetMode = 18;
constexpr int kSlotOffsetTime = 20;
constexpr int kChannelStaleSeconds = 10;
constexpr int kSlotStaleSeconds = 5;
/* A paired peer that sends nothing for three seconds is gone. */
constexpr unsigned kPeerTimeoutFrames = 180;

/* Starter stage pool, same order the local VS random picker uses. Values are
 * nGRKind: Castle 0, Sector 1, Jungle 2, Zebes 3, Hyrule 4, Yoster 5,
 * Pupupu 6, Yamabuki 7, Last 16, Metal 13, Zako 14. */
constexpr int kStagePool[] = { 0, 1, 2, 3, 4, 5, 6, 7, 16, 13, 14 };
constexpr int kStagePoolCount = static_cast<int>(sizeof(kStagePool) / sizeof(kStagePool[0]));

struct OnlineMember {
    bool active;
    unsigned id;
    int seat;
    int slot; /* channel slot for same-machine, -1 for LAN */
    unsigned fighter; /* fighter kind + 1 */
    bool ready;
    unsigned seed;
    sockaddr_in address; /* battle address (IP + port) */
};

struct ChannelSlotInfo {
    bool alive;
    unsigned id;
    unsigned seed;
    unsigned short buttons;
    signed char stick_x;
    signed char stick_y;
    unsigned fighter;
    bool ready;
    int mode;
};

struct LanPeer {
    bool used;
    unsigned id;
    int mode;
    unsigned seed;
    unsigned fighter;
    bool ready;
    sockaddr_in address; /* IP from the probe; port is fixed per seat */
    unsigned lastFrame;
};

bool sNetStackReady = false;
/* Online is opt-in: only the VS Mode "Online" choice turns pairing on. */
bool sOnlineMode = false;
bool sOnlineFFA = false;
bool sChannelTried = false;
unsigned sInstanceId = 0;
unsigned sFrameCount = 0;

bool sPaired = false;
bool sPairOverChannel = false;
bool sIsHost = false;
int sLocalSeat = 0;
int sGroupCount = 0;
OnlineMember sMembers[kMaxPlayers];
unsigned sSharedSeed = 0;
/* Fighter + 1, 0 while this machine has not confirmed a fighter yet. */
unsigned sLocalFighter = 0;
bool sLocalReady = false;
bool sPeerLostEvent = false;
bool sReturnToOnlineAfterBattle = false;

FILE *sChannelFile = nullptr;
int sSlot = -1;
ChannelSlotInfo sChannelInfo[kMaxPlayers];
unsigned sSlotLastHeartbeat[kMaxPlayers];
int sSlotHeartbeatChanges[kMaxPlayers];
unsigned sSlotLastActivity[kMaxPlayers];

LanPeer sLanPeers[8];

Socket sListenSocket = kBadSocket;
Socket sAnnounceSocket = kBadSocket;

/* ── small helpers ───────────────────────────────────────────────────────── */

int TargetPlayers() {
    return sOnlineFFA ? kMaxPlayers : 2;
}

int LocalMode() {
    return sOnlineFFA ? 1 : 0;
}

void WriteU16(unsigned char *buffer, unsigned short value) {
    buffer[0] = static_cast<unsigned char>((value >> 8) & 0xFF);
    buffer[1] = static_cast<unsigned char>(value & 0xFF);
}

void WriteU32(unsigned char *buffer, unsigned value) {
    buffer[0] = static_cast<unsigned char>((value >> 24) & 0xFF);
    buffer[1] = static_cast<unsigned char>((value >> 16) & 0xFF);
    buffer[2] = static_cast<unsigned char>((value >> 8) & 0xFF);
    buffer[3] = static_cast<unsigned char>(value & 0xFF);
}

unsigned ReadU16(const unsigned char *buffer) {
    return (static_cast<unsigned>(buffer[0]) << 8) | static_cast<unsigned>(buffer[1]);
}

unsigned ReadU32(const unsigned char *buffer) {
    return (static_cast<unsigned>(buffer[0]) << 24) | (static_cast<unsigned>(buffer[1]) << 16) |
           (static_cast<unsigned>(buffer[2]) << 8) | static_cast<unsigned>(buffer[3]);
}

bool HasMagic(const unsigned char *packet) {
    return (packet[0] == 'S') && (packet[1] == 'S') && (packet[2] == '6') && (packet[3] == '4');
}

unsigned MakeInstanceId() {
    std::uint64_t seed =
        static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef _WIN32
    seed ^= static_cast<std::uint64_t>(_getpid()) * 0x9E3779B97F4A7C15ULL;
#else
    seed ^= static_cast<std::uint64_t>(getpid()) * 0x9E3779B97F4A7C15ULL;
#endif
    seed ^= seed >> 33;
    seed *= 0xFF51AFD7ED558CCDULL;
    seed ^= seed >> 33;
    unsigned id = static_cast<unsigned>(seed & 0x7FFFFFFFU);
    return (id != 0) ? id : 1U;
}

unsigned MakeSeed() {
    unsigned seed = static_cast<unsigned>(
        std::chrono::steady_clock::now().time_since_epoch().count() & 0x7FFFFFFFU);
    return (seed != 0) ? seed : 1U;
}

unsigned NowSeconds() {
    return static_cast<unsigned>(std::time(nullptr));
}

void CloseSocketHandle(Socket socket) {
#ifdef _WIN32
    if (socket != kBadSocket) {
        closesocket(socket);
    }
#else
    if (socket != kBadSocket) {
        close(socket);
    }
#endif
}

bool EnsureNetStack() {
    if (sNetStackReady) {
        return true;
    }
#ifdef _WIN32
    WSADATA data;
    if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
        return false;
    }
#endif
    sNetStackReady = true;
    return true;
}

/* Everything here runs inside the game frame, so no socket may ever wait for
 * a packet: a blocking recvfrom stops the whole game. */
bool SetNonBlocking(Socket socket) {
#ifdef _WIN32
    u_long nonblocking = 1;
    return ioctlsocket(socket, FIONBIO, &nonblocking) == 0;
#else
    int flags = fcntl(socket, F_GETFL, 0);
    if (flags < 0) {
        return false;
    }
    return fcntl(socket, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

void ClearMembers() {
    std::memset(sMembers, 0, sizeof(sMembers));
    sGroupCount = 0;
}

void SetMemberAddress(OnlineMember &member, unsigned ip_host_order, int seat) {
    std::memset(&member.address, 0, sizeof(member.address));
    member.address.sin_family = AF_INET;
    member.address.sin_addr.s_addr = htonl(ip_host_order);
    member.address.sin_port = htons(static_cast<unsigned short>(kGamePortBase + seat));
}

void SetMemberFromSelf(OnlineMember &member, int seat) {
    std::memset(&member, 0, sizeof(member));
    member.active = true;
    member.id = sInstanceId;
    member.seat = seat;
    member.slot = sSlot;
    member.fighter = sLocalFighter;
    member.ready = sLocalReady;
    member.seed = sSharedSeed;
    SetMemberAddress(member, INADDR_LOOPBACK, seat);
}

void SetMemberFromChannel(OnlineMember &member, const ChannelSlotInfo &info, int seat, int slot) {
    std::memset(&member, 0, sizeof(member));
    member.active = true;
    member.id = info.id;
    member.seat = seat;
    member.slot = slot;
    member.fighter = info.fighter;
    member.ready = info.ready;
    member.seed = info.seed;
    SetMemberAddress(member, INADDR_LOOPBACK, seat);
}

OnlineMember *FindMemberBySeat(int seat) {
    for (int i = 0; i < kMaxPlayers; i++) {
        if (sMembers[i].active && (sMembers[i].seat == seat)) {
            return &sMembers[i];
        }
    }
    return nullptr;
}

void LogIp(char *out, size_t out_size, const sockaddr_in &address) {
    inet_ntop(AF_INET, const_cast<in_addr *>(&address.sin_addr), out, static_cast<socklen_t>(out_size));
}

/* ── same-machine channel ────────────────────────────────────────────────── */

int SlotBase(int slot) {
    return kSlotBase + (slot * kSlotSize);
}

bool ReadChannel(unsigned char *buffer) {
    if (sChannelFile == nullptr) {
        return false;
    }
    if (std::fseek(sChannelFile, 0, SEEK_SET) != 0) {
        return false;
    }
    std::memset(buffer, 0, kChannelBytes);
    size_t got = std::fread(buffer, 1, kChannelBytes, sChannelFile);
    std::fflush(sChannelFile);
    return got == static_cast<size_t>(kChannelBytes);
}

void ResetChannelContent() {
    unsigned char buffer[kChannelBytes];
    std::memset(buffer, 0, sizeof(buffer));
    WriteU32(buffer, 0x53533634U); /* "SS64" */
    WriteU32(buffer + 4, kProtocolVersion);
    std::fseek(sChannelFile, 0, SEEK_SET);
    std::fwrite(buffer, 1, sizeof(buffer), sChannelFile);
    std::fflush(sChannelFile);
}

void WriteChannelSlot(unsigned short buttons, signed char stick_x, signed char stick_y) {
    unsigned char slot[kSlotSize];
    const int base = SlotBase(sSlot);

    if ((sChannelFile == nullptr) || (sSlot < 0) || (sSlot >= kMaxPlayers)) {
        return;
    }
    std::memset(slot, 0, sizeof(slot));
    WriteU32(slot + kSlotOffsetId, sInstanceId);
    WriteU32(slot + kSlotOffsetHeartbeat, sFrameCount);
    WriteU32(slot + kSlotOffsetSeed, static_cast<unsigned>(sSharedSeed));
    WriteU16(slot + kSlotOffsetButtons, buttons);
    slot[kSlotOffsetStickX] = static_cast<unsigned char>(stick_x);
    slot[kSlotOffsetStickY] = static_cast<unsigned char>(stick_y);
    slot[kSlotOffsetFighter] = static_cast<unsigned char>(sLocalFighter & 0xFF);
    slot[kSlotOffsetReady] = sLocalReady ? 1 : 0;
    slot[kSlotOffsetMode] = static_cast<unsigned char>(LocalMode());
    WriteU32(slot + kSlotOffsetTime, NowSeconds());

    if (std::fseek(sChannelFile, base, SEEK_SET) != 0) {
        return;
    }
    std::fwrite(slot, 1, sizeof(slot), sChannelFile);
    std::fflush(sChannelFile);
}

bool ChannelFileIsStale() {
    struct stat info;
    if (stat(kChannelPath, &info) != 0) {
        return true;
    }
    return (std::time(nullptr) - static_cast<long>(info.st_mtime)) > kChannelStaleSeconds;
}

bool IsSlotClaimable(const unsigned char *buffer, int slot) {
    const int base = SlotBase(slot);
    const unsigned id = ReadU32(buffer + base + kSlotOffsetId);
    if ((id == 0) || (id == sInstanceId)) {
        return true;
    }
    const unsigned stamp = ReadU32(buffer + base + kSlotOffsetTime);
    if (stamp != 0) {
        const long age = static_cast<long>(NowSeconds()) - static_cast<long>(stamp);
        if ((age > kSlotStaleSeconds) || (age < -kSlotStaleSeconds)) {
            return true;
        }
    }
    return false;
}

/* Opens the channel and claims one free slot. Returns false when four other
 * players own every slot. */
bool OpenChannel() {
    unsigned char buffer[kChannelBytes];

    if (ChannelFileIsStale()) {
        std::remove(kChannelPath);
    }
#ifdef _WIN32
    sChannelFile = _fsopen(kChannelPath, "r+b", _SH_DENYNO);
    if (sChannelFile == nullptr) {
        sChannelFile = _fsopen(kChannelPath, "w+b", _SH_DENYNO);
        if (sChannelFile != nullptr) {
            ResetChannelContent();
        }
    }
#else
    sChannelFile = std::fopen(kChannelPath, "r+b");
    if (sChannelFile == nullptr) {
        sChannelFile = std::fopen(kChannelPath, "w+b");
        if (sChannelFile != nullptr) {
            ResetChannelContent();
        }
    }
#endif
    if (sChannelFile == nullptr) {
        port_log("netplay: channel file unavailable\n");
        return false;
    }
    if ((ReadChannel(buffer) == false) || (ReadU32(buffer) != 0x53533634U)) {
        ResetChannelContent();
        ReadChannel(buffer);
    }

    sSlot = -1;
    for (int tries = 0; tries < 12; tries++) {
        int free_slot = -1;
        for (int i = 0; i < kMaxPlayers; i++) {
            if (ReadU32(buffer + SlotBase(i) + kSlotOffsetId) == sInstanceId) {
                sSlot = i;
                break;
            }
        }
        if (sSlot >= 0) {
            break;
        }
        for (int i = 0; i < kMaxPlayers; i++) {
            if (IsSlotClaimable(buffer, i)) {
                free_slot = i;
                break;
            }
        }
        if (free_slot < 0) {
            break;
        }
        {
            unsigned char id_only[kSlotSize];
            std::memset(id_only, 0, sizeof(id_only));
            WriteU32(id_only + kSlotOffsetId, sInstanceId);
            WriteU32(id_only + kSlotOffsetTime, NowSeconds());
            if (std::fseek(sChannelFile, SlotBase(free_slot), SEEK_SET) != 0) {
                break;
            }
            std::fwrite(id_only, 1, sizeof(id_only), sChannelFile);
            std::fflush(sChannelFile);
        }
        ReadChannel(buffer);
        if (ReadU32(buffer + SlotBase(free_slot) + kSlotOffsetId) == sInstanceId) {
            sSlot = free_slot;
            break;
        }
    }
    if (sSlot < 0) {
        std::fclose(sChannelFile);
        sChannelFile = nullptr;
        return false;
    }
    for (int i = 0; i < kMaxPlayers; i++) {
        sSlotLastHeartbeat[i] = 0;
        sSlotHeartbeatChanges[i] = 0;
        sSlotLastActivity[i] = sFrameCount;
    }
    WriteChannelSlot(0, 0, 0);
    port_log("netplay: channel open slot=%d id=%u mode=%s\n", sSlot, sInstanceId,
             sOnlineFFA ? "ffa" : "1v1");
    return true;
}

/* Reads every slot and marks which peers are alive. A slot counts as a live
 * player once its heartbeat moves and stays fresh; leftovers from a closed
 * run time out and are ignored. */
void PollChannelSlots() {
    unsigned char buffer[kChannelBytes];
    const unsigned now = NowSeconds();

    std::memset(sChannelInfo, 0, sizeof(sChannelInfo));
    if ((sChannelFile == nullptr) || (sSlot < 0) || (ReadChannel(buffer) == false)) {
        return;
    }
    for (int i = 0; i < kMaxPlayers; i++) {
        const int base = SlotBase(i);
        ChannelSlotInfo &info = sChannelInfo[i];

        if (i == sSlot) {
            continue;
        }
        const unsigned id = ReadU32(buffer + base + kSlotOffsetId);
        if ((id == 0) || (id == sInstanceId)) {
            sSlotHeartbeatChanges[i] = 0;
            continue;
        }
        const unsigned stamp = ReadU32(buffer + base + kSlotOffsetTime);
        const long age = static_cast<long>(now) - static_cast<long>(stamp);
        const bool fresh = (stamp != 0) && (age <= kSlotStaleSeconds) && (age >= -kSlotStaleSeconds);
        if (!fresh) {
            sSlotHeartbeatChanges[i] = 0;
            continue;
        }
        const unsigned heartbeat = ReadU32(buffer + base + kSlotOffsetHeartbeat);
        if (heartbeat != sSlotLastHeartbeat[i]) {
            sSlotLastHeartbeat[i] = heartbeat;
            sSlotHeartbeatChanges[i]++;
            sSlotLastActivity[i] = sFrameCount;
        }
        if ((sFrameCount - sSlotLastActivity[i]) > kPeerTimeoutFrames) {
            sSlotHeartbeatChanges[i] = 0;
        }
        info.alive = (sSlotHeartbeatChanges[i] >= 2) &&
                     ((sFrameCount - sSlotLastActivity[i]) <= kPeerTimeoutFrames);
        info.id = id;
        info.seed = ReadU32(buffer + base + kSlotOffsetSeed);
        info.buttons = static_cast<unsigned short>(ReadU16(buffer + base + kSlotOffsetButtons));
        info.stick_x = static_cast<signed char>(buffer[base + kSlotOffsetStickX]);
        info.stick_y = static_cast<signed char>(buffer[base + kSlotOffsetStickY]);
        info.fighter = static_cast<unsigned>(buffer[base + kSlotOffsetFighter]);
        info.ready = (buffer[base + kSlotOffsetReady] != 0);
        info.mode = static_cast<int>(buffer[base + kSlotOffsetMode]);
    }
}

void SetLocalPadDevice() {
    /* Every window reads its own local input from hardware device 0. The match
     * seat is not a pad port; focus handling blocks unfocused windows. */
    syNetInputSetLocalPadDevice(0);
}

void PairChannel(const int host_slot) {
    const int target = TargetPlayers();
    const int my_mode = LocalMode();

    ClearMembers();
    sPaired = true;
    sPairOverChannel = true;
    sLocalSeat = sOnlineFFA ? sSlot : (sSlot & 1);
    sIsHost = (sLocalSeat == 0);
    sGroupCount = target;

    if (sOnlineFFA) {
        for (int i = 0; i < kMaxPlayers; i++) {
            if (i == sSlot) {
                SetMemberFromSelf(sMembers[i], i);
            } else if (sChannelInfo[i].alive && (sChannelInfo[i].mode == my_mode)) {
                SetMemberFromChannel(sMembers[i], sChannelInfo[i], i, i);
            }
        }
    } else {
        const int peer_slot = sSlot ^ 1;
        const int peer_seat = sLocalSeat ^ 1;

        SetMemberFromSelf(sMembers[sLocalSeat], sLocalSeat);
        if (sChannelInfo[peer_slot].alive && (sChannelInfo[peer_slot].mode == my_mode)) {
            SetMemberFromChannel(sMembers[peer_seat], sChannelInfo[peer_slot], peer_seat, peer_slot);
        }
    }
    if (sIsHost) {
        if (sSharedSeed == 0) {
            sSharedSeed = static_cast<int>(MakeSeed());
        }
        for (int i = 0; i < kMaxPlayers; i++) {
            if (sMembers[i].active && (sMembers[i].seat == sLocalSeat)) {
                sMembers[i].seed = static_cast<unsigned>(sSharedSeed);
            }
        }
        WriteChannelSlot(0, 0, 0);
    } else {
        const unsigned host_seed = sChannelInfo[host_slot].seed;
        if (host_seed != 0) {
            sSharedSeed = static_cast<int>(host_seed);
        }
        for (int i = 0; i < kMaxPlayers; i++) {
            if (sMembers[i].active && (sMembers[i].seat == sLocalSeat)) {
                sMembers[i].seed = static_cast<unsigned>(sSharedSeed);
            }
        }
    }
    SetLocalPadDevice();
    port_log("netplay: paired channel mode=%s slot=%d seat=%d host=%d players=%d id=%u\n",
             sOnlineFFA ? "ffa" : "1v1", sSlot, sLocalSeat, sIsHost ? 1 : 0, sGroupCount, sInstanceId);
}

bool UpdateChannelMembers(int host_slot) {
    const int my_mode = LocalMode();
    bool ok = true;

    for (int i = 0; i < kMaxPlayers; i++) {
        OnlineMember &member = sMembers[i];
        if (member.active == false) {
            continue;
        }
        if (member.seat == sLocalSeat) {
            member.fighter = sLocalFighter;
            member.ready = sLocalReady;
            member.seed = static_cast<unsigned>(sSharedSeed);
            continue;
        }
        const int slot = member.slot;
        if ((slot < 0) || (slot >= kMaxPlayers)) {
            ok = false;
            break;
        }
        if ((sChannelInfo[slot].alive == false) || (sChannelInfo[slot].id != member.id) ||
            (sChannelInfo[slot].mode != my_mode)) {
            ok = false;
            break;
        }
        member.fighter = sChannelInfo[slot].fighter;
        member.ready = sChannelInfo[slot].ready;
        member.seed = sChannelInfo[slot].seed;
    }
    if (sIsHost == false) {
        const unsigned host_seed = sChannelInfo[host_slot].seed;
        if (host_seed != 0) {
            sSharedSeed = static_cast<int>(host_seed);
            for (int i = 0; i < kMaxPlayers; i++) {
                if (sMembers[i].active && (sMembers[i].seat == sLocalSeat)) {
                    sMembers[i].seed = host_seed;
                }
            }
        }
    }
    return ok;
}

void HandlePeerLost();

/* TRUE when the channel owns matchmaking this tick (paired or waiting for
 * more same-machine players). FALSE when no same-machine peer is searching,
 * so the caller can try LAN discovery. */
bool UpdateChannelMatch() {
    const int target = TargetPlayers();
    const int my_mode = LocalMode();

    PollChannelSlots();
    if (sOnlineFFA) {
        bool all_slots = true;
        for (int i = 0; i < kMaxPlayers; i++) {
            if (i == sSlot) {
                continue;
            }
            if ((sChannelInfo[i].alive == false) || (sChannelInfo[i].mode != my_mode)) {
                all_slots = false;
                break;
            }
        }
        if (all_slots && (target == kMaxPlayers)) {
            if (sPaired == false) {
                PairChannel(0);
            } else if (UpdateChannelMembers(0) == false) {
                HandlePeerLost();
                return true;
            }
            return true;
        }
        if (sPaired) {
            HandlePeerLost();
            return true;
        }
        for (int i = 0; i < kMaxPlayers; i++) {
            if ((i != sSlot) && sChannelInfo[i].alive && (sChannelInfo[i].mode == my_mode)) {
                return true;
            }
        }
        return false;
    }
    {
        const int peer_slot = sSlot ^ 1;
        const int host_slot = sSlot & ~1;

        if ((sChannelInfo[peer_slot].alive != false) && (sChannelInfo[peer_slot].mode == my_mode)) {
            if (sPaired == false) {
                PairChannel(host_slot);
            } else if (UpdateChannelMembers(host_slot) == false) {
                HandlePeerLost();
                return true;
            }
            return true;
        }
        if (sPaired) {
            HandlePeerLost();
            return true;
        }
        return false;
    }
}

/* ── LAN discovery ───────────────────────────────────────────────────────── */

void CloseDiscovery() {
    CloseSocketHandle(sListenSocket);
    CloseSocketHandle(sAnnounceSocket);
    sListenSocket = kBadSocket;
    sAnnounceSocket = kBadSocket;
}

bool OpenDiscovery() {
    int reuse = 1;

    if (!EnsureNetStack()) {
        return false;
    }
    if ((sListenSocket != kBadSocket) && (sAnnounceSocket != kBadSocket)) {
        return true;
    }
    sListenSocket = socket(AF_INET, SOCK_DGRAM, 0);
    sAnnounceSocket = socket(AF_INET, SOCK_DGRAM, 0);
    if ((sListenSocket == kBadSocket) || (sAnnounceSocket == kBadSocket)) {
        CloseDiscovery();
        return false;
    }
    setsockopt(sListenSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
    setsockopt(sAnnounceSocket, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
    setsockopt(sAnnounceSocket, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&reuse), sizeof(reuse));
    if ((SetNonBlocking(sListenSocket) == false) || (SetNonBlocking(sAnnounceSocket) == false)) {
        CloseDiscovery();
        return false;
    }

    sockaddr_in listen_addr{};
    listen_addr.sin_family = AF_INET;
    listen_addr.sin_port = htons(kDiscoveryPort);
    listen_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sListenSocket, reinterpret_cast<sockaddr *>(&listen_addr), sizeof(listen_addr)) != 0) {
        CloseDiscovery();
        return false;
    }
    sockaddr_in announce_addr{};
    announce_addr.sin_family = AF_INET;
    announce_addr.sin_port = 0;
    announce_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sAnnounceSocket, reinterpret_cast<sockaddr *>(&announce_addr), sizeof(announce_addr)) != 0) {
        CloseDiscovery();
        return false;
    }
    ip_mreq group{};
    inet_pton(AF_INET, kDiscoveryGroup, &group.imr_multiaddr);
    group.imr_interface.s_addr = htonl(INADDR_ANY);
    setsockopt(sListenSocket, IPPROTO_IP, IP_ADD_MEMBERSHIP, reinterpret_cast<const char *>(&group), sizeof(group));
    int ttl = 1;
    int loop = 1;
    setsockopt(sAnnounceSocket, IPPROTO_IP, IP_MULTICAST_TTL, reinterpret_cast<const char *>(&ttl), sizeof(ttl));
    setsockopt(sAnnounceSocket, IPPROTO_IP, IP_MULTICAST_LOOP, reinterpret_cast<const char *>(&loop), sizeof(loop));
    return true;
}

void SendProbe(Socket from, const sockaddr_in &target, bool is_reply) {
    unsigned char packet[kProbeBytes] = { 0 };
    packet[0] = 'S';
    packet[1] = 'S';
    packet[2] = '6';
    packet[3] = '4';
    WriteU16(packet + 4, kProbeVersion);
    WriteU32(packet + 6, sInstanceId);
    packet[10] = is_reply ? 1 : 0;
    packet[11] = static_cast<unsigned char>(LocalMode());
    WriteU32(packet + 12, sIsHost ? static_cast<unsigned>(sSharedSeed) : 0);
    packet[16] = static_cast<unsigned char>(sLocalFighter & 0xFF);
    packet[17] = sLocalReady ? 1 : 0;
    sendto(from, reinterpret_cast<const char *>(packet), kProbeBytes, 0, reinterpret_cast<const sockaddr *>(&target),
           sizeof(target));
}

void SendProbes() {
    sockaddr_in target{};
    target.sin_family = AF_INET;
    target.sin_port = htons(kDiscoveryPort);
    inet_pton(AF_INET, kDiscoveryGroup, &target.sin_addr);
    SendProbe(sAnnounceSocket, target, false);
    target.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    SendProbe(sAnnounceSocket, target, false);
    target.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    SendProbe(sAnnounceSocket, target, false);
}

LanPeer *FindOrAddLanPeer(unsigned id) {
    LanPeer *free_peer = nullptr;
    for (int i = 0; i < static_cast<int>(sizeof(sLanPeers) / sizeof(sLanPeers[0])); i++) {
        if (sLanPeers[i].used && (sLanPeers[i].id == id)) {
            return &sLanPeers[i];
        }
        if ((sLanPeers[i].used == false) && (free_peer == nullptr)) {
            free_peer = &sLanPeers[i];
        }
    }
    if (free_peer != nullptr) {
        std::memset(free_peer, 0, sizeof(*free_peer));
        free_peer->used = true;
        free_peer->id = id;
    }
    return free_peer;
}

void HandleProbe(const unsigned char *packet, const sockaddr_in &from) {
    if ((!HasMagic(packet)) || (ReadU16(packet + 4) != kProbeVersion)) {
        return;
    }
    const unsigned id = ReadU32(packet + 6);
    if ((id == 0) || (id == sInstanceId)) {
        return;
    }
    const int mode = static_cast<int>(packet[11]);
    if (mode != LocalMode()) {
        return;
    }
    LanPeer *peer = FindOrAddLanPeer(id);
    if (peer == nullptr) {
        return;
    }
    peer->mode = mode;
    peer->seed = ReadU32(packet + 12);
    peer->fighter = static_cast<unsigned>(packet[16]);
    peer->ready = (packet[17] != 0);
    peer->lastFrame = sFrameCount;
    peer->address = from;
    if (packet[10] == 0) {
        SendProbe(sAnnounceSocket, from, true);
    }
}

void DrainDiscovery() {
    unsigned char packet[kProbeBytes];
    sockaddr_in from{};

    for (int i = 0; i < 32; i++) {
        SockLen from_size = sizeof(from);
        int size = recvfrom(sListenSocket, reinterpret_cast<char *>(packet), sizeof(packet), 0,
                            reinterpret_cast<sockaddr *>(&from), &from_size);
        if (size != kProbeBytes) {
            break;
        }
        HandleProbe(packet, from);
    }
    for (int i = 0; i < 32; i++) {
        SockLen from_size = sizeof(from);
        int size = recvfrom(sAnnounceSocket, reinterpret_cast<char *>(packet), sizeof(packet), 0,
                            reinterpret_cast<sockaddr *>(&from), &from_size);
        if (size != kProbeBytes) {
            break;
        }
        HandleProbe(packet, from);
    }
}

struct GroupCandidate {
    unsigned id;
    bool is_self;
    int peer_index;
};

bool GroupMemberMatches(const GroupCandidate *group, int count) {
    for (int i = 0; i < count; i++) {
        bool found = false;
        for (int j = 0; j < kMaxPlayers; j++) {
            if (sMembers[j].active && (sMembers[j].id == group[i].id)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

void UpdateLanGroup() {
    const int target = TargetPlayers();
    const int my_mode = LocalMode();
    GroupCandidate candidates[1 + 8];
    int count = 0;

    candidates[count].id = sInstanceId;
    candidates[count].is_self = true;
    candidates[count].peer_index = -1;
    count++;

    for (int i = 0; i < static_cast<int>(sizeof(sLanPeers) / sizeof(sLanPeers[0])); i++) {
        LanPeer &peer = sLanPeers[i];
        if (peer.used == false) {
            continue;
        }
        if ((sFrameCount - peer.lastFrame) > kPeerTimeoutFrames) {
            peer.used = false;
            continue;
        }
        if ((peer.mode != my_mode) || (peer.id == sInstanceId)) {
            continue;
        }
        candidates[count].id = peer.id;
        candidates[count].is_self = false;
        candidates[count].peer_index = i;
        count++;
    }
    std::sort(candidates, candidates + count,
              [](const GroupCandidate &a, const GroupCandidate &b) { return a.id < b.id; });

    if (count < target) {
        if (sPaired) {
            HandlePeerLost();
        }
        return;
    }
    int self_index = -1;
    for (int i = 0; i < target; i++) {
        if (candidates[i].is_self) {
            self_index = i;
            break;
        }
    }
    if (self_index < 0) {
        /* Lower ids filled the group. Keep searching. */
        if (sPaired) {
            HandlePeerLost();
        }
        return;
    }
    if (sPaired) {
        if (GroupMemberMatches(candidates, target) == false) {
            HandlePeerLost();
            return;
        }
    } else {
        ClearMembers();
        sPaired = true;
        sPairOverChannel = false;
        sGroupCount = target;
        sLocalSeat = self_index;
        sIsHost = (self_index == 0);
        for (int i = 0; i < target; i++) {
            const GroupCandidate &candidate = candidates[i];
            OnlineMember &member = sMembers[i];

            std::memset(&member, 0, sizeof(member));
            member.active = true;
            member.id = candidate.id;
            member.seat = i;
            member.slot = -1;
            if (candidate.is_self) {
                member.fighter = sLocalFighter;
                member.ready = sLocalReady;
                member.seed = static_cast<unsigned>(sSharedSeed);
                SetMemberAddress(member, INADDR_LOOPBACK, i);
            } else {
                const LanPeer &peer = sLanPeers[candidate.peer_index];
                member.fighter = peer.fighter;
                member.ready = peer.ready;
                member.seed = peer.seed;
                std::memset(&member.address, 0, sizeof(member.address));
                member.address.sin_family = AF_INET;
                member.address.sin_addr = peer.address.sin_addr;
                member.address.sin_port = htons(static_cast<unsigned short>(kGamePortBase + i));
            }
        }
        if (sIsHost && (sSharedSeed == 0)) {
            sSharedSeed = static_cast<int>(MakeSeed());
        }
        SetLocalPadDevice();
        port_log("netplay: paired lan mode=%s seat=%d host=%d players=%d id=%u\n",
                 sOnlineFFA ? "ffa" : "1v1", sLocalSeat, sIsHost ? 1 : 0, sGroupCount, sInstanceId);
    }
    /* Refresh per-member state from live peers. */
    for (int i = 0; i < target; i++) {
        const GroupCandidate &candidate = candidates[i];
        OnlineMember *member = FindMemberBySeat(i);
        if (member == nullptr) {
            continue;
        }
        if (candidate.is_self) {
            if (sIsHost && (sSharedSeed == 0)) {
                sSharedSeed = static_cast<int>(MakeSeed());
            }
            member->fighter = sLocalFighter;
            member->ready = sLocalReady;
            member->seed = static_cast<unsigned>(sSharedSeed);
        } else {
            const LanPeer &peer = sLanPeers[candidate.peer_index];
            member->fighter = peer.fighter;
            member->ready = peer.ready;
            member->seed = peer.seed;
            if ((sIsHost == false) && (i == 0) && (peer.seed != 0)) {
                sSharedSeed = static_cast<int>(peer.seed);
            }
        }
    }
}

void UpdateLanDiscovery() {
    if (OpenDiscovery() == false) {
        return;
    }
    if ((sFrameCount % kProbeIntervalFrames) == 1) {
        SendProbes();
    }
    DrainDiscovery();
    UpdateLanGroup();
}

/* ── peer state ──────────────────────────────────────────────────────────── */

void ClearPeerFields() {
    CloseDiscovery();
    sPaired = false;
    sPairOverChannel = false;
    sIsHost = false;
    sLocalSeat = 0;
    sGroupCount = 0;
    sSharedSeed = 0;
    sLocalFighter = 0;
    sLocalReady = false;
    ClearMembers();
}

/* Peer disappeared while Online: drop the group and keep searching. The CSS
 * sees the lost event, unreadies and shows the search message again. */
void ReleasePeer(const bool notify_lost) {
    const bool was_paired = sPaired;

    syNetPeerStopOnlineSession();
    ClearPeerFields();
    syNetInputSetLocalPadDevice(0);
    if (sChannelFile != nullptr) {
        WriteChannelSlot(0, 0, 0);
    }
    if (was_paired && notify_lost) {
        sPeerLostEvent = true;
        port_log("netplay: opponent lost, searching again\n");
    }
}

void HandlePeerLost() {
    ReleasePeer(true);
}

/* Drop every matchmaking and transport handle so the next Online press starts
 * from a clean search. */
void ResetOnlineMatch() {
    if (sChannelFile != nullptr) {
        if ((sSlot >= 0) && (sSlot < kMaxPlayers)) {
            unsigned char buffer[kChannelBytes];
            if (ReadChannel(buffer) != false) {
                if (ReadU32(buffer + SlotBase(sSlot) + kSlotOffsetId) == sInstanceId) {
                    unsigned char id_zero[4] = { 0, 0, 0, 0 };
                    if (std::fseek(sChannelFile, SlotBase(sSlot), SEEK_SET) == 0) {
                        std::fwrite(id_zero, 1, sizeof(id_zero), sChannelFile);
                        std::fflush(sChannelFile);
                    }
                }
            }
        }
        std::fclose(sChannelFile);
        sChannelFile = nullptr;
    }
    CloseDiscovery();
    ClearPeerFields();
    sSlot = -1;
    sChannelTried = false;
    sPeerLostEvent = false;
    sReturnToOnlineAfterBattle = false;
    std::memset(sLanPeers, 0, sizeof(sLanPeers));
    for (int i = 0; i < kMaxPlayers; i++) {
        sSlotLastHeartbeat[i] = 0;
        sSlotHeartbeatChanges[i] = 0;
        sSlotLastActivity[i] = sFrameCount;
    }
}

} // namespace

/* ── public API ──────────────────────────────────────────────────────────── */

void Init() {
    sInstanceId = MakeInstanceId();
    port_log("netplay: online matchmaking armed instance=%u\n", sInstanceId);
}

void Tick() {
    unsigned short buttons = 0;
    signed char stick_x = 0;
    signed char stick_y = 0;

    /* Local VS and every other mode never pair or relay. */
    if (sOnlineMode == false) {
        return;
    }
    syNetInputGetLocalPad(&buttons, &stick_x, &stick_y);

    /* Battle: netinput owns the seats. Put this machine's pad in the device
     * slot of its own seat so the snapshot netinput reads is the local pad. */
    if (syNetPeerIsOnlineSessionActive() != 0) {
        syNetInputSetRelayPad(sLocalSeat, buttons, stick_x, stick_y);
        return;
    }
    sFrameCount++;
    /* Matchmaking starts only after the player picks a fighter and readies.
     * Without a ready flag, drop any held pair and do not search. */
    if (sLocalReady == false) {
        if (sPaired) {
            ReleasePeer(false);
        }
        return;
    }
    if (sChannelTried == false) {
        /* One attempt only: the file stays open for the whole session. */
        sChannelTried = true;
        OpenChannel();
    }
    if (sPaired && (sPairOverChannel == false)) {
        UpdateLanDiscovery();
        return;
    }
    if (sChannelFile != nullptr) {
        WriteChannelSlot(buttons, stick_x, stick_y);
        if (UpdateChannelMatch() != false) {
            return;
        }
    }
    UpdateLanDiscovery();
}

void PrepareBattle() {
    if ((sOnlineMode == false) || (sPaired == false)) {
        return;
    }
    char bind_address[32];
    std::snprintf(bind_address, sizeof(bind_address), "0.0.0.0:%u",
                  static_cast<unsigned>(kGamePortBase + sLocalSeat));

    if (syNetPeerIsOnlineSessionActive() == 0) {
        if (sGroupCount == 2) {
            OnlineMember *peer = nullptr;
            for (int i = 0; i < kMaxPlayers; i++) {
                if (sMembers[i].active && (sMembers[i].seat != sLocalSeat)) {
                    peer = &sMembers[i];
                    break;
                }
            }
            if (peer == nullptr) {
                port_log("netplay: online session start failed: no peer\n");
                return;
            }
            char ip[32] = { 0 };
            char peer_address[32];
            LogIp(ip, sizeof(ip), peer->address);
            std::snprintf(peer_address, sizeof(peer_address), "%s:%u", ip,
                          static_cast<unsigned>(kGamePortBase + peer->seat));
            if (syNetPeerStartOnlineSession(sLocalSeat, peer->seat, bind_address, peer_address,
                                            sIsHost ? 1 : 0, kInputDelayFrames) == 0) {
                port_log("netplay: online session start failed bind=%s peer=%s\n", bind_address, peer_address);
                return;
            }
        } else {
            int peer_players[kMaxPlayers];
            char peer_addresses[kMaxPlayers][32];
            const char *peer_ptrs[kMaxPlayers];
            int peer_count = 0;

            for (int i = 0; i < kMaxPlayers; i++) {
                OnlineMember &member = sMembers[i];
                if ((member.active == false) || (member.seat == sLocalSeat)) {
                    continue;
                }
                char ip[32] = { 0 };
                LogIp(ip, sizeof(ip), member.address);
                std::snprintf(peer_addresses[peer_count], sizeof(peer_addresses[peer_count]), "%s:%u", ip,
                              static_cast<unsigned>(kGamePortBase + member.seat));
                peer_players[peer_count] = member.seat;
                peer_ptrs[peer_count] = peer_addresses[peer_count];
                peer_count++;
            }
            if (peer_count == 0) {
                port_log("netplay: online group session start failed: no peer\n");
                return;
            }
            if (syNetPeerStartOnlineSessionMulti(sLocalSeat, sGroupCount, bind_address, sIsHost ? 1 : 0,
                                                 kInputDelayFrames, peer_count, peer_players, peer_ptrs) == 0) {
                port_log("netplay: online group session start failed bind=%s peers=%d\n", bind_address, peer_count);
                return;
            }
        }
    }
    /* One seed on every machine: item spawns and every other random choice
     * then start from the same place. */
    syUtilsSetRandomSeed(sSharedSeed);
    port_log("netplay: battle armed mode=%s role=%s seat=%d players=%d seed=%d\n",
             (sOnlineFFA ? "ffa" : "1v1"), sIsHost ? "host" : "client", sLocalSeat,
             sGroupCount, sSharedSeed);
}

} // namespace ssb64::netplay

extern "C" void port_netplay_tick(void) {
    ssb64::netplay::Tick();
}

extern "C" void port_netplay_prepare_battle(void) {
    ssb64::netplay::PrepareBattle();
}

/* ── Online matchmaking surface used by the menus ────────────────────────── */

extern "C" void port_netplay_set_online_mode(int enabled) {
    using namespace ssb64::netplay;
    if (enabled != 0) {
        if (sOnlineMode == false) {
            ResetOnlineMatch();
            sOnlineMode = true;
            port_log("netplay: online mode on mode=%s searching\n", (sOnlineFFA ? "ffa" : "1v1"));
        }
        return;
    }
    if (sOnlineMode != false) {
        port_log("netplay: online mode off\n");
    }
    sOnlineMode = false;
    syNetPeerStopOnlineSession();
    ResetOnlineMatch();
    syNetInputSetLocalPadDevice(0);
}

extern "C" int port_netplay_is_online_mode(void) {
    using namespace ssb64::netplay;
    return sOnlineMode ? 1 : 0;
}

extern "C" void port_netplay_set_online_ffa(int enabled) {
    using namespace ssb64::netplay;
    const bool ffa = (enabled != 0);
    if (sOnlineFFA == ffa) {
        return;
    }
    sOnlineFFA = ffa;
    port_log("netplay: online mode set %s\n", sOnlineFFA ? "ffa" : "1v1");
    if (sOnlineMode) {
        ResetOnlineMatch();
    }
}

extern "C" int port_netplay_is_online_ffa(void) {
    using namespace ssb64::netplay;
    return sOnlineFFA ? 1 : 0;
}

extern "C" int port_netplay_online_is_paired(void) {
    using namespace ssb64::netplay;
    return sPaired ? 1 : 0;
}

extern "C" void port_netplay_set_online_fighter(int fighter_kind) {
    using namespace ssb64::netplay;
    if ((fighter_kind < 0) || (fighter_kind > 0xFF)) {
        return;
    }
    sLocalFighter = static_cast<unsigned>(fighter_kind) + 1U;
    sLocalReady = true;
    if (sChannelFile != nullptr) {
        WriteChannelSlot(0, 0, 0);
    }
}

extern "C" void port_netplay_online_clear_ready(void) {
    using namespace ssb64::netplay;
    sLocalFighter = 0;
    sLocalReady = false;
    if (sChannelFile != nullptr) {
        WriteChannelSlot(0, 0, 0);
    }
    /* Stop searching and drop the pair until the player readies again. */
    if (sPaired) {
        ReleasePeer(false);
    }
}

extern "C" int port_netplay_online_is_local_ready(void) {
    using namespace ssb64::netplay;
    return (sOnlineMode && sLocalReady) ? 1 : 0;
}

extern "C" int port_netplay_online_is_remote_ready(void) {
    using namespace ssb64::netplay;
    if ((sOnlineMode == false) || (sPaired == false)) {
        return 0;
    }
    for (int i = 0; i < kMaxPlayers; i++) {
        if ((sMembers[i].active != false) && (sMembers[i].seat != sLocalSeat) && (sMembers[i].ready == false)) {
            return 0;
        }
    }
    return 1;
}

extern "C" int port_netplay_online_consume_peer_lost(void) {
    using namespace ssb64::netplay;
    const int lost = sPeerLostEvent ? 1 : 0;
    sPeerLostEvent = false;
    return lost;
}

extern "C" void port_netplay_end_online_battle(void) {
    using namespace ssb64::netplay;
    const bool was_online = sOnlineMode;
    port_netplay_set_online_mode(0);
    if (was_online) {
        sReturnToOnlineAfterBattle = true;
    }
}

extern "C" int port_netplay_online_take_return(void) {
    using namespace ssb64::netplay;
    const int ret = sReturnToOnlineAfterBattle ? 1 : 0;
    sReturnToOnlineAfterBattle = false;
    return ret;
}

extern "C" int port_netplay_online_can_start(void) {
    using namespace ssb64::netplay;
    const int target = TargetPlayers();

    if ((sOnlineMode == false) || (sPaired == false) || (sSharedSeed == 0)) {
        return 0;
    }
    if ((sLocalReady == false) || (sLocalFighter == 0)) {
        return 0;
    }
    if (sGroupCount != target) {
        return 0;
    }
    for (int i = 0; i < kMaxPlayers; i++) {
        OnlineMember &member = sMembers[i];
        if (member.active == false) {
            continue;
        }
        if (member.seat == sLocalSeat) {
            if ((sLocalReady == false) || (sLocalFighter == 0)) {
                return 0;
            }
            continue;
        }
        if ((member.ready == false) || (member.fighter == 0)) {
            return 0;
        }
    }
    for (int seat = 0; seat < target; seat++) {
        if (FindMemberBySeat(seat) == nullptr) {
            return 0;
        }
    }
    return 1;
}

extern "C" int port_netplay_online_get_remote_fighter(void) {
    using namespace ssb64::netplay;
    OnlineMember *peer = FindMemberBySeat(sLocalSeat ^ 1);
    if ((peer != nullptr) && (peer->fighter != 0)) {
        return static_cast<int>(peer->fighter - 1U);
    }
    for (int i = 0; i < kMaxPlayers; i++) {
        if ((sMembers[i].active != false) && (sMembers[i].seat != sLocalSeat)) {
            return (sMembers[i].fighter != 0) ? static_cast<int>(sMembers[i].fighter - 1U) : -1;
        }
    }
    return -1;
}

extern "C" int port_netplay_online_get_fighter(int seat) {
    using namespace ssb64::netplay;
    if ((seat < 0) || (seat >= kMaxPlayers)) {
        return -1;
    }
    if (seat == sLocalSeat) {
        return (sLocalFighter != 0) ? static_cast<int>(sLocalFighter - 1U) : -1;
    }
    OnlineMember *member = FindMemberBySeat(seat);
    if ((member == nullptr) || (member->fighter == 0)) {
        return -1;
    }
    return static_cast<int>(member->fighter - 1U);
}

extern "C" int port_netplay_online_get_player_count(void) {
    using namespace ssb64::netplay;
    return TargetPlayers();
}

extern "C" int port_netplay_online_get_local_seat(void) {
    using namespace ssb64::netplay;
    return sLocalSeat;
}

extern "C" int port_netplay_online_get_stage(void) {
    using namespace ssb64::netplay;
    const unsigned seed = static_cast<unsigned>(sSharedSeed);
    return kStagePool[seed % static_cast<unsigned>(kStagePoolCount)];
}
