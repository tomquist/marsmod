// The Beken SDK removes the station's network interface when Wi-Fi is lost and
// adds it again on the next connection, but never frees its DHCP state: 72 bytes
// of heap per reconnect. With -Wl,--wrap=netif_remove (added by codegen), free
// it here. Runs in lwIP's own task, like the original.

#ifdef HAME_AT_WRAP_NETIF_REMOVE

#include <lwip/dhcp.h>
#include <lwip/netif.h>

void __real_netif_remove(struct netif *netif);

void __wrap_netif_remove(struct netif *netif) {
  if (netif != NULL && netif_dhcp_data(netif) != NULL) {
    dhcp_stop(netif);
    dhcp_cleanup(netif);
  }
  __real_netif_remove(netif);
}

#endif
