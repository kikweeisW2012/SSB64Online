#ifndef _SYNETPEER_H_
#define _SYNETPEER_H_

#include <PR/ultratypes.h>
#include <ssb_types.h>

extern void syNetPeerInitDebugEnv(void);
extern void syNetPeerStartVSSession(void);
extern sb32 syNetPeerCheckBattleExecutionReady(void);
extern sb32 syNetPeerCheckStartBarrierReleased(void);
extern void syNetPeerUpdateBattleGate(void);
extern void syNetPeerUpdate(void);
extern void syNetPeerStopVSSession(void);
/* Online lockstep: send this tick's frames, then hold (bounded) until the
 * peer's frame for the same tick is staged. */
extern void syNetPeerSendLocalInput(void);
extern sb32 syNetPeerWaitForRemoteTick(u32 tick);

/* User-facing online session, driven by the port layer's VS Mode menu flow.
 *
 * These replace the debug environment variables: the port layer owns
 * matchmaking, calls syNetPeerStartOnlineSession() once two peers know each
 * other's address, and calls syNetPeerSyncOnlineBattle() to make both peers
 * enter the same battle. */
extern sb32 syNetPeerStartOnlineSession(s32 local_player, s32 remote_player, const char *bind_address,
                                        const char *peer_address, sb32 is_host, u32 input_delay);
extern sb32 syNetPeerStartOnlineSessionMulti(s32 local_player, s32 player_count, const char *bind_address,
                                             sb32 is_host, u32 input_delay, s32 peer_count,
                                             const s32 *peer_players, const char *const *peer_addresses);
extern void syNetPeerStopOnlineSession(void);
extern sb32 syNetPeerIsOnlineSessionActive(void);
extern sb32 syNetPeerIsOnlinePeerLost(void);
extern s32 syNetPeerGetLocalPlayer(void);
extern s32 syNetPeerGetRemotePlayer(void);
extern s32 syNetPeerGetOnlinePlayerCount(void);
extern u32 syNetPeerGetOnlineDroppedSeatMask(void);
extern void syNetPeerSetOnlineFighter(s32 fighter_kind);
extern s32 syNetPeerGetOnlineFighter(void);
extern void syNetPeerSetOnlineStage(s32 stage_kind);
extern s32 syNetPeerGetOnlineStage(void);
extern sb32 syNetPeerSyncOnlineBattle(void);
extern sb32 syNetPeerOnlineHasPendingConfig(void);

#endif /* _SYNETPEER_H_ */
