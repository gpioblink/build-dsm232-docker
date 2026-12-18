#!/bin/sh
# Apply the lease with checked results. The SDK client ignores hook exit status;
# a private checked completion record is required by wlanmgr's startup caller.
helper=/usr/sbin/cnc1800l-dhcp-event
fail()
{
 "$helper" fail
 exit 1
}
case "$1" in
 deconfig)
  "$helper" deconfig || exit 1
  [ -n "$interface" ] && ifconfig "$interface" 0.0.0.0 || fail
  ;;
 leasefail)
  "$helper" leasefail
  exit 1
  ;;
 bound|renew)
  "$helper" check || fail
  ifconfig "$interface" "$ip" netmask "$subnet" || fail
  # Stop even if route deletion keeps succeeding unexpectedly. A delete error
  # cannot establish absence; commit checks the resulting selected gateway.
  remaining=64
  while route del default gw 0.0.0.0 dev "$interface" 2>/dev/null; do
   remaining=$((remaining - 1))
   [ "$remaining" -gt 0 ] || fail
  done
  metric=0
  for gateway in $router; do
   route add default gw "$gateway" dev "$interface" metric "$metric" || fail
   metric=$((metric + 1))
  done
  "$helper" dns || fail
  "$helper" server || fail
  "$helper" commit "$1" || fail
  # Retain the SDK's optional ARP refresh and notification extension after the
  # checked network/UI completion; neither can establish startup success.
  if [ -n "$serverid" ]; then
   arping -c5 "$serverid" -I "$interface" >/dev/null &
  fi
  /dlink/udhcp_script/udhcpc.notify "$serverid" &
  ;;
 *)
  # Preserve the SDK's separate zeroconf/unknown-event behavior.
  exec /dlink/udhcp_script/udhcpc.sdk "$@"
  ;;
esac
exit 0
