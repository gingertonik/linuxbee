# The Navidrome page keeps API keys in the system keyring, through QtKeychain (RM-KEYS).
find_package(Qt6Keychain REQUIRED)
target_link_libraries(linuxbee_ui PUBLIC Qt6Keychain::Qt6Keychain)
