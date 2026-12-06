//
// Created by vithurshan on 12/6/26.
//

#include "udp_reciever.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#define REQUIRED 50

int main() {
    int sockfd = socket(AF_INET,SOCK_DGRAM,0);
    if (sockfd < 0) {
        perror("socket creation failed");
        return -1;
    }
    struct sockaddr_in serv_addr;
    memset(&serv_addr,0,sizeof(serv_addr));
    serv_addr.sin_port = htons(8086);
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sockfd,(struct sockaddr *)&serv_addr,sizeof(serv_addr))<0) {
        perror("bind failed\n");
        close(sockfd);
        return -1;
    }
    char buf[1024];
    struct sockaddr_in client_addr;
    socklen_t len = sizeof(client_addr);
    printf("started listening\n");
    int count = 0;
    while (true) {
        ssize_t rec = recvfrom(sockfd,&buf,sizeof(buf)-1,0,(struct sockaddr *)&client_addr,&len);
        //usleep(1000000);
        if (rec < 0) {
            perror("recvfrom failed\n"); //when timeout set for the socket otherwise it wont occcur in general
            continue;
        }
        int bufff = 1;
        ssize_t ack = sendto(sockfd,&bufff,sizeof(int),0,(struct sockaddr *)&client_addr,len);
        if (ack<0) {
            perror("send ack failed\n");
            continue;
        }

        buf[rec] = '\0';
        // if () {
        //     break;
        // }
        char ip_str[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &client_addr.sin_addr, ip_str, sizeof(ip_str));
        count++;
        if (count==REQUIRED){break;}
        printf("Received %zd bytes from %s:%d -> %s\n",rec, ip_str, ntohs(client_addr.sin_port), buf);
    }
    printf("verified\n");
    close(sockfd);



}
