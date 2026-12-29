/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

#ifndef INC_findPort_H
#define INC_findPort_H

#include <string.h>

#include <vector>

#include "epicsUnitTest.h"
#include "osiSock.h"

// bind to a port on the loopback interface, 0 selects any free port
inline bool bindLoopback ( SOCKET s, unsigned short & port )
{
    osiSockAddr addr;
    memset ( & addr, 0, sizeof ( addr ) );
    addr.ia.sin_family = AF_INET;
    addr.ia.sin_addr.s_addr = htonl ( INADDR_LOOPBACK );
    addr.ia.sin_port = htons ( port );
    osiSocklen_t len = sizeof ( addr );
    if ( bind ( s, & addr.sa, sizeof ( addr.ia ) ) ||
            getsockname ( s, & addr.sa, & len ) ) {
        return false;
    }
    port = ntohs ( addr.ia.sin_port );
    return true;
}

/*
 * Find a port for the test server, which needs the same port for TCP and UDP.
 *
 * Windows can reserve ranges of ports for only one of the protocols. Let the
 * system select a free port for TCP and UDP in turn, as it avoids the ranges
 * that are reserved for that protocol, and check the port for the other one.
 */
inline unsigned short findPort ()
{
    std::vector < SOCKET > sockets; // keep them to get a new port every time
    unsigned short port = 0u;
    bool found = false;
    for ( unsigned i = 0u; i < 100u && ! found; i++ ) {
        SOCKET tcp = epicsSocketCreate ( AF_INET, SOCK_STREAM, IPPROTO_TCP );
        SOCKET udp = epicsSocketCreate ( AF_INET, SOCK_DGRAM, IPPROTO_UDP );
        if ( tcp == INVALID_SOCKET || udp == INVALID_SOCKET ) {
            testAbort ( "can't create sockets to find a free port" );
        }
        sockets.push_back ( tcp );
        sockets.push_back ( udp );
        const bool tcpFirst = i % 2u == 0u;
        port = 0u;
        found = bindLoopback ( tcpFirst ? tcp : udp, port ) &&
            bindLoopback ( tcpFirst ? udp : tcp, port );
    }
    for ( size_t i = 0u; i < sockets.size (); i++ ) {
        epicsSocketDestroy ( sockets[i] );
    }
    if ( ! found ) {
        testAbort ( "can't find a free port" );
    }
    return port;
}

#endif // INC_findPort_H
