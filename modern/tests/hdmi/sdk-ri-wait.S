/* Auditable source for prepare-hdmi.py's pinned 28-word replacement.
 * Link .text at 0x10eb4; test compares all bytes with the deployed patch.
 */
.syntax unified
.arch armv6
.arm
.text
.global ri_code
ri_code:
 mov r6, #1000
poll:
 mov r0, #57
 mov r1, #15
 bl 0x56c8
 tst r0, #2
 bne match
 subs r6, r6, #1
 moveq r8, #3
 beq 0x10c70
 mov r0, #1000
 bl 0x51ac
 b poll
match:
 add r0, sp, #15
 bl 0x538c
 ldrb r1, [sp, #15]
 cmp r1, #0
 moveq r8, #3
 beq 0x10c70
 mov r6, #20
hpd:
 bl 0x5488
 mov r8, r0
 cmp r0, #14
 bne 0x10ce4
 mov r0, #1000
 bl 0x51ac
 subs r6, r6, #1
 bne hpd
 nop
