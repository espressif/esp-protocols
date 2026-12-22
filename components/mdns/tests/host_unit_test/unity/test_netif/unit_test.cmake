# Test netif registration and interface state with the real mdns_netif and mdns_pcb. The networking layer is stubbed.
set(MOCK_FILES "")

# Predefine one interface, the other slots are free for registered netifs
add_definitions(-DCONFIG_MDNS_PREDEF_NETIF_STA=1)

list(APPEND SOURCES unity/${UNIT_TESTS}/test_netif.c)
