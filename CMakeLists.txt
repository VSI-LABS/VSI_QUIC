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
)
add_executable(
        udp_sender
        udp_sender.c
        udp_sender.h
        protocol.c
        protocol.h
)
