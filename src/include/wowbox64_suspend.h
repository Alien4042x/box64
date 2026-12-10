// SPDX-License-Identifier: MIT
#ifndef WOWBOX64_SUSPEND_H
#define WOWBOX64_SUSPEND_H

#include <stdint.h>

#define WOWBOX64_JIT_SUSPEND_OPCODE 0xec53
#define WOWBOX64_SUSPEND_REQUEST_BIT 0

struct x64emu_s;
int WowBox64_PollSuspend(struct x64emu_s *emu, uintptr_t guest_pc);

#endif
