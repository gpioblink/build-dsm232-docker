"""Opt-in same-endian ARM32 nlctrl/nl80211 transport for the isolated test VM.

No kernel reply, family, device, key, association or packet is synthesized.
This is a test-only pass-through, not general cross-ABI Generic Netlink support.
"""
import hashlib
ORIGINAL='0538eba5231df22295cf56dddc376b5f2ed7ab02ca4eb05687e036a7cb1e9a62'
def patched(original):
 assert hashlib.sha256(original).hexdigest()==ORIGINAL,'Unknown QEMU syscall source'
 text=original.decode();a=text.index('static abi_long do_socket(');b=text.index('\n}',a)+3;body=text[a:b]
 old='    int ret;\n';assert body.count(old)==1
 body=body.replace(old,old+'''    bool dsm232_same_endian_genl = false;

#if defined(__x86_64__) && defined(TARGET_ARM) && \\
    TARGET_ABI_BITS == 32 && !TARGET_BIG_ENDIAN && !HOST_BIG_ENDIAN
    /* Explicit test-only opt-in: nlctrl/nl80211 fixed-width little-endian
     * messages pass unchanged to the real kernel. All normal socket/msghdr/
     * sockaddr/cmsg ABI handling remains QEMU's original implementation.
     * Other Generic Netlink families and cross-endian payloads are untested.
     */
    if (domain == PF_NETLINK && protocol == NETLINK_GENERIC) {
        const char *opt = getenv("DSM232_QEMU_NL80211");
        dsm232_same_endian_genl = opt && !strcmp(opt, "1");
    }
#endif
''')
 old='    if (domain == PF_NETLINK && !(\n';assert body.count(old)==1
 body=body.replace(old,old+'         dsm232_same_endian_genl ||\n')
 old='            case NETLINK_KOBJECT_UEVENT:\n';assert body.count(old)==1
 body=body.replace(old,'''            case NETLINK_GENERIC:
                g_assert(dsm232_same_endian_genl);
                break;
'''+old)
 return (text[:a]+body+text[b:]).encode()
