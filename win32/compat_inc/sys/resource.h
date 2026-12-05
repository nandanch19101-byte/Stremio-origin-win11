#ifndef SB_WIN_SYS_RESOURCE_H
#define SB_WIN_SYS_RESOURCE_H
#ifndef PRIO_PROCESS
#define PRIO_PROCESS 0
#endif
static inline int setpriority(int which, int who, int prio) { (void)which; (void)who; (void)prio; return 0; }
#endif
