#ifndef SB_WIN_POLL_H
#define SB_WIN_POLL_H
#include <winsock2.h>
#include <ws2tcpip.h>
#define poll(fds, nfds, timeout) WSAPoll((fds), (ULONG)(nfds), (timeout))
typedef ULONG nfds_t;
#endif
