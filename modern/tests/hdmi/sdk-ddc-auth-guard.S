/* Link at auth_transfer_guard.first_stub_vaddr; compare every appended word. */
.syntax unified
.arch armv6
.arm
.text
.global auth_guard
.macro guard name,target
\name:
 push {r0-r3,ip,lr}
 bl \target
 ldr ip,1f
 add ip,pc,ip
 ldr ip,[ip]
 ldrb ip,[ip]
 cmp ip,#0
 pop {r0-r3,ip,lr}
 bxeq lr
 b failure
1: .word 0xfbec-(0x200e0+(\name-auth_guard)+20)
.endm
auth_guard:
 guard first_bksv,0x5668
 guard first_caps,0x5668
 guard write_an,0x568c
 guard write_aksv,0x568c
 guard second_bksv,0x5668
 guard final_caps,0x5668
failure:
 mov r0,#1
 bl 0x5098
 mov r0,#0
 bl 0x5044
 mov r0,#0
 bl 0x529c
 mov r8,#7
 b 0x10ca4
