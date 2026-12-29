#define _GNU_SOURCE		// RQUAKE: posix_spawn_file_actions_addclosefrom_np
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
// net_udp.c

#include "quakedef.h"

#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netdb.h>
#include <arpa/inet.h>
#include <unistd.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <sys/param.h>
#include <sys/ioctl.h>
#include <errno.h>

#ifdef __sun__
#include <sys/filio.h>
#endif

#ifdef NeXT
#include <libc.h>
#endif


extern cvar_t hostname;

static int net_acceptsocket = -1;		// socket for fielding new connections
static int net_controlsocket;
static int net_broadcastsocket = 0;
static struct qsockaddr broadcastaddr;

static unsigned long myAddr;

#include "net_udp.h"

//=============================================================================

/*
===============================================================================

RQUAKE: this machine's addresses, looked up when they're needed.

id's code asked for the address of the machine's own name, once, at start-up.
On the Pi that is 127.0.1.1 (/etc/hosts), the network is only turned on when
multiplayer is first used, and a Pi can have two addresses at once: its own
link-local one (169.254.x.y, for a plain cable) and a router's.

===============================================================================
*/

#define	MAX_NETS	8
static struct
{
	unsigned	addr, mask, bcast;		// network byte order
} nets[MAX_NETS];
static int	num_nets;
static int	net_carrier;				// an interface with its cable in

extern char	**environ;

static qboolean UDP_IsLinkLocal (unsigned addr)
{
	return (ntohl(addr) >> 16) == 0xa9fe;	// 169.254.
}

static void UDP_FindAddresses (void)
{
	struct ifaddrs	*list, *a;
	int				i, best = -1;

	num_nets = 0;
	net_carrier = 0;
	if (getifaddrs (&list) != 0)
		list = NULL;
	for (a = list; a; a = a->ifa_next)
	{
		if (!(a->ifa_flags & IFF_UP) || (a->ifa_flags & IFF_LOOPBACK))
			continue;
		if (a->ifa_flags & IFF_RUNNING)
			net_carrier = 1;
		if (!a->ifa_addr || a->ifa_addr->sa_family != AF_INET || num_nets == MAX_NETS)
			continue;
		i = num_nets++;
		nets[i].addr = ((struct sockaddr_in *)a->ifa_addr)->sin_addr.s_addr;
		nets[i].mask = a->ifa_netmask ?
			((struct sockaddr_in *)a->ifa_netmask)->sin_addr.s_addr : 0xffffffff;
		nets[i].bcast = nets[i].addr | ~nets[i].mask;
		// the one to show: a router's rather than link-local
		if (best < 0 || (UDP_IsLinkLocal (nets[best].addr) && !UDP_IsLinkLocal (nets[i].addr)))
			best = i;
	}
	if (list)
		freeifaddrs (list);

	myAddr = best >= 0 ? nets[best].addr : htonl(INADDR_LOOPBACK);
	i = ntohl(myAddr);
	sprintf (my_tcpip_address, "%d.%d.%d.%d", (i >> 24) & 0xff, (i >> 16) & 0xff,
			 (i >> 8) & 0xff, i & 0xff);
}

static qboolean UDP_IsMyAddress (unsigned addr)
{
	int		i;

	if ((ntohl(addr) >> 24) == 127)
		return true;
	for (i = 0; i < num_nets; i++)
		if (nets[i].addr == addr)
			return true;
	return false;
}

qboolean UDP_IsMe (struct qsockaddr *addr)
{
	return UDP_IsMyAddress (((struct sockaddr_in *)addr)->sin_addr.s_addr);
}

// The address `peer` knows this machine by (the one on its network), for
// the server's answer to a search: id's own clients connect to it.
void UDP_AddressFor (struct qsockaddr *peer, struct qsockaddr *addr)
{
	unsigned	p = ((struct sockaddr_in *)peer)->sin_addr.s_addr;
	int			i;

	UDP_FindAddresses ();
	((struct sockaddr_in *)addr)->sin_addr.s_addr = myAddr;
	for (i = 0; i < num_nets; i++)
		if ((p & nets[i].mask) == (nets[i].addr & nets[i].mask))
		{
			((struct sockaddr_in *)addr)->sin_addr.s_addr = nets[i].addr;
			return;
		}
}

/*
============
NET_BringUp

Turn the network on for multiplayer (RQUAKE_NET_CMD: the Pi's rquake-net).
It answers at once; the addresses arrive a few seconds later (NET_State).
Nothing to do without the command: a PC has its network already.
============
*/
void NET_BringUp (void)
{
	static qboolean	done;
	char			*cmd = getenv ("RQUAKE_NET_CMD");
	char			*argv[] = {"sh", "-c", "\"$RQUAKE_NET_CMD\" up >/dev/null 2>&1 &", NULL};
	posix_spawn_file_actions_t	fa;
	pid_t			pid;

	if (done || !tcpipAvailable || !cmd || !*cmd)
		return;
	done = true;
	posix_spawn_file_actions_init (&fa);
	// what it starts lives on after Quake: none of our open files (the
	// display, the game's port) may go with it
	posix_spawn_file_actions_addclosefrom_np (&fa, 3);
	if (posix_spawn (&pid, "/bin/sh", &fa, NULL, argv, environ) == 0)
		waitpid (pid, NULL, 0);		// (only the shell: "up" runs beside us)
	posix_spawn_file_actions_destroy (&fa);
}

int NET_State (void)
{
	if (!tcpipAvailable)
		return NETSTATE_NONE;
	UDP_FindAddresses ();
	if (!net_carrier)
		return NETSTATE_NOCABLE;
	return num_nets ? NETSTATE_READY : NETSTATE_WAITING;
}

// A name for this Pi in the others' server lists. Every card has the same
// host name, so: "pi-" and the end of its Ethernet address.
static void UDP_DefaultName (void)
{
	char	buff[MAXHOSTNAMELEN];
	int		m[6];
	FILE	*f;

	if (Q_strcmp(hostname.string, "UNNAMED") != 0)
		return;
	buff[0] = 0;
	gethostname(buff, MAXHOSTNAMELEN);
	buff[15] = 0;
	if (strcmp (buff, "raspberry-quake") == 0
		&& (f = fopen ("/sys/class/net/eth0/address", "r")))
	{
		if (fscanf (f, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6)
			sprintf (buff, "pi-%02x%02x", m[4] & 255, m[5] & 255);
		fclose (f);
	}
	Cvar_Set ("hostname", buff);
}

int UDP_Init (void)
{
	if (COM_CheckParm ("-noudp"))
		return -1;

	UDP_FindAddresses ();
	UDP_DefaultName ();

	if ((net_controlsocket = UDP_OpenSocket (0)) == -1)
	{	// RQUAKE: no network: single player only, not a fatal error
		Con_Printf("UDP_Init: Unable to open control socket\n");
		return -1;
	}

	Con_Printf("UDP Initialized\n");
	tcpipAvailable = true;

	return net_controlsocket;
}

//=============================================================================

void UDP_Shutdown (void)
{
	UDP_Listen (false);
	UDP_CloseSocket (net_controlsocket);
}

//=============================================================================

void UDP_Listen (qboolean state)
{
	// enable listening
	if (state)
	{
		if (net_acceptsocket != -1)
			return;
		NET_BringUp ();
		// RQUAKE: (id's code ended the game here)
		if ((net_acceptsocket = UDP_OpenSocket (net_hostport)) == -1)
			Con_Printf ("UDP: port %d is in use: other players can't join\n", net_hostport);
		return;
	}

	// disable listening
	if (net_acceptsocket == -1)
		return;
	UDP_CloseSocket (net_acceptsocket);
	net_acceptsocket = -1;
}

//=============================================================================

int UDP_OpenSocket (int port)
{
	int newsocket;
	struct sockaddr_in address;
	qboolean _true = true;

	if ((newsocket = socket (PF_INET, SOCK_DGRAM, IPPROTO_UDP)) == -1)
		return -1;

	if (ioctl (newsocket, FIONBIO, (char *)&_true) == -1)
		goto ErrorReturn;

	address.sin_family = AF_INET;
	address.sin_addr.s_addr = INADDR_ANY;
	address.sin_port = htons(port);
	if( bind (newsocket, (void *)&address, sizeof(address)) == -1)
		goto ErrorReturn;

	return newsocket;

ErrorReturn:
	close (newsocket);
	return -1;
}

//=============================================================================

int UDP_CloseSocket (int socket)
{
	if (socket == net_broadcastsocket)
		net_broadcastsocket = 0;
	return close (socket);
}


//=============================================================================
/*
============
PartialIPAddress

this lets you type only as much of the net address as required, using
the local network components to fill in the rest
============
*/
static int PartialIPAddress (char *in, struct qsockaddr *hostaddr)
{
	char buff[256];
	char *b;
	int addr;
	int num;
	int mask;
	int run;
	int port;
	
	buff[0] = '.';
	b = buff;
	if (strlen(in) >= sizeof(buff) - 1)
		return -1;
	strcpy(buff+1, in);
	if (buff[1] == '.')
		b++;

	addr = 0;
	mask=-1;
	while (*b == '.')
	{
		b++;
		num = 0;
		run = 0;
		while (!( *b < '0' || *b > '9'))
		{
		  num = num*10 + *b++ - '0';
		  if (++run > 3)
		  	return -1;
		}
		if ((*b < '0' || *b > '9') && *b != '.' && *b != ':' && *b != 0)
			return -1;
		if (num < 0 || num > 255)
			return -1;
		mask<<=8;
		addr = (addr<<8) + num;
	}
	
	if (*b++ == ':')
		port = Q_atoi(b);
	else
		port = net_hostport;

	UDP_FindAddresses ();
	hostaddr->sa_family = AF_INET;
	((struct sockaddr_in *)hostaddr)->sin_port = htons((short)port);	
	((struct sockaddr_in *)hostaddr)->sin_addr.s_addr = (myAddr & htonl(mask)) | htonl(addr);
	
	return 0;
}
//=============================================================================

int UDP_Connect (int socket, struct qsockaddr *addr)
{
	return 0;
}

//=============================================================================

int UDP_CheckNewConnections (void)
{
	struct pollfd	p;

	if (net_acceptsocket == -1)
		return -1;

	// RQUAKE: id asked how many bytes wait (FIONREAD) into a long, of
	// which only an int is written; and an empty packet, zero bytes, hid
	// every one after it for good
	p.fd = net_acceptsocket;
	p.events = POLLIN;
	if (poll (&p, 1, 0) == 1)
		return net_acceptsocket;
	return -1;
}

//=============================================================================

// RQUAKE: errors that mean "not now" (a pulled cable, an address not there
// yet): the packet is lost, as any can be, and the connection carries on
// or times out. id's code dropped the connection at once.
static qboolean UDP_NetworkTrouble (void)
{
	switch (errno)
	{
	case EWOULDBLOCK:
	case EINTR:
	case ECONNREFUSED:
	case ENETDOWN:
	case ENETUNREACH:
	case EHOSTDOWN:
	case EHOSTUNREACH:
	case EADDRNOTAVAIL:
	case ENOBUFS:
	case EPERM:
		return true;
	}
	return false;
}

int UDP_Read (int socket, byte *buf, int len, struct qsockaddr *addr)
{
	socklen_t addrlen = sizeof (struct qsockaddr);
	int ret;

	ret = recvfrom (socket, buf, len, 0, (struct sockaddr *)addr, &addrlen);
	if (ret == -1 && UDP_NetworkTrouble ())
		return 0;
	return ret;
}

//=============================================================================

int UDP_MakeSocketBroadcastCapable (int socket)
{
	int				i = 1;

	// make this socket broadcast capable
	if (setsockopt(socket, SOL_SOCKET, SO_BROADCAST, (char *)&i, sizeof(i)) < 0)
		return -1;
	net_broadcastsocket = socket;

	return 0;
}

//=============================================================================

int UDP_Broadcast (int socket, byte *buf, int len)
{
	int ret, i;

	if (socket != net_broadcastsocket)
	{
		if (net_broadcastsocket != 0)
			Sys_Error("Attempted to use multiple broadcasts sockets\n");
		ret = UDP_MakeSocketBroadcastCapable (socket);
		if (ret == -1)
		{
			Con_Printf("Unable to make socket broadcast capable\n");
			return ret;
		}
	}

	// RQUAKE: to each network this machine is on. (id sent one packet to
	// 255.255.255.255, which needs a default route: a Pi on a plain cable
	// has none, and with two addresses it only reached one network.)
	UDP_FindAddresses ();
	((struct sockaddr_in *)&broadcastaddr)->sin_family = AF_INET;
	((struct sockaddr_in *)&broadcastaddr)->sin_port = htons(net_hostport);
	for (i = 0; i < num_nets; i++)
	{
		((struct sockaddr_in *)&broadcastaddr)->sin_addr.s_addr = nets[i].bcast;
		ret = UDP_Write (socket, buf, len, &broadcastaddr);
		if (ret == -1)
			return ret;
	}
	return len;
}

//=============================================================================

int UDP_Write (int socket, byte *buf, int len, struct qsockaddr *addr)
{
	int ret;

	ret = sendto (socket, buf, len, 0, (struct sockaddr *)addr, sizeof(struct qsockaddr));
	if (ret == -1 && UDP_NetworkTrouble ())
		return 0;
	return ret;
}

//=============================================================================

char *UDP_AddrToString (struct qsockaddr *addr)
{
	static char buffer[22];
	int haddr;

	haddr = ntohl(((struct sockaddr_in *)addr)->sin_addr.s_addr);
	sprintf(buffer, "%d.%d.%d.%d:%d", (haddr >> 24) & 0xff, (haddr >> 16) & 0xff, (haddr >> 8) & 0xff, haddr & 0xff, ntohs(((struct sockaddr_in *)addr)->sin_port));
	return buffer;
}

//=============================================================================

int UDP_StringToAddr (char *string, struct qsockaddr *addr)
{
	int ha1, ha2, ha3, ha4, hp;
	int ipaddr;

	sscanf(string, "%d.%d.%d.%d:%d", &ha1, &ha2, &ha3, &ha4, &hp);
	ipaddr = (ha1 << 24) | (ha2 << 16) | (ha3 << 8) | ha4;

	addr->sa_family = AF_INET;
	((struct sockaddr_in *)addr)->sin_addr.s_addr = htonl(ipaddr);
	((struct sockaddr_in *)addr)->sin_port = htons(hp);
	return 0;
}

//=============================================================================

int UDP_GetSocketAddr (int socket, struct qsockaddr *addr)
{
	socklen_t addrlen = sizeof(struct qsockaddr);
	unsigned int a;

	Q_memset(addr, 0, sizeof(struct qsockaddr));
	getsockname(socket, (struct sockaddr *)addr, &addrlen);
	a = ((struct sockaddr_in *)addr)->sin_addr.s_addr;
	if (a == 0 || a == inet_addr("127.0.0.1"))
		((struct sockaddr_in *)addr)->sin_addr.s_addr = myAddr;

	return 0;
}

//=============================================================================

int UDP_GetNameFromAddr (struct qsockaddr *addr, char *name)
{
	// RQUAKE: no name lookup: a local network has no name server, and
	// the game would stand still until it gave up
	Q_strcpy (name, UDP_AddrToString (addr));
	return 0;
}

//=============================================================================

int UDP_GetAddrFromName(char *name, struct qsockaddr *addr)
{
	struct hostent *hostentry;

	if (name[0] >= '0' && name[0] <= '9')
		return PartialIPAddress (name, addr);
	
	hostentry = gethostbyname (name);
	if (!hostentry)
		return -1;

	addr->sa_family = AF_INET;
	((struct sockaddr_in *)addr)->sin_port = htons(net_hostport);	
	((struct sockaddr_in *)addr)->sin_addr.s_addr = *(int *)hostentry->h_addr_list[0];

	return 0;
}

//=============================================================================

int UDP_AddrCompare (struct qsockaddr *addr1, struct qsockaddr *addr2)
{
	if (addr1->sa_family != addr2->sa_family)
		return -1;

	if (((struct sockaddr_in *)addr1)->sin_addr.s_addr != ((struct sockaddr_in *)addr2)->sin_addr.s_addr)
		return -1;

	if (((struct sockaddr_in *)addr1)->sin_port != ((struct sockaddr_in *)addr2)->sin_port)
		return 1;

	return 0;
}

//=============================================================================

int UDP_GetSocketPort (struct qsockaddr *addr)
{
	return ntohs(((struct sockaddr_in *)addr)->sin_port);
}


int UDP_SetSocketPort (struct qsockaddr *addr, int port)
{
	((struct sockaddr_in *)addr)->sin_port = htons(port);
	return 0;
}

//=============================================================================
