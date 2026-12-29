/*
Copyright (C) 1996-1997 Id Software, Inc.

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
#include "quakedef.h"

#include "net_loop.h"

extern int       UDP_Init(void);
extern void      UDP_Listen(qboolean state);
extern void      UDP_SearchForHosts(qboolean xmit);
extern qsocket_t *UDP_Connect(char *host);
extern qsocket_t *UDP_CheckNewConnections(void);
extern int       UDP_QGetMessage(qsocket_t *sock);
extern int       UDP_QSendMessage(qsocket_t *sock, sizebuf_t *data);
extern int       UDP_SendUnreliableMessage(qsocket_t *sock, sizebuf_t *data);
extern qboolean  UDP_CanSendMessage(qsocket_t *sock);
extern qboolean  UDP_CanSendUnreliableMessage(qsocket_t *sock);
extern void      UDP_Close(qsocket_t *sock);
extern void      UDP_Shutdown(void);

net_driver_t net_drivers[MAX_NET_DRIVERS] =
{
	{
	"Loopback",
	false,
	Loop_Init,
	Loop_Listen,
	Loop_SearchForHosts,
	Loop_Connect,
	Loop_CheckNewConnections,
	Loop_GetMessage,
	Loop_SendMessage,
	Loop_SendUnreliableMessage,
	Loop_CanSendMessage,
	Loop_CanSendUnreliableMessage,
	Loop_Close,
	Loop_Shutdown
	},
	{
	"overOS UDP",
	false,
	UDP_Init,
	UDP_Listen,
	UDP_SearchForHosts,
	UDP_Connect,
	UDP_CheckNewConnections,
	UDP_QGetMessage,
	UDP_QSendMessage,
	UDP_SendUnreliableMessage,
	UDP_CanSendMessage,
	UDP_CanSendUnreliableMessage,
	UDP_Close,
	UDP_Shutdown
	}
};
int net_numdrivers = 2;

net_landriver_t	net_landrivers[MAX_NET_DRIVERS];
int net_numlandrivers = 0;
