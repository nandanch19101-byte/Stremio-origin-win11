#ifndef SB_WIN_SYS_SOCKET_H
#define SB_WIN_SYS_SOCKET_H
#include <winsock2.h>
#include <ws2tcpip.h>
#ifndef socklen_t
typedef int sb_socklen_t;
#endif
#endif
