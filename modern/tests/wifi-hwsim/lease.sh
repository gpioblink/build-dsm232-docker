#!/bin/sh
# Isolated guest DHCP hook: apply the actual leased IP/router, then let the
# production gateway reader query the real guest route table.
case "$1" in
 bound|renew)
  [ -n "$subnet" ] && [ -n "$router" ] || exit 1
  ifconfig "$interface" "$ip" netmask "$subnet" || exit 1
  set -- $router
  if ! route add default gw "$1" dev "$interface" metric 20; then
   echo "CNC_DHCP_ROUTE_FAILED interface=$interface ip=$ip subnet=$subnet router=$router"
   ifconfig "$interface"
   cat /proc/net/route
   exit 1
  fi
  echo "$ip" >/runconfig/lease
  ;;
esac
