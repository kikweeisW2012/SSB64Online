/*
 * Online VS Mode matchmaking.
 *
 * The VS Mode choice asks Local or Online. Local plays the normal SSB64 VS
 * flow. Online opens the solo character select, finds the other players in
 * the background, swaps the chosen fighters and one shared seed, picks a
 * random stage from that seed, and drops every machine into the battle.
 *
 * Two automatic online modes:
 *   1v1        - 2 players, stock rules.
 *   Free For All - 4 players, 3 minute timed, no items.
 */

#pragma once

namespace ssb64::netplay {

/* Start the background search. Call once at boot (port.cpp). */
void Init();

/* Exchange one frame of pad data with the paired instance. Called from
 * syControllerFuncRead(), before any menu or battle reads the pads. */
void Tick();

/* Arm the match transport and give all machines one RNG seed. Called from
 * scVSBattleStartBattle() before the fighters are made. */
void PrepareBattle();

} // namespace ssb64::netplay

/* C surface for the decomp menus. */
extern "C" {
void port_netplay_tick(void);
void port_netplay_prepare_battle(void);
void port_netplay_set_online_mode(int enabled);
int port_netplay_is_online_mode(void);
void port_netplay_set_online_ffa(int enabled);
int port_netplay_is_online_ffa(void);
int port_netplay_online_is_paired(void);
void port_netplay_set_online_fighter(int fighter_kind);
int port_netplay_online_can_start(void);
int port_netplay_online_get_remote_fighter(void);
int port_netplay_online_get_fighter(int seat);
int port_netplay_online_get_player_count(void);
int port_netplay_online_get_local_seat(void);
int port_netplay_online_get_stage(void);
void port_netplay_online_clear_ready(void);
int port_netplay_online_is_local_ready(void);
int port_netplay_online_is_remote_ready(void);
int port_netplay_online_consume_peer_lost(void);
void port_netplay_end_online_battle(void);
int port_netplay_online_take_return(void);
}
