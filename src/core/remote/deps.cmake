# The remote library reaches its server over HTTP through Qt's network module (docs/spec/remote.md).
find_package(Qt6 6.5 REQUIRED COMPONENTS Network)
target_link_libraries(linuxbee_core PUBLIC Qt6::Network)
