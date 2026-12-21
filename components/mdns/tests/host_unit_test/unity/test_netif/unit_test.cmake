# Test netif registration and interface state with the real mdns_netif and mdns_pcb. The networking layer is stubbed.
set(MOCK_FILES "")

list(APPEND SOURCES unity/${UNIT_TESTS}/test_netif.c)
# mdns_netif.c is built in mdns_netif_access.c, which gives the tests access to its state
list(REMOVE_ITEM SOURCES ${MDNS_DIR}/mdns_netif.c)
list(APPEND SOURCES unity/${UNIT_TESTS}/mdns_netif_access.c)
