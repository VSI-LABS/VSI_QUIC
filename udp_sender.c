//*
// Created by vithurshan on 12/6/26.
//'


#include "udp_sender.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#define REQUIRED 50

int main() {
    int sockfd = socket(AF_INET, SOCK_DGRAM, 0);
    if (sockfd < 0) {
        perror("socket creation failed");
        return -1;
    }
    struct sockaddr_in serv_addr;
    memset(&serv_addr,0,sizeof(serv_addr));
    serv_addr.sin_port = htons(8086);
    serv_addr.sin_family = AF_INET;
    if (inet_pton(AF_INET,"192.168.8.160",&serv_addr.sin_addr)<=0) {
        perror("invalide address");
        close(sockfd);
        return -1;
    }
    int count = 0;
    //char *buff = "hida sugama";
    char msg[128];
    struct timeval tv = {1, 0};
    setsockopt(sockfd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    for (int i =0;i<REQUIRED;i++) {
        snprintf(msg,sizeof(msg),"seq number is %d",i);

        ssize_t sent = sendto(sockfd,msg,strlen(msg),0,(struct sockaddr *)&serv_addr,sizeof(serv_addr));
        if (sent<0) {
            perror("send failed");
        }
        printf("msg sent %d\n",i);
        int ackid;
        ssize_t ack = recvfrom(sockfd,&ackid,sizeof(int),0,NULL,NULL);
        if (ack<0) {
            printf("timeout for seq %d\n",i);
            i--;
            continue;
        }
        count++;
        printf("acknoleged seq %d - %d\n",i,ackid);



    }
    printf("count is %d \n",count);
    if (count==REQUIRED){printf("all acks recieved\n");}
    close(sockfd);
    return 0;
}