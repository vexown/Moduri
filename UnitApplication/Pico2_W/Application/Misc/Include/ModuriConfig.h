/**
 * File: ModuriConfig.h
 * Description: Configuration file for the Moduri project. 
 */

 #ifndef MODURICONFIG_H
 #define MODURICONFIG_H
 
 /* Generic macros for turning features ON or OFF */
 #define ON      1
 #define OFF     0
 
 /*******************************************************************************/
 /*                             COMMUNICATION                                   */
 /*******************************************************************************/
 
 /* This option decides if TCP stack on the Pico is set up as TCP server or TCP client */
 #define PICO_W_AS_TCP_SERVER   OFF
 
 /* This option decides if HTTP is enabled on the Pico, it is then included within the TCP stack */
 #define HTTP_ENABLED           OFF
 
 /* Enable this option if you want to set the IP address of the Pico to a static value PICO_W_STATIC_IP_ADDRESS. Otherwise DHCP is used */
 #define USE_STATIC_IP          ON
 
 /* Use this option if you're running the Pico as an Access Point with a TCP server */
 #define PICO_AS_ACCESS_POINT   OFF
 #if (PICO_AS_ACCESS_POINT == ON)
     #if (PICO_W_AS_TCP_SERVER == OFF) 
     #error "PICO_AS_ACCESS_POINT requires PICO_W_AS_TCP_SERVER to be ON" 
     #endif
     #if (HTTP_ENABLED == OFF) 
     #error "PICO_AS_ACCESS_POINT requires HTTP_ENABLED to be ON" 
     #endif
 #endif
 
 /* Use this option to enable printing (or TCP sending) of monitoring data such as Tasks Statistics, Heap and Stack usage etc. */
 #define MONITORING_ENABLED      OFF
 
 /* Use this option to enable a periodically flashing on-board LED which signalizes the software is running (as opposed to being stuck) */
 #define ALIVE_LED_ENABLED       ON
 
 /* Watchdog timer (WDT) is fundamentally a hardware timer that requires periodic "kicks" or "refreshes" from the software to confirm 
 * that the system is running as expected. If the timer expires (i.e., the software fails to refresh it in time), it triggers a 
 predefined action, typically a system reset (which is our case) */
 #define WATCHDOG_ENABLED        ON
 
 /* Enables the OTA (Over-The-Air) firmware update feature. A TCP client will connect to specified server and download updated firmware if available */
 #define OTA_ENABLED             ON
 #if (OTA_ENABLED == ON)
     #if (PICO_W_AS_TCP_SERVER == ON) 
     #error "OTA_ENABLED requires the Pico to be set up as a TCP client"
     #endif
     #if (USE_STATIC_IP == OFF)
     #error "OTA_ENABLED requires USE_STATIC_IP to be ON"
     #endif
 #endif
 
 /* Use this option to print a message for every received packet and every flash sector (LOG_VERBOSE in Common.h). It helps when a download
  * fails halfway. Otherwise keep it OFF: in one update these were about 3000 lines, and most of the 180 KB that were printed (UART log of an
  * update 1.2.0 -> 1.2.0 on a Pico 2 W, 2027-01-01). At 115200 baud, 180 KB take 180000 bytes * 10 bits / 115200 = 15.6 s.
  * Measured on the same board on 2027-01-02, from the start of the download to the end of the image check: 23.9 s with these messages (one update),
  * 8.7 s without them (two updates).
  * Some of the messages are in WiFi_TCP.c, so they also appear outside of updates. */
 #define OTA_VERBOSE_LOGS        OFF
 
 #endif // MODURICONFIG_H
  