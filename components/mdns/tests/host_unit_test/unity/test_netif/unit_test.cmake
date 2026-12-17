# Test netif registration and interface state with the real mdns_netif and mdns_pcb. The networking layer is stubbed.
set(MOCK_FILES "")

list(APPEND SOURCES unity/${UNIT_TESTS}/test_netif.c)
