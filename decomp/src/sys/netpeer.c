#include <sys/netpeer.h>

#include <ft/fighter.h>
#include <gr/ground.h>
#include <sc/scmanager.h>
#include <sys/netinput.h>
#include <sys/netreplay.h>
#include <sys/netsync.h>
#include <sys/utils.h>

#ifdef PORT
extern char *getenv(const char *name);
extern int atoi(const char *s);
extern void port_log(const char *fmt, ...);
#endif

/* UDP transport. POSIX and Winsock share the same call shapes, so only the
 * BSD-only details go behind the wrappers further down: closing a handle,
 * switching non-blocking mode, testing "would block", and the SO_REUSEADDR
 * optval type. */
#if defined(PORT)
#define SYNETPEER_HAS_SOCKETS 1

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <string.h>
typedef SOCKET SYNetPeerSocketHandle;
#define SYNETPEER_SOCKET_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int SYNetPeerSocketHandle;
#define SYNETPEER_SOCKET_INVALID (-1)
#endif
#endif

#define SYNETPEER_MAGIC 0x53534E50 // SSNP
#define SYNETPEER_VERSION 2
#define SYNETPEER_MAX_PACKET_FRAMES 16
#define SYNETPEER_FRAME_BYTES 8
#define SYNETPEER_INPUT_HEADER_BYTES (4 + 2 + 2 + 4 + 4 + 4 + 1 + 1 + 1 + 1)
#define SYNETPEER_PACKET_BYTES ((SYNETPEER_INPUT_HEADER_BYTES) + ((SYNETPEER_MAX_PACKET_FRAMES) * (SYNETPEER_FRAME_BYTES)) + 4)
#define SYNETPEER_VALIDATION_INPUT_WINDOW 120
#define SYNETPEER_METADATA_BYTES (11 * 4 + 8 + (MAXCONTROLLERS * 7))
#define SYNETPEER_BOOTSTRAP_PACKET_BYTES (4 + 2 + 2 + 4 + SYNETPEER_METADATA_BYTES + 4)
#define SYNETPEER_CONTROL_PACKET_BYTES (4 + 2 + 2 + 4 + 1 + 4)
#define SYNETPEER_DEFAULT_INPUT_DELAY 2
#define SYNETPEER_DEFAULT_SESSION_ID 1
#define SYNETPEER_DEFAULT_BOOTSTRAP_SEED 12345
#define SYNETPEER_LOG_INTERVAL 120
#define SYNETPEER_BOOTSTRAP_RETRY_COUNT 300
#define SYNETPEER_BOOTSTRAP_RETRY_USECS 16666
#define SYNETPEER_BARRIER_LOG_INTERVAL 30
/* Online matches give up on a peer that never reaches the battle. Without
 * this an instance whose peer is still in the menus holds its battle scene
 * forever, which looks like a freeze. */
#define SYNETPEER_BATTLE_BARRIER_TIMEOUT_FRAMES 900
#define SYNETPEER_BATTLE_START_REPEAT_FRAMES 30
/* Lockstep input hold. The battle advances one tick only when both machines
 * hold each other's buttons for that tick, so a late or lost packet costs a
 * short stall instead of a guessed frame that no longer matches the peer.
 * The follow-up timeouts a dead peer so the battle cannot freeze forever. */
#define SYNETPEER_INPUT_WAIT_TIMEOUT_USECS 100000
#define SYNETPEER_INPUT_WAIT_STEP_USECS 200
#define SYNETPEER_INPUT_WAIT_RESEND_USECS 5000
#define SYNETPEER_INPUT_WAIT_WARN_USECS 20000
/* Online FFA leave detection. A seat is dropped only when no input packet
 * has arrived from it for this long. A slow or late window keeps sending
 * packets, so it stays in the match. */
#define SYNETPEER_SEAT_LEAVE_TIMEOUT_USECS 2000000
#define SYNETPEER_SEAT_NEVER_SEEN_TIMEOUT_USECS 20000000

#define SYNETPEER_PACKET_INPUT 0
#define SYNETPEER_PACKET_MATCH_CONFIG 1
#define SYNETPEER_PACKET_READY 2
#define SYNETPEER_PACKET_START 3
#define SYNETPEER_PACKET_BATTLE_READY 4
#define SYNETPEER_PACKET_BATTLE_START 5

typedef struct SYNetPeerPacketFrame
{
	u32 tick;
	u16 buttons;
	s8 stick_x;
	s8 stick_y;

} SYNetPeerPacketFrame;

sb32 sSYNetPeerIsEnabled;
sb32 sSYNetPeerIsConfigured;
sb32 sSYNetPeerIsActive;
s32 sSYNetPeerLocalPlayer;
s32 sSYNetPeerRemotePlayer;
u32 sSYNetPeerInputDelay;
u32 sSYNetPeerSessionID;
u32 sSYNetPeerHighestRemoteTick;
u32 sSYNetPeerPacketsSent;
u32 sSYNetPeerPacketsReceived;
u32 sSYNetPeerPacketsDropped;
u32 sSYNetPeerFramesStaged;
u32 sSYNetPeerLateFrames;
u32 sSYNetPeerInputChecksum;
u32 sSYNetPeerLastLogTick;
u32 sSYNetPeerSendSeq;
u32 sSYNetPeerRecvSeqHighWater;
sb32 sSYNetPeerRecvSeqInitialized;
u32 sSYNetPeerSeqGaps;
u32 sSYNetPeerSeqDuplicates;
u32 sSYNetPeerSeqOutOfOrder;
u32 sSYNetPeerLastPeerAckTick;
u32 sSYNetPeerLastPacketOldestTick;
u32 sSYNetPeerLastPacketNewestTick;
sb32 sSYNetPeerLastPacketTicksValid;
sb32 sSYNetPeerBootstrapIsEnabled;
sb32 sSYNetPeerBootstrapIsHost;
sb32 sSYNetPeerBootstrapMetadataApplied;
sb32 sSYNetPeerBootstrapPeerReady;
sb32 sSYNetPeerBootstrapStartReceived;
u32 sSYNetPeerBootstrapSeed;
SYNetInputReplayMetadata sSYNetPeerBootstrapMetadata;
sb32 sSYNetPeerBattleBarrierEnabled;
sb32 sSYNetPeerBattleLocalReady;
sb32 sSYNetPeerBattlePeerReady;
sb32 sSYNetPeerBattleStartSent;
sb32 sSYNetPeerBattleStartReceived;
sb32 sSYNetPeerBattleBarrierReleased;
u32 sSYNetPeerBattleBarrierWaitFrames;
u32 sSYNetPeerBattleStartRepeatFrames;
u32 sSYNetPeerExecutionHoldFrames;
sb32 sSYNetPeerExecutionBeginLogged;
u32 sSYNetPeerOnlinePeerLostTimeouts;
sb32 sSYNetPeerOnlinePeerLost;
s32 sSYNetPeerOnlinePlayerCount = 2;
s32 sSYNetPeerOnlinePeerCount = 0;
/* Online FFA: seats whose player left mid-match. A dropped seat is ignored
 * by the tick waits and no longer receives packets. The game removes its
 * fighter and the match goes on with the players who remain. */
u32 sSYNetPeerOnlineDroppedSeats;
u32 sSYNetPeerOnlineSeatTimeouts[MAXCONTROLLERS];
u64 sSYNetPeerOnlineSeatLastSeen[MAXCONTROLLERS];
sb32 sSYNetPeerOnlineSeatEverSeen[MAXCONTROLLERS];
u64 sSYNetPeerOnlineSessionStartMicros;
/* Seats that sent BATTLE_READY or echoed BATTLE_START. FFA needs every seat
 * ready before the host starts, not just the first one. */
u32 sSYNetPeerBattleReadySeatMask;
u32 sSYNetPeerBattleStartSeatMask;

void syNetPeerResetBattleBarrier(void);

/* Set while a VS Mode "Online" match owns the transport. Cleared when that
 * battle ends (see syNetPeerStopVSSession). */
sb32 sSYNetPeerIsOnlineSession;

/* Online FFA: every machine talks to every other machine (full mesh), so the
 * players stay connected when one seat leaves, including the host seat.
 * One remote seat (1v1) keeps the old single-peer behaviour. */
sb32 syNetPeerIsRemoteSeat(s32 player)
{
	if (sSYNetPeerIsOnlineSession != FALSE)
	{
		if ((player < 0) || (player >= sSYNetPeerOnlinePlayerCount) || (player == sSYNetPeerLocalPlayer))
		{
			return FALSE;
		}
		if ((sSYNetPeerOnlineDroppedSeats & (1u << player)) != 0)
		{
			return FALSE;
		}
		return TRUE;
	}
	return (player == sSYNetPeerRemotePlayer) ? TRUE : FALSE;
}

#ifdef SYNETPEER_HAS_SOCKETS
SYNetPeerSocketHandle sSYNetPeerSocket = SYNETPEER_SOCKET_INVALID;
sb32 sSYNetPeerIsNetStackReady;
struct sockaddr_in sSYNetPeerBindAddress;
struct sockaddr_in sSYNetPeerPeerAddress;
struct sockaddr_in sSYNetPeerOnlinePeerAddresses[MAXCONTROLLERS];
s32 sSYNetPeerOnlinePeerPlayers[MAXCONTROLLERS];

void syNetPeerCloseHandle(SYNetPeerSocketHandle handle)
{
#ifdef _WIN32
	closesocket(handle);
#else
	close(handle);
#endif
}

s32 syNetPeerGetLastSocketError(void)
{
#ifdef _WIN32
	return WSAGetLastError();
#else
	return errno;
#endif
}

sb32 syNetPeerIsWouldBlockError(s32 error)
{
#ifdef _WIN32
	return (error == WSAEWOULDBLOCK) ? TRUE : FALSE;
#else
	return ((error == EAGAIN) || (error == EWOULDBLOCK)) ? TRUE : FALSE;
#endif
}

void syNetPeerSleepMicros(u32 usecs)
{
#ifdef _WIN32
	Sleep((DWORD)((usecs + 999U) / 1000U));
#else
	usleep(usecs);
#endif
}

u64 syNetPeerNowMicros(void)
{
#ifdef _WIN32
	return (u64)GetTickCount() * 1000ULL;
#else
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (u64)ts.tv_sec * 1000000ULL + (u64)ts.tv_nsec / 1000ULL;
#endif
}
#endif

u32 syNetPeerChecksumAccumulateU32(u32 checksum, u32 value)
{
	checksum ^= value;
	checksum *= 16777619U;

	return checksum;
}

u32 syNetPeerChecksumAccumulateFrame(u32 checksum, const SYNetPeerPacketFrame *frame)
{
	checksum = syNetPeerChecksumAccumulateU32(checksum, frame->tick);
	checksum = syNetPeerChecksumAccumulateU32(checksum, frame->buttons);
	checksum = syNetPeerChecksumAccumulateU32(checksum, (u8)frame->stick_x);
	checksum = syNetPeerChecksumAccumulateU32(checksum, (u8)frame->stick_y);

	return checksum;
}

u32 syNetPeerChecksumPacket(u32 session_id, u32 ack_tick, u32 packet_seq, u8 player, u8 frame_count, const SYNetPeerPacketFrame *frames)
{
	u32 checksum = 2166136261U;
	s32 i;

	checksum = syNetPeerChecksumAccumulateU32(checksum, SYNETPEER_MAGIC);
	checksum = syNetPeerChecksumAccumulateU32(checksum, SYNETPEER_VERSION);
	checksum = syNetPeerChecksumAccumulateU32(checksum, SYNETPEER_PACKET_INPUT);
	checksum = syNetPeerChecksumAccumulateU32(checksum, session_id);
	checksum = syNetPeerChecksumAccumulateU32(checksum, ack_tick);
	checksum = syNetPeerChecksumAccumulateU32(checksum, packet_seq);
	checksum = syNetPeerChecksumAccumulateU32(checksum, player);
	checksum = syNetPeerChecksumAccumulateU32(checksum, frame_count);

	for (i = 0; i < frame_count; i++)
	{
		checksum = syNetPeerChecksumAccumulateFrame(checksum, &frames[i]);
	}
	return checksum;
}

u32 syNetPeerChecksumBytes(const u8 *bytes, u32 size)
{
	u32 checksum = 2166136261U;
	u32 i;

	for (i = 0; i < size; i++)
	{
		checksum ^= bytes[i];
		checksum *= 16777619U;
	}
	return checksum;
}

void syNetPeerWriteU8(u8 **cursor, u8 value)
{
	*(*cursor)++ = value;
}

void syNetPeerWriteU16(u8 **cursor, u16 value)
{
	*(*cursor)++ = (value >> 8) & 0xFF;
	*(*cursor)++ = value & 0xFF;
}

void syNetPeerWriteU32(u8 **cursor, u32 value)
{
	*(*cursor)++ = (value >> 24) & 0xFF;
	*(*cursor)++ = (value >> 16) & 0xFF;
	*(*cursor)++ = (value >> 8) & 0xFF;
	*(*cursor)++ = value & 0xFF;
}

u8 syNetPeerReadU8(const u8 **cursor)
{
	return *(*cursor)++;
}

u16 syNetPeerReadU16(const u8 **cursor)
{
	u16 value = (u16)(*(*cursor)++) << 8;

	value |= *(*cursor)++;

	return value;
}

u32 syNetPeerReadU32(const u8 **cursor)
{
	u32 value = (u32)(*(*cursor)++) << 24;

	value |= (u32)(*(*cursor)++) << 16;
	value |= (u32)(*(*cursor)++) << 8;
	value |= *(*cursor)++;

	return value;
}

void syNetPeerWriteMetadata(u8 **cursor, const SYNetInputReplayMetadata *metadata)
{
	s32 player;

	syNetPeerWriteU32(cursor, metadata->magic);
	syNetPeerWriteU32(cursor, metadata->version);
	syNetPeerWriteU32(cursor, metadata->scene_kind);
	syNetPeerWriteU32(cursor, metadata->player_count);
	syNetPeerWriteU32(cursor, metadata->stage_kind);
	syNetPeerWriteU32(cursor, metadata->stocks);
	syNetPeerWriteU32(cursor, metadata->time_limit);
	syNetPeerWriteU32(cursor, metadata->item_switch);
	syNetPeerWriteU32(cursor, metadata->item_toggles);
	syNetPeerWriteU32(cursor, metadata->rng_seed);
	syNetPeerWriteU32(cursor, metadata->game_type);
	syNetPeerWriteU8(cursor, metadata->game_rules);
	syNetPeerWriteU8(cursor, metadata->is_team_battle);
	syNetPeerWriteU8(cursor, metadata->handicap);
	syNetPeerWriteU8(cursor, metadata->is_team_attack);
	syNetPeerWriteU8(cursor, metadata->is_stage_select);
	syNetPeerWriteU8(cursor, metadata->damage_ratio);
	syNetPeerWriteU8(cursor, metadata->item_appearance_rate);
	syNetPeerWriteU8(cursor, metadata->is_not_teamshadows);

	for (player = 0; player < MAXCONTROLLERS; player++)
	{
		syNetPeerWriteU8(cursor, metadata->player_kinds[player]);
		syNetPeerWriteU8(cursor, metadata->fighter_kinds[player]);
		syNetPeerWriteU8(cursor, metadata->costumes[player]);
		syNetPeerWriteU8(cursor, metadata->teams[player]);
		syNetPeerWriteU8(cursor, metadata->handicaps[player]);
		syNetPeerWriteU8(cursor, metadata->levels[player]);
		syNetPeerWriteU8(cursor, metadata->shades[player]);
	}
}

void syNetPeerReadMetadata(const u8 **cursor, SYNetInputReplayMetadata *metadata)
{
	s32 player;

	metadata->magic = syNetPeerReadU32(cursor);
	metadata->version = syNetPeerReadU32(cursor);
	metadata->scene_kind = syNetPeerReadU32(cursor);
	metadata->player_count = syNetPeerReadU32(cursor);
	metadata->stage_kind = syNetPeerReadU32(cursor);
	metadata->stocks = syNetPeerReadU32(cursor);
	metadata->time_limit = syNetPeerReadU32(cursor);
	metadata->item_switch = syNetPeerReadU32(cursor);
	metadata->item_toggles = syNetPeerReadU32(cursor);
	metadata->rng_seed = syNetPeerReadU32(cursor);
	metadata->game_type = syNetPeerReadU32(cursor);
	metadata->game_rules = syNetPeerReadU8(cursor);
	metadata->is_team_battle = syNetPeerReadU8(cursor);
	metadata->handicap = syNetPeerReadU8(cursor);
	metadata->is_team_attack = syNetPeerReadU8(cursor);
	metadata->is_stage_select = syNetPeerReadU8(cursor);
	metadata->damage_ratio = syNetPeerReadU8(cursor);
	metadata->item_appearance_rate = syNetPeerReadU8(cursor);
	metadata->is_not_teamshadows = syNetPeerReadU8(cursor);

	for (player = 0; player < MAXCONTROLLERS; player++)
	{
		metadata->player_kinds[player] = syNetPeerReadU8(cursor);
		metadata->fighter_kinds[player] = syNetPeerReadU8(cursor);
		metadata->costumes[player] = syNetPeerReadU8(cursor);
		metadata->teams[player] = syNetPeerReadU8(cursor);
		metadata->handicaps[player] = syNetPeerReadU8(cursor);
		metadata->levels[player] = syNetPeerReadU8(cursor);
		metadata->shades[player] = syNetPeerReadU8(cursor);
	}
}

sb32 syNetPeerCheckMetadata(const SYNetInputReplayMetadata *metadata)
{
	if ((metadata->magic != SYNETINPUT_REPLAY_MAGIC) ||
		(metadata->version != SYNETINPUT_REPLAY_VERSION) ||
		(metadata->scene_kind != nSCKindVSBattle) ||
		(metadata->player_count == 0) ||
		(metadata->player_count > MAXCONTROLLERS))
	{
		return FALSE;
	}
	return TRUE;
}

#ifdef SYNETPEER_HAS_SOCKETS
void syNetPeerSleepBootstrapRetry(void)
{
	syNetPeerSleepMicros(SYNETPEER_BOOTSTRAP_RETRY_USECS);
}

const char *syNetPeerFindPortSeparator(const char *text)
{
	const char *separator = NULL;

	while (*text != '\0')
	{
		if (*text == ':')
		{
			separator = text;
		}
		text++;
	}
	return separator;
}

sb32 syNetPeerStringEquals(const char *a, const char *b)
{
	while ((*a != '\0') && (*b != '\0'))
	{
		if (*a != *b)
		{
			return FALSE;
		}
		a++;
		b++;
	}
	return (*a == *b) ? TRUE : FALSE;
}

sb32 syNetPeerParseIPv4Address(const char *text, struct sockaddr_in *out_address)
{
	const char *colon;
	s32 host_length;
	s32 port;
	char host[64];

	if ((text == NULL) || (out_address == NULL))
	{
		return FALSE;
	}
	colon = syNetPeerFindPortSeparator(text);

	if ((colon == NULL) || (colon == text) || (*(colon + 1) == '\0'))
	{
		return FALSE;
	}
	host_length = colon - text;

	if (host_length >= (s32)sizeof(host))
	{
		return FALSE;
	}
	memcpy(host, text, host_length);
	host[host_length] = '\0';

	port = atoi(colon + 1);

	if ((port <= 0) || (port > 65535))
	{
		return FALSE;
	}
	memset(out_address, 0, sizeof(*out_address));
	out_address->sin_family = AF_INET;
	out_address->sin_port = htons((u16)port);

	if ((syNetPeerStringEquals(host, "*") != FALSE) || (syNetPeerStringEquals(host, "0.0.0.0") != FALSE))
	{
		out_address->sin_addr.s_addr = htonl(INADDR_ANY);
	}
	else if (inet_pton(AF_INET, host, &out_address->sin_addr) != 1)
	{
		return FALSE;
	}
	return TRUE;
}

void syNetPeerCloseSocket(void)
{
	if (sSYNetPeerSocket != SYNETPEER_SOCKET_INVALID)
	{
		syNetPeerCloseHandle(sSYNetPeerSocket);
		sSYNetPeerSocket = SYNETPEER_SOCKET_INVALID;
	}
}

sb32 syNetPeerOpenSocket(void)
{
	s32 reuse = 1;
	sb32 is_ready = TRUE;

	if (sSYNetPeerSocket != SYNETPEER_SOCKET_INVALID)
	{
		return TRUE;
	}
#ifdef _WIN32
	if (sSYNetPeerIsNetStackReady == FALSE)
	{
		WSADATA wsa_data;

		if (WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0)
		{
			port_log("SSB64 NetPeer: WSAStartup failed error=%d\n", syNetPeerGetLastSocketError());
			return FALSE;
		}
		sSYNetPeerIsNetStackReady = TRUE;
	}
#endif
	sSYNetPeerSocket = socket(AF_INET, SOCK_DGRAM, 0);

	if (sSYNetPeerSocket == SYNETPEER_SOCKET_INVALID)
	{
		port_log("SSB64 NetPeer: socket failed error=%d\n", syNetPeerGetLastSocketError());
		return FALSE;
	}
	setsockopt(sSYNetPeerSocket, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));

	if (bind(sSYNetPeerSocket, (struct sockaddr*)&sSYNetPeerBindAddress, sizeof(sSYNetPeerBindAddress)) != 0)
	{
		port_log("SSB64 NetPeer: bind failed error=%d\n", syNetPeerGetLastSocketError());
		syNetPeerCloseSocket();
		return FALSE;
	}
#ifdef _WIN32
	{
		u_long nonblocking = 1;

		if (ioctlsocket(sSYNetPeerSocket, FIONBIO, &nonblocking) != 0)
		{
			is_ready = FALSE;
		}
	}
#else
	{
		s32 flags = fcntl(sSYNetPeerSocket, F_GETFL, 0);

		if ((flags < 0) || (fcntl(sSYNetPeerSocket, F_SETFL, flags | O_NONBLOCK) != 0))
		{
			is_ready = FALSE;
		}
	}
#endif
	if (is_ready == FALSE)
	{
		port_log("SSB64 NetPeer: nonblocking setup failed error=%d\n", syNetPeerGetLastSocketError());
		syNetPeerCloseSocket();
		return FALSE;
	}
	return TRUE;
}
#endif

void syNetPeerMakeBootstrapMetadata(SYNetInputReplayMetadata *metadata)
{
	s32 player;

	memset(metadata, 0, sizeof(*metadata));
	metadata->magic = SYNETINPUT_REPLAY_MAGIC;
	metadata->version = SYNETINPUT_REPLAY_VERSION;
	metadata->scene_kind = nSCKindVSBattle;
	metadata->player_count = 2;
	metadata->stage_kind = nGRKindCastle;
	metadata->stocks = 3;
	metadata->time_limit = SCBATTLE_TIMELIMIT_INFINITE;
	metadata->item_switch = nSCBattleItemSwitchNone;
	metadata->item_toggles = 0;
	metadata->rng_seed = sSYNetPeerBootstrapSeed;
	metadata->game_type = nSCBattleGameTypeRoyal;
	metadata->game_rules = SCBATTLE_GAMERULE_STOCK;
	metadata->is_team_battle = FALSE;
	metadata->handicap = nSCBattleHandicapOff;
	metadata->is_team_attack = FALSE;
	metadata->is_stage_select = FALSE;
	metadata->damage_ratio = 100;
	metadata->item_appearance_rate = nSCBattleItemSwitchNone;
	metadata->is_not_teamshadows = TRUE;

	for (player = 0; player < MAXCONTROLLERS; player++)
	{
		metadata->player_kinds[player] = nFTPlayerKindNot;
		metadata->fighter_kinds[player] = nFTKindNull;
		metadata->costumes[player] = 0;
		metadata->teams[player] = player;
		metadata->handicaps[player] = 9;
		metadata->levels[player] = 3;
		metadata->shades[player] = 0;
	}
	metadata->player_kinds[0] = nFTPlayerKindMan;
	metadata->fighter_kinds[0] = nFTKindMario;
	metadata->player_kinds[1] = nFTPlayerKindMan;
	metadata->fighter_kinds[1] = nFTKindFox;
}

void syNetPeerApplyBootstrapMetadata(const SYNetInputReplayMetadata *metadata)
{
	sSYNetPeerBootstrapMetadata = *metadata;
	syNetReplayApplyBattleMetadata(&sSYNetPeerBootstrapMetadata);
	syUtilsSetRandomSeed(sSYNetPeerBootstrapMetadata.rng_seed);
	gSCManagerSceneData.scene_prev = nSCKindVSMode;
	gSCManagerSceneData.scene_curr = nSCKindVSBattle;
	sSYNetPeerBootstrapMetadataApplied = TRUE;

#ifdef PORT
	port_log("SSB64 NetPeer: bootstrap metadata applied host=%d stage=%u seed=%u players=%u p0=%u/%u p1=%u/%u\n",
	         sSYNetPeerBootstrapIsHost, sSYNetPeerBootstrapMetadata.stage_kind,
	         sSYNetPeerBootstrapMetadata.rng_seed, sSYNetPeerBootstrapMetadata.player_count,
	         sSYNetPeerBootstrapMetadata.player_kinds[0], sSYNetPeerBootstrapMetadata.fighter_kinds[0],
	         sSYNetPeerBootstrapMetadata.player_kinds[1], sSYNetPeerBootstrapMetadata.fighter_kinds[1]);
#endif
}

#ifdef SYNETPEER_HAS_SOCKETS
void syNetPeerSendBytes(const u8 *buffer, u32 size)
{
	if ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePeerCount > 0))
	{
		s32 i;

		for (i = 0; i < sSYNetPeerOnlinePeerCount; i++)
		{
			sendto(sSYNetPeerSocket, buffer, size, 0,
			       (struct sockaddr*)&sSYNetPeerOnlinePeerAddresses[i],
			       sizeof(sSYNetPeerOnlinePeerAddresses[i]));
		}
		return;
	}
	sendto(sSYNetPeerSocket, buffer, size, 0,
	       (struct sockaddr*)&sSYNetPeerPeerAddress, sizeof(sSYNetPeerPeerAddress));
}
#endif

void syNetPeerSendControlPacket(u16 packet_type)
{
#ifdef SYNETPEER_HAS_SOCKETS
	u8 buffer[SYNETPEER_CONTROL_PACKET_BYTES];
	u8 *cursor = buffer;
	u32 checksum;

	syNetPeerWriteU32(&cursor, SYNETPEER_MAGIC);
	syNetPeerWriteU16(&cursor, SYNETPEER_VERSION);
	syNetPeerWriteU16(&cursor, packet_type);
	syNetPeerWriteU32(&cursor, sSYNetPeerSessionID);
	syNetPeerWriteU8(&cursor, (u8)sSYNetPeerLocalPlayer);
	checksum = syNetPeerChecksumBytes(buffer, cursor - buffer);
	syNetPeerWriteU32(&cursor, checksum);
	syNetPeerSendBytes(buffer, SYNETPEER_CONTROL_PACKET_BYTES);
#endif
}

#ifdef SYNETPEER_HAS_SOCKETS
void syNetPeerSendMatchConfigPacket(void)
{
	u8 buffer[SYNETPEER_BOOTSTRAP_PACKET_BYTES];
	u8 *cursor = buffer;
	u32 checksum;

	syNetPeerWriteU32(&cursor, SYNETPEER_MAGIC);
	syNetPeerWriteU16(&cursor, SYNETPEER_VERSION);
	syNetPeerWriteU16(&cursor, SYNETPEER_PACKET_MATCH_CONFIG);
	syNetPeerWriteU32(&cursor, sSYNetPeerSessionID);
	syNetPeerWriteMetadata(&cursor, &sSYNetPeerBootstrapMetadata);
	checksum = syNetPeerChecksumBytes(buffer, cursor - buffer);
	syNetPeerWriteU32(&cursor, checksum);
	syNetPeerSendBytes(buffer, SYNETPEER_BOOTSTRAP_PACKET_BYTES);
}

void syNetPeerHandleControlPacket(const u8 *buffer, s32 size)
{
	const u8 *cursor = buffer;
	u32 magic;
	u32 session_id;
	u32 checksum;
	u32 expected_checksum;
	u16 version;
	u16 packet_type;
	u8 sender_seat;

	if (size != SYNETPEER_CONTROL_PACKET_BYTES)
	{
		return;
	}
	expected_checksum = syNetPeerChecksumBytes(buffer, SYNETPEER_CONTROL_PACKET_BYTES - 4);

	magic = syNetPeerReadU32(&cursor);
	version = syNetPeerReadU16(&cursor);
	packet_type = syNetPeerReadU16(&cursor);
	session_id = syNetPeerReadU32(&cursor);
	sender_seat = syNetPeerReadU8(&cursor);
	checksum = syNetPeerReadU32(&cursor);

	if ((magic != SYNETPEER_MAGIC) || (version != SYNETPEER_VERSION) ||
		(session_id != sSYNetPeerSessionID) || (checksum != expected_checksum))
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	if (packet_type == SYNETPEER_PACKET_READY)
	{
		sSYNetPeerBootstrapPeerReady = TRUE;
	}
	else if (packet_type == SYNETPEER_PACKET_START)
	{
		sSYNetPeerBootstrapStartReceived = TRUE;
	}
	else if (packet_type == SYNETPEER_PACKET_BATTLE_READY)
	{
		if (sSYNetPeerBattlePeerReady == FALSE)
		{
			port_log("SSB64 NetPeer: received BATTLE_READY role=%s tick=%u local=%d remote=%d\n",
			         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
			         syNetInputGetTick(), sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer);
		}
		sSYNetPeerBattlePeerReady = TRUE;
		if (sender_seat < MAXCONTROLLERS)
		{
			sSYNetPeerBattleReadySeatMask |= (1u << sender_seat);
		}
	}
	else if (packet_type == SYNETPEER_PACKET_BATTLE_START)
	{
		if (sSYNetPeerBattleStartReceived == FALSE)
		{
			port_log("SSB64 NetPeer: received BATTLE_START role=%s tick=%u local=%d remote=%d\n",
			         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
			         syNetInputGetTick(), sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer);
		}
		sSYNetPeerBattleStartReceived = TRUE;
		if (sender_seat < MAXCONTROLLERS)
		{
			sSYNetPeerBattleStartSeatMask |= (1u << sender_seat);
		}
	}
}

void syNetPeerHandleMatchConfigPacket(const u8 *buffer, s32 size)
{
	const u8 *cursor = buffer;
	SYNetInputReplayMetadata metadata;
	u32 magic;
	u32 session_id;
	u32 checksum;
	u32 expected_checksum;
	u16 version;
	u16 packet_type;

	if (size != SYNETPEER_BOOTSTRAP_PACKET_BYTES)
	{
		return;
	}
	expected_checksum = syNetPeerChecksumBytes(buffer, SYNETPEER_BOOTSTRAP_PACKET_BYTES - 4);

	magic = syNetPeerReadU32(&cursor);
	version = syNetPeerReadU16(&cursor);
	packet_type = syNetPeerReadU16(&cursor);
	session_id = syNetPeerReadU32(&cursor);
	syNetPeerReadMetadata(&cursor, &metadata);
	checksum = syNetPeerReadU32(&cursor);

	if ((magic != SYNETPEER_MAGIC) || (version != SYNETPEER_VERSION) ||
		(packet_type != SYNETPEER_PACKET_MATCH_CONFIG) ||
		(session_id != sSYNetPeerSessionID) || (checksum != expected_checksum) ||
		(syNetPeerCheckMetadata(&metadata) == FALSE))
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	if (sSYNetPeerBootstrapIsHost == FALSE)
	{
		syNetPeerApplyBootstrapMetadata(&metadata);
	}
}

void syNetPeerHandleBootstrapPacket(const u8 *buffer, s32 size)
{
	if (size == SYNETPEER_CONTROL_PACKET_BYTES)
	{
		syNetPeerHandleControlPacket(buffer, size);
	}
	else if (size == SYNETPEER_BOOTSTRAP_PACKET_BYTES)
	{
		syNetPeerHandleMatchConfigPacket(buffer, size);
	}
	else sSYNetPeerPacketsDropped++;
}

void syNetPeerReceiveBootstrapPackets(void)
{
	u8 buffer[SYNETPEER_BOOTSTRAP_PACKET_BYTES];

	while (TRUE)
	{
		int size = recvfrom(sSYNetPeerSocket, buffer, sizeof(buffer), 0, NULL, NULL);

		if (size < 0)
		{
			if (syNetPeerIsWouldBlockError(syNetPeerGetLastSocketError()) == FALSE)
			{
				sSYNetPeerPacketsDropped++;
			}
			break;
		}
		syNetPeerHandleBootstrapPacket(buffer, (s32)size);
	}
}

void syNetPeerRunBootstrap(void)
{
	s32 i;

	if ((sSYNetPeerBootstrapIsEnabled == FALSE) || (sSYNetPeerIsConfigured == FALSE))
	{
		return;
	}
	if (syNetPeerOpenSocket() == FALSE)
	{
		return;
	}
	sSYNetPeerIsActive = TRUE;

	if (sSYNetPeerBootstrapIsHost != FALSE)
	{
		syNetPeerMakeBootstrapMetadata(&sSYNetPeerBootstrapMetadata);
		syNetPeerApplyBootstrapMetadata(&sSYNetPeerBootstrapMetadata);

		for (i = 0; i < SYNETPEER_BOOTSTRAP_RETRY_COUNT; i++)
		{
			syNetPeerSendMatchConfigPacket();
			syNetPeerReceiveBootstrapPackets();

			if (sSYNetPeerBootstrapPeerReady != FALSE)
			{
				break;
			}
			syNetPeerSleepBootstrapRetry();
		}
		if (sSYNetPeerBootstrapPeerReady == FALSE)
		{
			port_log("SSB64 NetPeer: bootstrap host timed out waiting for READY\n");
			return;
		}
		for (i = 0; i < 30; i++)
		{
			syNetPeerSendControlPacket(SYNETPEER_PACKET_START);
			syNetPeerSleepBootstrapRetry();
		}
		port_log("SSB64 NetPeer: bootstrap host sent START stage=%u seed=%u\n",
		         sSYNetPeerBootstrapMetadata.stage_kind, sSYNetPeerBootstrapMetadata.rng_seed);
	}
	else
	{
		for (i = 0; i < SYNETPEER_BOOTSTRAP_RETRY_COUNT; i++)
		{
			syNetPeerReceiveBootstrapPackets();

			if (sSYNetPeerBootstrapMetadataApplied != FALSE)
			{
				syNetPeerSendControlPacket(SYNETPEER_PACKET_READY);
				break;
			}
			syNetPeerSleepBootstrapRetry();
		}
		if (sSYNetPeerBootstrapMetadataApplied == FALSE)
		{
			port_log("SSB64 NetPeer: bootstrap client timed out waiting for MATCH_CONFIG\n");
			return;
		}
		for (i = 0; i < SYNETPEER_BOOTSTRAP_RETRY_COUNT; i++)
		{
			syNetPeerSendControlPacket(SYNETPEER_PACKET_READY);
			syNetPeerReceiveBootstrapPackets();

			if (sSYNetPeerBootstrapStartReceived != FALSE)
			{
				break;
			}
			syNetPeerSleepBootstrapRetry();
		}
		if (sSYNetPeerBootstrapStartReceived == FALSE)
		{
			port_log("SSB64 NetPeer: bootstrap client timed out waiting for START\n");
			return;
		}
		port_log("SSB64 NetPeer: bootstrap client received START stage=%u seed=%u\n",
		         sSYNetPeerBootstrapMetadata.stage_kind, sSYNetPeerBootstrapMetadata.rng_seed);
	}
}
#endif

void syNetPeerInitDebugEnv(void)
{
#ifdef PORT
	char *netplay_env = getenv("SSB64_NETPLAY");
	char *local_player_env;
	char *remote_player_env;
	char *delay_env;
	char *session_env;
	char *bind_env;
	char *peer_env;
	char *bootstrap_env;
	char *bootstrap_host_env;
	char *bootstrap_seed_env;

	sSYNetPeerIsEnabled = FALSE;
	sSYNetPeerIsConfigured = FALSE;
	sSYNetPeerLocalPlayer = 0;
	sSYNetPeerRemotePlayer = 1;
	sSYNetPeerInputDelay = SYNETPEER_DEFAULT_INPUT_DELAY;
	sSYNetPeerSessionID = SYNETPEER_DEFAULT_SESSION_ID;
	sSYNetPeerBootstrapIsEnabled = FALSE;
	sSYNetPeerBootstrapIsHost = FALSE;
	sSYNetPeerBootstrapMetadataApplied = FALSE;
	sSYNetPeerBootstrapPeerReady = FALSE;
	sSYNetPeerBootstrapStartReceived = FALSE;
	sSYNetPeerBootstrapSeed = SYNETPEER_DEFAULT_BOOTSTRAP_SEED;
	sSYNetPeerBattleBarrierEnabled = FALSE;
	sSYNetPeerBattleLocalReady = FALSE;
	sSYNetPeerBattlePeerReady = FALSE;
	sSYNetPeerBattleStartSent = FALSE;
	sSYNetPeerBattleStartReceived = FALSE;
	sSYNetPeerBattleBarrierReleased = TRUE;
	sSYNetPeerBattleBarrierWaitFrames = 0;
	sSYNetPeerBattleStartRepeatFrames = 0;
	sSYNetPeerExecutionHoldFrames = 0;
	sSYNetPeerExecutionBeginLogged = FALSE;

	if ((netplay_env == NULL) || (atoi(netplay_env) == 0))
	{
		return;
	}
	sSYNetPeerIsEnabled = TRUE;

	local_player_env = getenv("SSB64_NETPLAY_LOCAL_PLAYER");
	remote_player_env = getenv("SSB64_NETPLAY_REMOTE_PLAYER");
	delay_env = getenv("SSB64_NETPLAY_DELAY");
	session_env = getenv("SSB64_NETPLAY_SESSION");
	bind_env = getenv("SSB64_NETPLAY_BIND");
	peer_env = getenv("SSB64_NETPLAY_PEER");
	bootstrap_env = getenv("SSB64_NETPLAY_BOOTSTRAP");
	bootstrap_host_env = getenv("SSB64_NETPLAY_HOST");
	bootstrap_seed_env = getenv("SSB64_NETPLAY_SEED");

	if (local_player_env != NULL)
	{
		sSYNetPeerLocalPlayer = atoi(local_player_env);
	}
	if (remote_player_env != NULL)
	{
		sSYNetPeerRemotePlayer = atoi(remote_player_env);
	}
	if (delay_env != NULL)
	{
		s32 delay = atoi(delay_env);

		if (delay >= 0)
		{
			sSYNetPeerInputDelay = delay;
		}
	}
	if (session_env != NULL)
	{
		s32 session_id = atoi(session_env);

		if (session_id > 0)
		{
			sSYNetPeerSessionID = session_id;
		}
	}
	if ((bootstrap_env != NULL) && (atoi(bootstrap_env) != 0))
	{
		sSYNetPeerBootstrapIsEnabled = TRUE;
	}
	if ((bootstrap_host_env != NULL) && (atoi(bootstrap_host_env) != 0))
	{
		sSYNetPeerBootstrapIsHost = TRUE;
	}
	if (bootstrap_seed_env != NULL)
	{
		s32 seed = atoi(bootstrap_seed_env);

		if (seed > 0)
		{
			sSYNetPeerBootstrapSeed = seed;
		}
	}
	if ((sSYNetPeerLocalPlayer < 0) || (sSYNetPeerLocalPlayer >= MAXCONTROLLERS) ||
		(sSYNetPeerRemotePlayer < 0) || (sSYNetPeerRemotePlayer >= MAXCONTROLLERS) ||
		(sSYNetPeerLocalPlayer == sSYNetPeerRemotePlayer))
	{
		port_log("SSB64 NetPeer: invalid players local=%d remote=%d\n",
		         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer);
		return;
	}
	if ((syNetPeerParseIPv4Address(bind_env, &sSYNetPeerBindAddress) == FALSE) ||
		(syNetPeerParseIPv4Address(peer_env, &sSYNetPeerPeerAddress) == FALSE))
	{
		port_log("SSB64 NetPeer: invalid bind/peer; expected IPv4 host:port\n");
		return;
	}
	sSYNetPeerIsConfigured = TRUE;
	port_log("SSB64 NetPeer: configured local=%d remote=%d delay=%u session=%u bootstrap=%d host=%d seed=%u bind=%s peer=%s\n",
	         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, sSYNetPeerInputDelay,
	         sSYNetPeerSessionID, sSYNetPeerBootstrapIsEnabled, sSYNetPeerBootstrapIsHost,
	         sSYNetPeerBootstrapSeed, bind_env, peer_env);
	syNetPeerRunBootstrap();
#endif
}

void syNetPeerStartVSSession(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	if ((sSYNetPeerIsEnabled == FALSE) || (sSYNetPeerIsConfigured == FALSE))
	{
		return;
	}
	if (syNetPeerOpenSocket() == FALSE)
	{
		return;
	}
	sSYNetPeerHighestRemoteTick = 0;
	sSYNetPeerPacketsSent = 0;
	sSYNetPeerPacketsReceived = 0;
	sSYNetPeerPacketsDropped = 0;
	sSYNetPeerFramesStaged = 0;
	sSYNetPeerLateFrames = 0;
	sSYNetPeerInputChecksum = 2166136261U;
	sSYNetPeerLastLogTick = 0;
	sSYNetPeerSendSeq = 0;
	sSYNetPeerRecvSeqInitialized = FALSE;
	sSYNetPeerRecvSeqHighWater = 0;
	sSYNetPeerSeqGaps = 0;
	sSYNetPeerSeqDuplicates = 0;
	sSYNetPeerSeqOutOfOrder = 0;
	sSYNetPeerLastPeerAckTick = 0;
	sSYNetPeerLastPacketTicksValid = FALSE;
	sSYNetPeerOnlinePeerLostTimeouts = 0;
	sSYNetPeerOnlinePeerLost = FALSE;
	sSYNetPeerOnlineDroppedSeats = 0;
	sSYNetPeerBattleReadySeatMask = 0;
	sSYNetPeerBattleStartSeatMask = 0;
	{
		s32 seat;
		u64 now = syNetPeerNowMicros();

		sSYNetPeerOnlineSessionStartMicros = now;
		for (seat = 0; seat < MAXCONTROLLERS; seat++)
		{
			sSYNetPeerOnlineSeatTimeouts[seat] = 0;
			sSYNetPeerOnlineSeatLastSeen[seat] = now;
			sSYNetPeerOnlineSeatEverSeen[seat] = FALSE;
		}
	}
	sSYNetPeerIsActive = TRUE;
	sSYNetPeerBattleBarrierEnabled = sSYNetPeerBootstrapIsEnabled;
	sSYNetPeerBattleLocalReady = sSYNetPeerBattleBarrierEnabled;
	sSYNetPeerBattlePeerReady = FALSE;
	sSYNetPeerBattleStartSent = FALSE;
	sSYNetPeerBattleStartReceived = FALSE;
	sSYNetPeerBattleBarrierReleased = (sSYNetPeerBattleBarrierEnabled == FALSE) ? TRUE : FALSE;
	sSYNetPeerBattleBarrierWaitFrames = 0;
	sSYNetPeerBattleStartRepeatFrames = 0;
	sSYNetPeerExecutionHoldFrames = 0;
	sSYNetPeerExecutionBeginLogged = (sSYNetPeerBattleBarrierEnabled == FALSE) ? TRUE : FALSE;

	if ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePlayerCount > 2))
	{
		s32 seat;

		for (seat = 0; seat < sSYNetPeerOnlinePlayerCount; seat++)
		{
			if (seat == sSYNetPeerLocalPlayer)
			{
				syNetInputSetSlotSource(seat, nSYNetInputSourceLocal);
			}
			else syNetInputSetSlotSource(seat, nSYNetInputSourceRemotePredicted);
		}
	}
	else
	{
		syNetInputSetSlotSource(sSYNetPeerLocalPlayer, nSYNetInputSourceLocal);
		syNetInputSetSlotSource(sSYNetPeerRemotePlayer, nSYNetInputSourceRemotePredicted);
	}
	/* The local seat always reads this machine's own pad (hardware device 0).
	 * The match seat is not the pad port: on one PC every window has its input
	 * on device 0, and focus handling blocks the unfocused windows. */
	syNetInputSetLocalDevice(sSYNetPeerLocalPlayer, 0);

	port_log("SSB64 NetPeer: VS session start role=%s local=%d remote=%d delay=%u barrier=%d tick=%u\n",
	         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
	         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, sSYNetPeerInputDelay,
	         sSYNetPeerBattleBarrierEnabled, syNetInputGetTick());
#endif
}

sb32 syNetPeerCheckBattleExecutionReady(void)
{
	if ((sSYNetPeerIsEnabled == FALSE) || (sSYNetPeerBootstrapIsEnabled == FALSE) ||
		(sSYNetPeerBattleBarrierEnabled == FALSE))
	{
		return TRUE;
	}
	return sSYNetPeerBattleBarrierReleased;
}

sb32 syNetPeerCheckStartBarrierReleased(void)
{
	return syNetPeerCheckBattleExecutionReady();
}

void syNetPeerBuildPacket(u8 *buffer, u32 *out_size)
{
	SYNetInputFrame published_frame;
	SYNetInputFrame history_frame;
	SYNetPeerPacketFrame frames[SYNETPEER_MAX_PACKET_FRAMES];
	SYNetPeerPacketFrame zero_frame;
	u8 *cursor = buffer;
	u32 latest_tick;
	u32 checksum;
	s32 frame_count = 0;
	s32 back;
	s32 i;

	memset(frames, 0, sizeof(frames));
	memset(&zero_frame, 0, sizeof(zero_frame));

	if (syNetInputGetPublishedFrame(sSYNetPeerLocalPlayer, &published_frame) == FALSE)
	{
		*out_size = 0;
		return;
	}
	latest_tick = published_frame.tick;

	for (back = SYNETPEER_MAX_PACKET_FRAMES - 1; back >= 0; back--)
	{
		if ((latest_tick >= (u32)back) &&
			(syNetInputGetHistoryFrame(sSYNetPeerLocalPlayer, latest_tick - back, &history_frame) != FALSE))
		{
			frames[frame_count].tick = history_frame.tick + sSYNetPeerInputDelay;
			frames[frame_count].buttons = history_frame.buttons;
			frames[frame_count].stick_x = history_frame.stick_x;
			frames[frame_count].stick_y = history_frame.stick_y;
			frame_count++;
		}
	}
	checksum = syNetPeerChecksumPacket
	(
		sSYNetPeerSessionID,
		sSYNetPeerHighestRemoteTick,
		sSYNetPeerSendSeq,
		(u8)sSYNetPeerLocalPlayer,
		(u8)frame_count,
		frames
	);

	syNetPeerWriteU32(&cursor, SYNETPEER_MAGIC);
	syNetPeerWriteU16(&cursor, SYNETPEER_VERSION);
	syNetPeerWriteU16(&cursor, 0);
	syNetPeerWriteU32(&cursor, sSYNetPeerSessionID);
	syNetPeerWriteU32(&cursor, sSYNetPeerHighestRemoteTick);
	syNetPeerWriteU32(&cursor, sSYNetPeerSendSeq);
	syNetPeerWriteU8(&cursor, (u8)sSYNetPeerLocalPlayer);
	syNetPeerWriteU8(&cursor, (u8)frame_count);
	syNetPeerWriteU8(&cursor, (u8)sSYNetPeerLocalPlayer);
	syNetPeerWriteU8(&cursor, ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePlayerCount > 2)) ? 0xFF : (u8)sSYNetPeerRemotePlayer);

	for (i = 0; i < SYNETPEER_MAX_PACKET_FRAMES; i++)
	{
		SYNetPeerPacketFrame *frame = (i < frame_count) ? &frames[i] : &zero_frame;

		syNetPeerWriteU32(&cursor, frame->tick);
		syNetPeerWriteU16(&cursor, frame->buttons);
		syNetPeerWriteU8(&cursor, (u8)frame->stick_x);
		syNetPeerWriteU8(&cursor, (u8)frame->stick_y);
	}
	syNetPeerWriteU32(&cursor, checksum);
	*out_size = SYNETPEER_PACKET_BYTES;
}

void syNetPeerSendLocalInput(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	u8 buffer[SYNETPEER_PACKET_BYTES];
	u32 size;
	sb32 sent_any = FALSE;

	syNetPeerBuildPacket(buffer, &size);

	if (size == 0)
	{
		return;
	}
	if ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePeerCount > 0))
	{
		s32 i;

		for (i = 0; i < sSYNetPeerOnlinePeerCount; i++)
		{
			s32 peer_player = sSYNetPeerOnlinePeerPlayers[i];

			if ((peer_player >= 0) && ((sSYNetPeerOnlineDroppedSeats & (1u << peer_player)) != 0))
			{
				continue;
			}
			if ((s32)sendto(sSYNetPeerSocket, buffer, size, 0,
			                (struct sockaddr*)&sSYNetPeerOnlinePeerAddresses[i],
			                sizeof(sSYNetPeerOnlinePeerAddresses[i])) == (s32)size)
			{
				sent_any = TRUE;
			}
		}
	}
	else if ((s32)sendto(sSYNetPeerSocket, buffer, size, 0,
	                     (struct sockaddr*)&sSYNetPeerPeerAddress, sizeof(sSYNetPeerPeerAddress)) == (s32)size)
	{
		sent_any = TRUE;
	}
	if (sent_any != FALSE)
	{
		sSYNetPeerPacketsSent++;
		sSYNetPeerSendSeq++;
	}
#endif
}


void syNetPeerHandlePacket(const u8 *buffer, s32 size)
{
	const u8 *cursor = buffer;
	SYNetPeerPacketFrame frames[SYNETPEER_MAX_PACKET_FRAMES];
	u32 magic;
	u32 session_id;
	u32 ack_tick;
	u32 packet_seq;
	u32 checksum;
	u32 expected_checksum;
	u16 version;
	u8 player;
	u8 frame_count;
	u8 packet_local_player;
	u8 packet_remote_player;
	u32 current_tick = syNetInputGetTick();
	s32 i;

#ifdef SYNETPEER_HAS_SOCKETS
	if (size == SYNETPEER_CONTROL_PACKET_BYTES)
	{
		syNetPeerHandleControlPacket(buffer, size);
		return;
	}
#endif
	if (size != SYNETPEER_PACKET_BYTES)
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	memset(frames, 0, sizeof(frames));

	magic = syNetPeerReadU32(&cursor);
	version = syNetPeerReadU16(&cursor);
	(void)syNetPeerReadU16(&cursor);
	session_id = syNetPeerReadU32(&cursor);
	ack_tick = syNetPeerReadU32(&cursor);
	packet_seq = syNetPeerReadU32(&cursor);
	player = syNetPeerReadU8(&cursor);
	frame_count = syNetPeerReadU8(&cursor);
	packet_local_player = syNetPeerReadU8(&cursor);
	packet_remote_player = syNetPeerReadU8(&cursor);

	if ((magic != SYNETPEER_MAGIC) || (version != SYNETPEER_VERSION) ||
		(session_id != sSYNetPeerSessionID) ||
		(frame_count > SYNETPEER_MAX_PACKET_FRAMES))
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	if (sSYNetPeerIsOnlineSession != FALSE)
	{
		if ((syNetPeerIsRemoteSeat((s32)player) == FALSE) || (packet_local_player != player) ||
			((packet_remote_player != (u8)sSYNetPeerLocalPlayer) && (packet_remote_player != 0xFF)))
		{
			sSYNetPeerPacketsDropped++;
			return;
		}
	}
	else if ((player != (u8)sSYNetPeerRemotePlayer) ||
	         (packet_local_player != (u8)sSYNetPeerRemotePlayer) ||
	         (packet_remote_player != (u8)sSYNetPeerLocalPlayer))
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	for (i = 0; i < SYNETPEER_MAX_PACKET_FRAMES; i++)
	{
		frames[i].tick = syNetPeerReadU32(&cursor);
		frames[i].buttons = syNetPeerReadU16(&cursor);
		frames[i].stick_x = (s8)syNetPeerReadU8(&cursor);
		frames[i].stick_y = (s8)syNetPeerReadU8(&cursor);
	}
	checksum = syNetPeerReadU32(&cursor);
	expected_checksum = syNetPeerChecksumPacket(session_id, ack_tick, packet_seq, player, frame_count, frames);

	if (checksum != expected_checksum)
	{
		sSYNetPeerPacketsDropped++;
		return;
	}
	sSYNetPeerPacketsReceived++;

	if ((sSYNetPeerIsOnlineSession != FALSE) && (player < MAXCONTROLLERS))
	{
		sSYNetPeerOnlineSeatLastSeen[player] = syNetPeerNowMicros();
		sSYNetPeerOnlineSeatEverSeen[player] = TRUE;
	}

	if (sSYNetPeerRecvSeqInitialized == FALSE)
	{
		sSYNetPeerRecvSeqHighWater = packet_seq;
		sSYNetPeerRecvSeqInitialized = TRUE;
	}
	else
	{
		if (packet_seq > sSYNetPeerRecvSeqHighWater)
		{
			sSYNetPeerSeqGaps += packet_seq - sSYNetPeerRecvSeqHighWater - 1U;
			sSYNetPeerRecvSeqHighWater = packet_seq;
		}
		else if (packet_seq == sSYNetPeerRecvSeqHighWater)
		{
			sSYNetPeerSeqDuplicates++;
		}
		else
		{
			sSYNetPeerSeqOutOfOrder++;
		}
	}
	sSYNetPeerLastPeerAckTick = ack_tick;

	if (frame_count > 0)
	{
		u32 oldest_tick_bundle = frames[0].tick;
		u32 newest_tick_bundle = frames[0].tick;

		for (i = 1; i < frame_count; i++)
		{
			if (frames[i].tick < oldest_tick_bundle)
			{
				oldest_tick_bundle = frames[i].tick;
			}
			if (frames[i].tick > newest_tick_bundle)
			{
				newest_tick_bundle = frames[i].tick;
			}
		}
		sSYNetPeerLastPacketOldestTick = oldest_tick_bundle;
		sSYNetPeerLastPacketNewestTick = newest_tick_bundle;
		sSYNetPeerLastPacketTicksValid = TRUE;
	}
	else sSYNetPeerLastPacketTicksValid = FALSE;

	for (i = 0; i < frame_count; i++)
	{
		sb32 is_new_remote_tick = (frames[i].tick > sSYNetPeerHighestRemoteTick) ? TRUE : FALSE;

		if ((is_new_remote_tick != FALSE) && (frames[i].tick < current_tick))
		{
			sSYNetPeerLateFrames++;
		}
		if (is_new_remote_tick != FALSE)
		{
			sSYNetPeerHighestRemoteTick = frames[i].tick;
		}
		syNetInputSetRemoteInput
		(
			(s32)player,
			frames[i].tick,
			frames[i].buttons,
			frames[i].stick_x,
			frames[i].stick_y
		);
		sSYNetPeerFramesStaged++;
		sSYNetPeerInputChecksum = syNetPeerChecksumAccumulateU32(sSYNetPeerInputChecksum, player);
		sSYNetPeerInputChecksum = syNetPeerChecksumAccumulateFrame(sSYNetPeerInputChecksum, &frames[i]);
	}
}

void syNetPeerReceiveRemoteInput(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	u8 buffer[SYNETPEER_PACKET_BYTES];

	while (TRUE)
	{
		int size = recvfrom(sSYNetPeerSocket, buffer, sizeof(buffer), 0, NULL, NULL);

		if (size < 0)
		{
			if (syNetPeerIsWouldBlockError(syNetPeerGetLastSocketError()) == FALSE)
			{
				sSYNetPeerPacketsDropped++;
			}
			break;
		}
		syNetPeerHandlePacket(buffer, (s32)size);
	}
#endif
}

u32 sSYNetPeerInputWaitTimeoutCount;
u32 sSYNetPeerInputWaitLastLogTick;

sb32 syNetPeerOnlineRemoteTickReady(u32 tick)
{
	if (sSYNetPeerIsOnlineSession != FALSE)
	{
		s32 player;

		for (player = 0; player < sSYNetPeerOnlinePlayerCount; player++)
		{
			if (player == sSYNetPeerLocalPlayer)
			{
				continue;
			}
			if ((sSYNetPeerOnlineDroppedSeats & (1u << player)) != 0)
			{
				continue;
			}
			if (syNetInputHasRemoteFrame(player, tick) == FALSE)
			{
				return FALSE;
			}
		}
		return TRUE;
	}
	return syNetInputHasRemoteFrame(sSYNetPeerRemotePlayer, tick);
}

sb32 syNetPeerWaitForRemoteTick(u32 tick)
{
#ifdef SYNETPEER_HAS_SOCKETS
	u32 waited = 0;
	u32 next_resend = 0;

	if ((sSYNetPeerIsActive == FALSE) || (sSYNetPeerIsOnlineSession == FALSE))
	{
		return TRUE;
	}
	if (syNetPeerCheckBattleExecutionReady() == FALSE)
	{
		return FALSE;
	}
	while (syNetPeerOnlineRemoteTickReady(tick) == FALSE)
	{
		syNetPeerReceiveRemoteInput();

		if (syNetPeerOnlineRemoteTickReady(tick) != FALSE)
		{
			break;
		}
		if (waited >= next_resend)
		{
			syNetPeerSendLocalInput();
			next_resend = waited + SYNETPEER_INPUT_WAIT_RESEND_USECS;
		}
		if (waited >= SYNETPEER_INPUT_WAIT_TIMEOUT_USECS)
		{
			sSYNetPeerInputWaitTimeoutCount++;
			sSYNetPeerOnlinePeerLostTimeouts++;

			if (sSYNetPeerIsOnlineSession != FALSE)
			{
				s32 seat;

				for (seat = 0; seat < sSYNetPeerOnlinePlayerCount; seat++)
				{
					if ((seat == sSYNetPeerLocalPlayer) ||
						((sSYNetPeerOnlineDroppedSeats & (1u << seat)) != 0))
					{
						continue;
					}
					if (syNetInputHasRemoteFrame(seat, tick) != FALSE)
					{
						sSYNetPeerOnlineSeatTimeouts[seat] = 0;
						continue;
					}
					if ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePlayerCount > 2))
					{
						u64 now = syNetPeerNowMicros();
						sb32 should_drop = FALSE;

						if (sSYNetPeerOnlineSeatEverSeen[seat] != FALSE)
						{
							if ((now - sSYNetPeerOnlineSeatLastSeen[seat]) >=
								SYNETPEER_SEAT_LEAVE_TIMEOUT_USECS)
							{
								should_drop = TRUE;
							}
						}
						else if ((now - sSYNetPeerOnlineSessionStartMicros) >=
						         SYNETPEER_SEAT_NEVER_SEEN_TIMEOUT_USECS)
						{
							should_drop = TRUE;
						}
						if (should_drop != FALSE)
						{
							sSYNetPeerOnlineDroppedSeats |= (1u << seat);
							port_log("SSB64 NetPeer: seat %d left, dropped from match tick=%u\n", seat, tick);
						}
					}
					else
					{
						sSYNetPeerOnlineSeatTimeouts[seat]++;

						if (sSYNetPeerOnlineSeatTimeouts[seat] >= 2)
						{
							sSYNetPeerOnlineDroppedSeats |= (1u << seat);
							port_log("SSB64 NetPeer: seat %d left, dropped from match tick=%u\n", seat, tick);
						}
					}
				}
			}
			if ((sSYNetPeerOnlinePeerLostTimeouts >= 3) &&
				(sSYNetPeerOnlinePlayerCount <= 2))
			{
				sSYNetPeerOnlinePeerLost = TRUE;
			}

			if ((tick - sSYNetPeerInputWaitLastLogTick) >= SYNETPEER_BARRIER_LOG_INTERVAL)
			{
				sSYNetPeerInputWaitLastLogTick = tick;
				port_log("SSB64 NetPeer: input wait timeout role=%s tick=%u highest_remote=%u timeouts=%u\n",
				         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client", tick,
				         sSYNetPeerHighestRemoteTick, sSYNetPeerInputWaitTimeoutCount);
			}
			return FALSE;
		}
		syNetPeerSleepMicros(SYNETPEER_INPUT_WAIT_STEP_USECS);
		waited += SYNETPEER_INPUT_WAIT_STEP_USECS;
	}
	if (waited >= SYNETPEER_INPUT_WAIT_WARN_USECS)
	{
		port_log("SSB64 NetPeer: input hold role=%s tick=%u waited_us=%u\n",
		         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client", tick, waited);
	}
	sSYNetPeerOnlinePeerLostTimeouts = 0;
	{
		s32 seat;

		for (seat = 0; seat < MAXCONTROLLERS; seat++)
		{
			sSYNetPeerOnlineSeatTimeouts[seat] = 0;
		}
	}
#endif
	return TRUE;
}

#ifdef PORT
void syNetPeerLogNetSyncValidation(u32 tick)
{
	u32 checksums[MAXCONTROLLERS];
	u32 inp_all = 0;
	u32 fighter_hash;
	u32 win_begin = 0;
	u32 win_length = tick;

	if ((sSYNetPeerIsActive == FALSE) || (syNetPeerCheckBattleExecutionReady() == FALSE))
	{
		return;
	}
	if (tick >= SYNETPEER_VALIDATION_INPUT_WINDOW)
	{
		win_begin = tick - SYNETPEER_VALIDATION_INPUT_WINDOW;
		win_length = SYNETPEER_VALIDATION_INPUT_WINDOW;
	}
	syNetInputGetHistoryInputValueChecksumWindow(win_begin, win_length, checksums, &inp_all);

	fighter_hash = syNetSyncHashBattleFighters();

	port_log(
		"SSB64 NetSync: role=%s lp=%d rp=%d tick=%u hist_win=[%u,%u) all=0x%08X p0=0x%08X p1=0x%08X p2=0x%08X p3=0x%08X figh=0x%08X snd_next=%u rcv_hw=%u gap=%u dup=%u ooo=%u puck=%u pko=%u pkn=%u sent=%u recv=%u dropped=%u stg=%u hr=%u late=%u inpchk=0x%08X pkt_valid=%d\n",
		(sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
		sSYNetPeerLocalPlayer,
		sSYNetPeerRemotePlayer,
		tick,
		win_begin,
		win_begin + win_length,
		inp_all,
		checksums[0],
		checksums[1],
		checksums[2],
		checksums[3],
		fighter_hash,
		sSYNetPeerSendSeq,
		sSYNetPeerRecvSeqHighWater,
		sSYNetPeerSeqGaps,
		sSYNetPeerSeqDuplicates,
		sSYNetPeerSeqOutOfOrder,
		sSYNetPeerLastPeerAckTick,
		(sSYNetPeerLastPacketTicksValid != FALSE) ? sSYNetPeerLastPacketOldestTick : (~(u32)0),
		(sSYNetPeerLastPacketTicksValid != FALSE) ? sSYNetPeerLastPacketNewestTick : (~(u32)0),
		sSYNetPeerPacketsSent,
		sSYNetPeerPacketsReceived,
		sSYNetPeerPacketsDropped,
		sSYNetPeerFramesStaged,
		sSYNetPeerHighestRemoteTick,
		sSYNetPeerLateFrames,
		sSYNetPeerInputChecksum,
		sSYNetPeerLastPacketTicksValid);
}
#endif

void syNetPeerLogStats(void)
{
#ifdef PORT
	u32 tick = syNetInputGetTick();

	if ((tick == 0) || ((tick - sSYNetPeerLastLogTick) < SYNETPEER_LOG_INTERVAL))
	{
		return;
	}
	sSYNetPeerLastLogTick = tick;

	port_log("SSB64 NetPeer: role=%s local=%d remote=%d barrier=%d execution_ready=%d tick=%u sent=%u recv=%u dropped=%u staged=%u highest_remote=%u late=%u snd_next=%u rcv_hw=%u seq_gap=%u seq_dup=%u seq_ooo=%u peer_ack=%u inpchk=0x%08X\n",
	         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
	         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer,
	         sSYNetPeerBattleBarrierReleased, syNetPeerCheckBattleExecutionReady(), tick,
	         sSYNetPeerPacketsSent, sSYNetPeerPacketsReceived, sSYNetPeerPacketsDropped,
	         sSYNetPeerFramesStaged, sSYNetPeerHighestRemoteTick, sSYNetPeerLateFrames,
	         sSYNetPeerSendSeq, sSYNetPeerRecvSeqHighWater, sSYNetPeerSeqGaps,
	         sSYNetPeerSeqDuplicates, sSYNetPeerSeqOutOfOrder,
	         sSYNetPeerLastPeerAckTick,
	         sSYNetPeerInputChecksum);

	syNetPeerLogNetSyncValidation(tick);
#endif
}

void syNetPeerLogExecutionHold(void)
{
#ifdef PORT
	if ((sSYNetPeerExecutionHoldFrames == 1) ||
		((sSYNetPeerExecutionHoldFrames % SYNETPEER_BARRIER_LOG_INTERVAL) == 0))
	{
		port_log("SSB64 NetPeer: execution hold role=%s local=%d remote=%d tick=%u hold=%u barrier_wait=%u peer_ready=%d start_sent=%d start_recv=%d highest_remote=%u late=%u\n",
		         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
		         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, syNetInputGetTick(),
		         sSYNetPeerExecutionHoldFrames, sSYNetPeerBattleBarrierWaitFrames,
		         sSYNetPeerBattlePeerReady, sSYNetPeerBattleStartSent,
		         sSYNetPeerBattleStartReceived, sSYNetPeerHighestRemoteTick,
		         sSYNetPeerLateFrames);
	}
#endif
}

void syNetPeerLogExecutionBegin(void)
{
#ifdef PORT
	if (sSYNetPeerExecutionBeginLogged == FALSE)
	{
		sSYNetPeerExecutionBeginLogged = TRUE;
		port_log("SSB64 NetPeer: execution begin role=%s local=%d remote=%d tick=%u hold=%u barrier_wait=%u highest_remote=%u late=%u\n",
		         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
		         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, syNetInputGetTick(),
		         sSYNetPeerExecutionHoldFrames, sSYNetPeerBattleBarrierWaitFrames,
		         sSYNetPeerHighestRemoteTick, sSYNetPeerLateFrames);
	}
#endif
}

void syNetPeerLogBarrierWait(void)
{
#ifdef PORT
	if ((sSYNetPeerBattleBarrierWaitFrames % SYNETPEER_BARRIER_LOG_INTERVAL) == 0)
	{
		port_log("SSB64 NetPeer: barrier wait role=%s local=%d remote=%d tick=%u local_ready=%d peer_ready=%d start_sent=%d start_recv=%d sent=%u recv=%u dropped=%u staged=%u highest_remote=%u late=%u\n",
		         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
		         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, syNetInputGetTick(),
		         sSYNetPeerBattleLocalReady, sSYNetPeerBattlePeerReady,
		         sSYNetPeerBattleStartSent, sSYNetPeerBattleStartReceived, sSYNetPeerPacketsSent,
		         sSYNetPeerPacketsReceived, sSYNetPeerPacketsDropped,
		         sSYNetPeerFramesStaged, sSYNetPeerHighestRemoteTick, sSYNetPeerLateFrames);
	}
#endif
}

void syNetPeerReleaseBattleBarrier(const char *reason)
{
	if (sSYNetPeerBattleBarrierReleased == FALSE)
	{
		sSYNetPeerBattleBarrierReleased = TRUE;

#ifdef PORT
		port_log("SSB64 NetPeer: barrier release role=%s reason=%s local=%d remote=%d tick=%u wait=%u sent=%u recv=%u dropped=%u staged=%u highest_remote=%u late=%u\n",
		         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client", reason,
		         sSYNetPeerLocalPlayer, sSYNetPeerRemotePlayer, syNetInputGetTick(),
		         sSYNetPeerBattleBarrierWaitFrames, sSYNetPeerPacketsSent,
		         sSYNetPeerPacketsReceived, sSYNetPeerPacketsDropped,
		         sSYNetPeerFramesStaged, sSYNetPeerHighestRemoteTick, sSYNetPeerLateFrames);
#endif
	}
}

/* Seats that must report ready / start-ack before this machine begins.
 * 1v1 needs the single peer. Online FFA: the host waits for every client
 * seat and a client waits for the host seat. */
u32 syNetPeerBattleRequiredSeatMask(void)
{
	if ((sSYNetPeerIsOnlineSession == FALSE) || (sSYNetPeerOnlinePlayerCount <= 2))
	{
		return (1u << sSYNetPeerRemotePlayer);
	}
	if (sSYNetPeerBootstrapIsHost != FALSE)
	{
		return (((1u << sSYNetPeerOnlinePlayerCount) - 1u)) & ~(1u << sSYNetPeerLocalPlayer);
	}
	return (1u << sSYNetPeerOnlinePeerPlayers[0]);
}

void syNetPeerUpdateStartBarrier(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	if ((sSYNetPeerBattleBarrierEnabled == FALSE) || (sSYNetPeerBattleBarrierReleased != FALSE))
	{
		return;
	}
	sSYNetPeerBattleBarrierWaitFrames++;
	syNetPeerSendControlPacket(SYNETPEER_PACKET_BATTLE_READY);

	{
		u32 required_mask = syNetPeerBattleRequiredSeatMask();

		if ((sSYNetPeerBattleReadySeatMask & required_mask) == required_mask)
		{
			if (sSYNetPeerBootstrapIsHost != FALSE)
			{
				syNetPeerSendControlPacket(SYNETPEER_PACKET_BATTLE_START);
				sSYNetPeerBattleStartSent = TRUE;

				if ((sSYNetPeerBattleStartSeatMask & required_mask) == required_mask)
				{
					sSYNetPeerBattleStartRepeatFrames = SYNETPEER_BATTLE_START_REPEAT_FRAMES;
					syNetPeerReleaseBattleBarrier("client-ack");
				}
			}
			else if (sSYNetPeerBattleStartReceived != FALSE)
			{
				syNetPeerSendControlPacket(SYNETPEER_PACKET_BATTLE_START);
				sSYNetPeerBattleStartSent = TRUE;
				sSYNetPeerBattleStartRepeatFrames = SYNETPEER_BATTLE_START_REPEAT_FRAMES;
				syNetPeerReleaseBattleBarrier("host-start");
			}
		}
		else if ((sSYNetPeerIsOnlineSession != FALSE) &&
		         (sSYNetPeerBattleBarrierWaitFrames >= SYNETPEER_BATTLE_BARRIER_TIMEOUT_FRAMES))
		{
			sSYNetPeerBattleStartRepeatFrames = SYNETPEER_BATTLE_START_REPEAT_FRAMES;
			syNetPeerReleaseBattleBarrier("timeout");
		}
	}
	syNetPeerLogBarrierWait();
#endif
}

void syNetPeerUpdateBattleGate(void)
{
	if (sSYNetPeerIsActive == FALSE)
	{
		return;
	}
	syNetPeerReceiveRemoteInput();
	syNetPeerUpdateStartBarrier();

	if (syNetPeerCheckBattleExecutionReady() == FALSE)
	{
		sSYNetPeerExecutionHoldFrames++;
		syNetPeerLogExecutionHold();
	}
	else syNetPeerLogExecutionBegin();
}

void syNetPeerUpdate(void)
{
	if (sSYNetPeerIsActive == FALSE)
	{
		return;
	}
	syNetPeerUpdateBattleGate();

	if (syNetPeerCheckBattleExecutionReady() == FALSE)
	{
		return;
	}
	if (sSYNetPeerBattleStartRepeatFrames != 0)
	{
		syNetPeerSendControlPacket(SYNETPEER_PACKET_BATTLE_START);
		sSYNetPeerBattleStartRepeatFrames--;
	}
	syNetPeerSendLocalInput();
	syNetPeerLogStats();
}

void syNetPeerStopVSSession(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	if (sSYNetPeerIsActive != FALSE)
	{
		port_log("SSB64 NetPeer: VS session stop sent=%u recv=%u dropped=%u staged=%u late=%u checksum=0x%08X\n",
		         sSYNetPeerPacketsSent, sSYNetPeerPacketsReceived, sSYNetPeerPacketsDropped,
		         sSYNetPeerFramesStaged, sSYNetPeerLateFrames, sSYNetPeerInputChecksum);
	}
	syNetPeerCloseSocket();
#endif
	sSYNetPeerIsActive = FALSE;
	sSYNetPeerOnlinePeerLostTimeouts = 0;
	sSYNetPeerOnlinePeerLost = FALSE;
	sSYNetPeerOnlineDroppedSeats = 0;
	sSYNetPeerBattleReadySeatMask = 0;
	sSYNetPeerBattleStartSeatMask = 0;
	{
		s32 seat;
		u64 now = syNetPeerNowMicros();

		for (seat = 0; seat < MAXCONTROLLERS; seat++)
		{
			sSYNetPeerOnlineSeatTimeouts[seat] = 0;
			sSYNetPeerOnlineSeatLastSeen[seat] = now;
			sSYNetPeerOnlineSeatEverSeen[seat] = FALSE;
		}
	}

	/* An online match is one battle long: drop the configuration with it so a
	 * following local VS battle does not inherit a dead peer. */
	if (sSYNetPeerIsOnlineSession != FALSE)
	{
		sSYNetPeerIsOnlineSession = FALSE;
		sSYNetPeerIsEnabled = FALSE;
		sSYNetPeerIsConfigured = FALSE;
		sSYNetPeerBootstrapIsEnabled = FALSE;
		sSYNetPeerBootstrapIsHost = FALSE;
		sSYNetPeerOnlinePeerCount = 0;
		sSYNetPeerOnlinePlayerCount = 2;
		syNetPeerResetBattleBarrier();
	}
}

// // // // // // // // // // // //
//                               //
//       ONLINE SESSION          //
//                               //
// // // // // // // // // // // //

/* VS Mode "Online" path. The port layer owns matchmaking; this side owns the
 * match: one shared battle configuration, then the same per-tick input
 * exchange the debug P2P transport uses. The host decides rules, stage and
 * its own fighter; the peer contributes only the fighter it picked. */

s32 sSYNetPeerOnlineFighter = nFTKindMario;
s32 sSYNetPeerOnlineStage = nGRKindCastle;

void syNetPeerResetBattleBarrier(void)
{
	sSYNetPeerBattleReadySeatMask = 0;
	sSYNetPeerBattleStartSeatMask = 0;
	sSYNetPeerBootstrapMetadataApplied = FALSE;
	sSYNetPeerBootstrapPeerReady = FALSE;
	sSYNetPeerBootstrapStartReceived = FALSE;
	sSYNetPeerBattleLocalReady = FALSE;
	sSYNetPeerBattlePeerReady = FALSE;
	sSYNetPeerBattleStartSent = FALSE;
	sSYNetPeerBattleStartReceived = FALSE;
	sSYNetPeerBattleBarrierReleased = TRUE;
	sSYNetPeerBattleBarrierWaitFrames = 0;
	sSYNetPeerBattleStartRepeatFrames = 0;
	sSYNetPeerExecutionHoldFrames = 0;
	sSYNetPeerExecutionBeginLogged = FALSE;
}

sb32 syNetPeerIsOnlineSessionActive(void)
{
	return sSYNetPeerIsOnlineSession;
}

sb32 syNetPeerIsOnlinePeerLost(void)
{
	return ((sSYNetPeerIsOnlineSession != FALSE) && (sSYNetPeerOnlinePeerLost != FALSE)) ? TRUE : FALSE;
}

s32 syNetPeerGetLocalPlayer(void)
{
	return sSYNetPeerLocalPlayer;
}

s32 syNetPeerGetRemotePlayer(void)
{
	return sSYNetPeerRemotePlayer;
}

s32 syNetPeerGetOnlinePlayerCount(void)
{
	return (sSYNetPeerIsOnlineSession != FALSE) ? sSYNetPeerOnlinePlayerCount : 2;
}

u32 syNetPeerGetOnlineDroppedSeatMask(void)
{
	return (sSYNetPeerIsOnlineSession != FALSE) ? sSYNetPeerOnlineDroppedSeats : 0;
}

void syNetPeerSetOnlineFighter(s32 fighter_kind)
{
	sSYNetPeerOnlineFighter = fighter_kind;
}

s32 syNetPeerGetOnlineFighter(void)
{
	return sSYNetPeerOnlineFighter;
}

void syNetPeerSetOnlineStage(s32 stage_kind)
{
	sSYNetPeerOnlineStage = stage_kind;
}

s32 syNetPeerGetOnlineStage(void)
{
	return sSYNetPeerOnlineStage;
}

sb32 syNetPeerStartOnlineSessionMulti(s32 local_player, s32 player_count, const char *bind_address,
                                      sb32 is_host, u32 input_delay, s32 peer_count,
                                      const s32 *peer_players, const char *const *peer_addresses)
{
	syNetPeerStopVSSession();
	syNetPeerResetBattleBarrier();

#ifdef SYNETPEER_HAS_SOCKETS
	if ((local_player < 0) || (local_player >= MAXCONTROLLERS) ||
		(player_count < 2) || (player_count > MAXCONTROLLERS) ||
		(local_player >= player_count) || (peer_count < 1) ||
		(peer_count >= MAXCONTROLLERS) || (peer_players == NULL) || (peer_addresses == NULL))
	{
		port_log("SSB64 NetPeer: online session rejected local=%d players=%d peers=%d\n",
		         local_player, player_count, peer_count);
		return FALSE;
	}
	if (syNetPeerParseIPv4Address(bind_address, &sSYNetPeerBindAddress) == FALSE)
	{
		port_log("SSB64 NetPeer: online session rejected bind=%s\n",
		         (bind_address != NULL) ? bind_address : "(null)");
		return FALSE;
	}
	for (s32 i = 0; i < peer_count; i++)
	{
		if ((peer_players[i] < 0) || (peer_players[i] >= player_count) ||
			(peer_players[i] == local_player) ||
			(syNetPeerParseIPv4Address(peer_addresses[i], &sSYNetPeerOnlinePeerAddresses[i]) == FALSE))
		{
			port_log("SSB64 NetPeer: online session rejected peer=%d addr=%s\n",
			         peer_players[i], (peer_addresses[i] != NULL) ? peer_addresses[i] : "(null)");
			return FALSE;
		}
		sSYNetPeerOnlinePeerPlayers[i] = peer_players[i];
	}
	sSYNetPeerOnlinePeerCount = peer_count;
	sSYNetPeerOnlinePlayerCount = player_count;
	sSYNetPeerPeerAddress = sSYNetPeerOnlinePeerAddresses[0];
	sSYNetPeerLocalPlayer = local_player;
	sSYNetPeerRemotePlayer = peer_players[0];
	sSYNetPeerInputDelay = input_delay;
	sSYNetPeerSessionID = SYNETPEER_DEFAULT_SESSION_ID;
	sSYNetPeerIsEnabled = TRUE;
	sSYNetPeerIsConfigured = TRUE;
	sSYNetPeerIsActive = FALSE;
	/* The battle start barrier only engages for bootstrap-style sessions; the
	 * online match needs it so all peers begin on netinput tick 0. */
	sSYNetPeerBootstrapIsEnabled = TRUE;
	sSYNetPeerBootstrapIsHost = is_host;
	sSYNetPeerIsOnlineSession = TRUE;

	port_log("SSB64 NetPeer: online session begin role=%s local=%d players=%d peers=%d delay=%u bind=%s peer0=%s\n",
	         (is_host != FALSE) ? "host" : "client", local_player, player_count, peer_count,
	         input_delay, bind_address, peer_addresses[0]);
	return TRUE;
#else
	return FALSE;
#endif
}

sb32 syNetPeerStartOnlineSession(s32 local_player, s32 remote_player, const char *bind_address,
                                 const char *peer_address, sb32 is_host, u32 input_delay)
{
	const s32 peer_players[1] = { remote_player };
	const char *peer_addresses[1] = { peer_address };

	return syNetPeerStartOnlineSessionMulti(local_player, 2, bind_address, is_host, input_delay,
	                                        1, peer_players, peer_addresses);
}

void syNetPeerStopOnlineSession(void)
{
	if (sSYNetPeerIsOnlineSession == FALSE)
	{
		return;
	}
	syNetPeerStopVSSession();
	syNetPeerResetBattleBarrier();
	sSYNetPeerIsOnlineSession = FALSE;
	sSYNetPeerIsEnabled = FALSE;
	sSYNetPeerIsConfigured = FALSE;
	sSYNetPeerBootstrapIsEnabled = FALSE;
	sSYNetPeerBootstrapIsHost = FALSE;
	sSYNetPeerOnlinePeerCount = 0;
	sSYNetPeerOnlinePlayerCount = 2;

#ifdef PORT
	port_log("SSB64 NetPeer: online session end\n");
#endif
}

#ifdef SYNETPEER_HAS_SOCKETS
void syNetPeerOnlineSendMetadata(const SYNetInputReplayMetadata *metadata)
{
	u8 buffer[SYNETPEER_BOOTSTRAP_PACKET_BYTES];
	u8 *cursor = buffer;
	u32 checksum;

	syNetPeerWriteU32(&cursor, SYNETPEER_MAGIC);
	syNetPeerWriteU16(&cursor, SYNETPEER_VERSION);
	syNetPeerWriteU16(&cursor, SYNETPEER_PACKET_MATCH_CONFIG);
	syNetPeerWriteU32(&cursor, sSYNetPeerSessionID);
	syNetPeerWriteMetadata(&cursor, metadata);
	checksum = syNetPeerChecksumBytes(buffer, cursor - buffer);
	syNetPeerWriteU32(&cursor, checksum);
	syNetPeerSendBytes(buffer, SYNETPEER_BOOTSTRAP_PACKET_BYTES);
}

/* Drain the online sync socket. Returns TRUE and fills out_metadata when a
 * MATCH_CONFIG arrived; READY / START raise the matching flags. */
sb32 syNetPeerOnlinePoll(SYNetInputReplayMetadata *out_metadata, sb32 *out_peer_ready, sb32 *out_start)
{
	u8 buffer[SYNETPEER_BOOTSTRAP_PACKET_BYTES];
	SYNetInputReplayMetadata metadata;
	const u8 *cursor;
	u32 checksum;
	u32 expected_checksum;
	u32 magic;
	u32 session_id;
	u16 version;
	sb32 got_metadata = FALSE;

	while (TRUE)
	{
		int size = recvfrom(sSYNetPeerSocket, buffer, sizeof(buffer), 0, NULL, NULL);

		if (size < 0)
		{
			if (syNetPeerIsWouldBlockError(syNetPeerGetLastSocketError()) == FALSE)
			{
				sSYNetPeerPacketsDropped++;
			}
			break;
		}
		cursor = buffer;

		if (size == SYNETPEER_CONTROL_PACKET_BYTES)
		{
			u16 packet_type;

			expected_checksum = syNetPeerChecksumBytes(buffer, SYNETPEER_CONTROL_PACKET_BYTES - 4);
			magic = syNetPeerReadU32(&cursor);
			version = syNetPeerReadU16(&cursor);
			packet_type = syNetPeerReadU16(&cursor);
			session_id = syNetPeerReadU32(&cursor);
			checksum = syNetPeerReadU32(&cursor);

			if ((magic != SYNETPEER_MAGIC) || (version != SYNETPEER_VERSION) ||
				(session_id != sSYNetPeerSessionID) || (checksum != expected_checksum))
			{
				sSYNetPeerPacketsDropped++;
				continue;
			}
			if (packet_type == SYNETPEER_PACKET_READY)
			{
				*out_peer_ready = TRUE;
			}
			else if (packet_type == SYNETPEER_PACKET_START)
			{
				*out_start = TRUE;
			}
			continue;
		}
		if (size != SYNETPEER_BOOTSTRAP_PACKET_BYTES)
		{
			sSYNetPeerPacketsDropped++;
			continue;
		}
		expected_checksum = syNetPeerChecksumBytes(buffer, SYNETPEER_BOOTSTRAP_PACKET_BYTES - 4);
		magic = syNetPeerReadU32(&cursor);
		version = syNetPeerReadU16(&cursor);
		(void)syNetPeerReadU16(&cursor);
		session_id = syNetPeerReadU32(&cursor);
		syNetPeerReadMetadata(&cursor, &metadata);
		checksum = syNetPeerReadU32(&cursor);

		if ((magic != SYNETPEER_MAGIC) || (version != SYNETPEER_VERSION) ||
			(session_id != sSYNetPeerSessionID) || (checksum != expected_checksum) ||
			(syNetPeerCheckMetadata(&metadata) == FALSE))
		{
			sSYNetPeerPacketsDropped++;
			continue;
		}
		*out_metadata = metadata;
		got_metadata = TRUE;
	}
	return got_metadata;
}
#endif

void syNetPeerApplyOnlineBattleMetadata(const SYNetInputReplayMetadata *metadata)
{
	sSYNetPeerBootstrapMetadata = *metadata;
	syNetReplayApplyBattleMetadata(metadata);
	syUtilsSetRandomSeed(metadata->rng_seed);
	gSCManagerSceneData.gkind = (u8)metadata->stage_kind;
	gSCManagerSceneData.scene_prev = nSCKindVSMode;
	gSCManagerSceneData.scene_curr = nSCKindVSBattle;
	sSYNetPeerBootstrapMetadataApplied = TRUE;
}

/* Non-blocking: TRUE when the host already started sending its battle
 * configuration. The peer uses it as the "host pressed START" signal; the
 * packet it consumes is redundant because the host keeps resending until the
 * peer answers READY. */
sb32 syNetPeerOnlineHasPendingConfig(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	SYNetInputReplayMetadata metadata;
	sb32 peer_ready = FALSE;
	sb32 start_received = FALSE;

	if ((sSYNetPeerIsOnlineSession == FALSE) || (sSYNetPeerBootstrapIsHost != FALSE))
	{
		return FALSE;
	}
	if (syNetPeerOpenSocket() == FALSE)
	{
		return FALSE;
	}
	return syNetPeerOnlinePoll(&metadata, &peer_ready, &start_received);
#else
	return FALSE;
#endif
}

sb32 syNetPeerSyncOnlineBattle(void)
{
#ifdef SYNETPEER_HAS_SOCKETS
	SYNetInputReplayMetadata local_metadata;
	SYNetInputReplayMetadata merged_metadata;
	SYNetInputReplayMetadata received_metadata;
	sb32 has_received = FALSE;
	sb32 peer_ready = FALSE;
	sb32 start_received = FALSE;
	s32 i;

	if (sSYNetPeerIsOnlineSession == FALSE)
	{
		return FALSE;
	}
	if (syNetPeerOpenSocket() == FALSE)
	{
		return FALSE;
	}
	sSYNetPeerIsActive = TRUE;

	/* Rules come from the VS Mode screen the player just confirmed; the
	 * stage and this peer's fighter come from the online lobby. */
	syNetReplayCaptureBattleMetadata(&gSCManagerTransferBattleState, &local_metadata);
	local_metadata.scene_kind = nSCKindVSBattle;
	local_metadata.player_count = 2;
	local_metadata.game_type = nSCBattleGameTypeRoyal;
	local_metadata.is_stage_select = FALSE;
	local_metadata.stage_kind = (u32)sSYNetPeerOnlineStage;
	local_metadata.item_switch = local_metadata.item_appearance_rate;
	local_metadata.player_kinds[sSYNetPeerLocalPlayer] = nFTPlayerKindMan;
	local_metadata.fighter_kinds[sSYNetPeerLocalPlayer] = (u8)sSYNetPeerOnlineFighter;
	local_metadata.costumes[sSYNetPeerLocalPlayer] = 0;
	local_metadata.shades[sSYNetPeerLocalPlayer] = 0;
	local_metadata.teams[sSYNetPeerLocalPlayer] = (u8)sSYNetPeerLocalPlayer;
	local_metadata.handicaps[sSYNetPeerLocalPlayer] = 9;
	local_metadata.levels[sSYNetPeerLocalPlayer] = 3;
	local_metadata.rng_seed = syUtilsRandSeed();

	merged_metadata = local_metadata;

	if (sSYNetPeerBootstrapIsHost != FALSE)
	{
		s32 remote = sSYNetPeerRemotePlayer;

		/* Placeholder until the peer reports its pick. */
		merged_metadata.player_kinds[remote] = nFTPlayerKindMan;
		merged_metadata.fighter_kinds[remote] = (u8)((sSYNetPeerOnlineFighter == nFTKindMario) ? nFTKindFox : nFTKindMario);
		merged_metadata.costumes[remote] = 0;
		merged_metadata.shades[remote] = 0;
		merged_metadata.teams[remote] = (u8)remote;
		merged_metadata.handicaps[remote] = 9;
		merged_metadata.levels[remote] = 3;

		port_log("SSB64 NetPeer: online sync host waiting for peer pick\n");

		for (i = 0; (i < SYNETPEER_BOOTSTRAP_RETRY_COUNT) && (peer_ready == FALSE); i++)
		{
			syNetPeerOnlineSendMetadata(&merged_metadata);

			if (syNetPeerOnlinePoll(&received_metadata, &peer_ready, &start_received) != FALSE)
			{
				merged_metadata.player_kinds[remote] = received_metadata.player_kinds[remote];
				merged_metadata.fighter_kinds[remote] = received_metadata.fighter_kinds[remote];
				merged_metadata.costumes[remote] = received_metadata.costumes[remote];
				merged_metadata.shades[remote] = received_metadata.shades[remote];
				merged_metadata.teams[remote] = received_metadata.teams[remote];
				merged_metadata.handicaps[remote] = received_metadata.handicaps[remote];
				merged_metadata.levels[remote] = received_metadata.levels[remote];
				has_received = TRUE;
			}
			syNetPeerSleepBootstrapRetry();
		}
		if ((peer_ready == FALSE) || (has_received == FALSE))
		{
			port_log("SSB64 NetPeer: online sync host timed out ready=%d config=%d\n", peer_ready, has_received);
			syNetPeerStopVSSession();
			return FALSE;
		}
		/* Redundant copies: the final config must land before START. */
		for (i = 0; i < 6; i++)
		{
			syNetPeerOnlineSendMetadata(&merged_metadata);
		}
		for (i = 0; i < 6; i++)
		{
			syNetPeerSendControlPacket(SYNETPEER_PACKET_START);
		}
	}
	else
	{
		s32 local = sSYNetPeerLocalPlayer;

		port_log("SSB64 NetPeer: online sync client waiting for host config\n");

		for (i = 0; (i < SYNETPEER_BOOTSTRAP_RETRY_COUNT) && (start_received == FALSE); i++)
		{
			syNetPeerOnlineSendMetadata(&local_metadata);

			if (syNetPeerOnlinePoll(&received_metadata, &peer_ready, &start_received) != FALSE)
			{
				merged_metadata = received_metadata;
				has_received = TRUE;
			}
			if (start_received == FALSE)
			{
				syNetPeerSendControlPacket(SYNETPEER_PACKET_READY);
			}
			syNetPeerSleepBootstrapRetry();
		}
		/* Grace window for a merged config that arrived after START. */
		for (i = 0; i < 40; i++)
		{
			sb32 unneeded_ready = FALSE;
			sb32 unneeded_start = FALSE;

			if (syNetPeerOnlinePoll(&received_metadata, &unneeded_ready, &unneeded_start) != FALSE)
			{
				merged_metadata = received_metadata;
				has_received = TRUE;

				if (received_metadata.player_kinds[local] == nFTPlayerKindMan)
				{
					break;
				}
			}
			syNetPeerSleepMicros(1000);
		}
		if ((has_received == FALSE) || (start_received == FALSE))
		{
			port_log("SSB64 NetPeer: online sync client timed out ready=%d config=%d start=%d\n",
			         peer_ready, has_received, start_received);
			syNetPeerStopVSSession();
			return FALSE;
		}
	}

	syNetPeerApplyOnlineBattleMetadata(&merged_metadata);

	port_log("SSB64 NetPeer: online sync done role=%s stage=%u p0=%u/%u p1=%u/%u seed=%u\n",
	         (sSYNetPeerBootstrapIsHost != FALSE) ? "host" : "client",
	         merged_metadata.stage_kind,
	         merged_metadata.player_kinds[0], merged_metadata.fighter_kinds[0],
	         merged_metadata.player_kinds[1], merged_metadata.fighter_kinds[1],
	         merged_metadata.rng_seed);
	return TRUE;
#else
	return FALSE;
#endif
}
