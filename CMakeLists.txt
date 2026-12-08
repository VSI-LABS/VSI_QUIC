cmake_minimum_required(VERSION 4.2.3)
project(quic C)

set(CMAKE_C_STANDARD 11)

include_directories(.)
add_compile_options(-Wall -Wextra)

add_executable(udp_reciever
        udp_reciever.c
        udp_reciever.h
        protocol.c
        protocol.h
        bench_util.h
)
add_executable(
        udp_sender
        udp_sender.c
        udp_sender.h
        protocol.c
        protocol.h
        bench_util.h
)
add_executable(tcp_receiver
        tcp_receiver.c
        bench_util.h
)
add_executable(tcp_sender
        tcp_sender.c
        bench_util.h
)
add_executable(udp_receiver_v2
        udp_receiver_v2.c
        protocol_v2.c
        protocol_v2.h
        bench_util.h
)
add_executable(udp_sender_v2
        udp_sender_v2.c
        protocol_v2.c
        protocol_v2.h
        bench_util.h
)
add_executable(udp_receiver_v3
        udp_receiver_v3.c
        protocol_v2.c
        protocol_v2.h
        cc.c
        cc.h
        config.c
        config.h
        bench_util.h
)
target_link_libraries(udp_receiver_v3 m)
add_executable(udp_sender_v3
        udp_sender_v3.c
        protocol_v2.c
        protocol_v2.h
        cc.c
        cc.h
        config.c
        config.h
        bench_util.h
)
target_link_libraries(udp_sender_v3 m)
add_executable(udp_receiver_v4
        udp_receiver_v4.c
        protocol_v4.c
        protocol_v4.h
        cc.c
        cc.h
        config.c
        config.h
        bench_util.h
)
target_link_libraries(udp_receiver_v4 m)
add_executable(udp_sender_v4
        udp_sender_v4.c
        protocol_v4.c
        protocol_v4.h
        cc.c
        cc.h
        config.c
        config.h
        bench_util.h
)
target_link_libraries(udp_sender_v4 m)
