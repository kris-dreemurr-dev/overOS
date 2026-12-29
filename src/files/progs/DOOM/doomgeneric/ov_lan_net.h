#ifndef OV_LAN_NET_H
#define OV_LAN_NET_H

#include "doomtype.h"
#include "d_ticcmd.h"

#define OV_DOOM_PORT 2342

typedef struct {
    int active;
    int is_host;
    int local_player;
    int num_players;
    int deathmatch;
    int skill;
    int episode;
    int map;
    int peer_alive;
} ov_lan_state_t;

extern ov_lan_state_t g_ov_lan;

// Returns 1 if -lanhost or -connect is active, 0 for singleplayer.
int  ov_lan_detect_args(void);

// Performs UDP handshake (host waits for HELLO on :2342, client sends HELLO to <ip>:2342).
// Returns 1 on success, 0 on failure/cancel.
int  ov_lan_handshake(int deathmatch, int skill, int episode, int map);

// Sends local ticcmd for `tic` (plus recent history for packet-loss recovery).
void ov_lan_send_tic(int tic, const ticcmd_t *cmd);

// Polls incoming UDP packets, populates peer ticcmds into `cmds_out` array of size `backup_tics`,
// advances `*recvtic`, and handles retransmit/timeout.
// `set_tic_cb` is called with (tic, peer_player, &cmd).
typedef void (*ov_lan_store_fn)(int tic, int player, const ticcmd_t *cmd);
void ov_lan_poll(ov_lan_store_fn store_cb, int *recvtic, int maketic);

void ov_lan_shutdown(void);

#endif
