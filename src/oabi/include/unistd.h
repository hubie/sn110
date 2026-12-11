/*
 * Minimal unistd.h for SN110 OABI build
 */
#ifndef _UNISTD_H
#define _UNISTD_H

#include <stddef.h>
#include <sys/types.h>

ssize_t read(int fd, void *buf, size_t count);
ssize_t write(int fd, const void *buf, size_t count);
int     close(int fd);
int     usleep(unsigned int usec);
int     unlink(const char *path);
int     access(const char *path, int mode);
pid_t   getpid(void);

#define F_OK 0

/* File descriptor constants */
#define STDIN_FILENO  0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2

#endif
