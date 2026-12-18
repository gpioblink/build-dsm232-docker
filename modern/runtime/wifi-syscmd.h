/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef SYSCMD_H
#define SYSCMD_H
int syscmd_init(void);
void syscmd_fin(void);
int mysystem(char *command);
#endif
