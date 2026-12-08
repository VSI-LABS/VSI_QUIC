cmake_minimum_required(VERSION 3.16)
project(vsi_quic C)

set(CMAKE_C_STANDARD 11)
add_compile_options(-Wall -Wextra)

option(BUILD_LEGACY "Build archived legacy v1/v2/v3/v4 and TCP binaries" OFF)

add_executable(vsi_quic
    src/main.c
    src/vsi_config.c
    src/vsi_protocol.c
    src/vsi_cc.c
    src/vsi_sender.c
    src/vsi_receiver.c
    include/vsi_config.h
    include/vsi_protocol.h
    include/vsi_cc.h
    include/vsi_sender.h
    include/vsi_receiver.h
    include/vsi_util.h
)
target_include_directories(vsi_quic PRIVATE include)
target_link_libraries(vsi_quic PRIVATE m)

if(BUILD_LEGACY)
    add_executable(udp_reciever
        legacy/udp_reciever.c legacy/udp_reciever.h
        legacy/protocol.c legacy/protocol.h legacy/bench_util.h
    )
    target_include_directories(udp_reciever PRIVATE legacy)

    add_executable(udp_sender
        legacy/udp_sender.c legacy/udp_sender.h
        legacy/protocol.c legacy/protocol.h legacy/bench_util.h
    )
    target_include_directories(udp_sender PRIVATE legacy)

    add_executable(tcp_receiver legacy/tcp_receiver.c legacy/bench_util.h)
    target_include_directories(tcp_receiver PRIVATE legacy)

    add_executable(tcp_sender legacy/tcp_sender.c legacy/bench_util.h)
    target_include_directories(tcp_sender PRIVATE legacy)

    add_executable(udp_receiver_v2
        legacy/udp_receiver_v2.c legacy/protocol_v2.c legacy/protocol_v2.h legacy/bench_util.h
    )
    target_include_directories(udp_receiver_v2 PRIVATE legacy)

    add_executable(udp_sender_v2
        legacy/udp_sender_v2.c legacy/protocol_v2.c legacy/protocol_v2.h legacy/bench_util.h
    )
    target_include_directories(udp_sender_v2 PRIVATE legacy)

    add_executable(udp_receiver_v3
        legacy/udp_receiver_v3.c legacy/protocol_v2.c legacy/protocol_v2.h
        legacy/cc.c legacy/cc.h legacy/config.c legacy/config.h legacy/bench_util.h
    )
    target_include_directories(udp_receiver_v3 PRIVATE legacy)
    target_link_libraries(udp_receiver_v3 PRIVATE m)

    add_executable(udp_sender_v3
        legacy/udp_sender_v3.c legacy/protocol_v2.c legacy/protocol_v2.h
        legacy/cc.c legacy/cc.h legacy/config.c legacy/config.h legacy/bench_util.h
    )
    target_include_directories(udp_sender_v3 PRIVATE legacy)
    target_link_libraries(udp_sender_v3 PRIVATE m)

    add_executable(udp_receiver_v4
        legacy/udp_receiver_v4.c legacy/protocol_v4.c legacy/protocol_v4.h
        legacy/cc.c legacy/cc.h legacy/config.c legacy/config.h legacy/bench_util.h
    )
    target_include_directories(udp_receiver_v4 PRIVATE legacy)
    target_link_libraries(udp_receiver_v4 PRIVATE m)

    add_executable(udp_sender_v4
        legacy/udp_sender_v4.c legacy/protocol_v4.c legacy/protocol_v4.h
        legacy/cc.c legacy/cc.h legacy/config.c legacy/config.h legacy/bench_util.h
    )
    target_include_directories(udp_sender_v4 PRIVATE legacy)
    target_link_libraries(udp_sender_v4 PRIVATE m)
endif()
