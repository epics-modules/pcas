/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that the server still answers UDP search requests after receiving
 * invalid datagrams.
 *
 * The datagrams are sent in bursts, before the server gets to run, so that
 * it finds several of them in its input buffer. A server that stops at the
 * first invalid datagram falls behind, and stops reading from the socket
 * when that buffer is full.
 */

#include <stdio.h>
#include <string.h>

#include "caProto.h"
#include "envDefs.h"
#include "epicsThread.h"
#include "epicsTime.h"
#include "epicsTypes.h"
#include "epicsUnitTest.h"
#include "errlog.h"
#include "fdManager.h"
#include "osiSock.h"
#include "testMain.h"

#include "casdef.h"

namespace {

const double timeout = 5.; // seconds
const epicsUInt16 minorVersion = 13u;
const epicsUInt16 badCommand = 0xfffe;

class TestServer : public caServer {
public:
    pvExistReturn pvExistTest ( const casCtx &, const caNetAddr &, const char * )
    {
        return pverExistsHere;
    }
};

osiSockAddr loopback ( unsigned short port )
{
    osiSockAddr addr;
    memset ( & addr, 0, sizeof ( addr ) );
    addr.ia.sin_family = AF_INET;
    addr.ia.sin_addr.s_addr = htonl ( INADDR_LOOPBACK );
    addr.ia.sin_port = htons ( port );
    return addr;
}

class Client {
public:
    explicit Client ( unsigned short port )
    {
        this->sock = epicsSocketCreate ( AF_INET, SOCK_DGRAM, 0 );
        if ( this->sock == INVALID_SOCKET ) {
            testAbort ( "can't create client socket" );
        }
        osiSockAddr addr = loopback ( port );
        if ( connect ( this->sock, & addr.sa, sizeof ( addr.ia ) ) ) {
            testAbort ( "can't connect client socket" );
        }
        osiSockIoctl_t yes = 1;
        if ( socket_ioctl ( this->sock, FIONBIO, & yes ) ) {
            testAbort ( "can't set client socket non-blocking" );
        }
    }
    ~Client () { epicsSocketDestroy ( this->sock ); }

    void sendInvalid ()
    {
        this->send ( badCommand, 0u, 0u, 0u, 0, 0u );
    }

    void sendSearch ( epicsUInt32 id )
    {
        const char name[8] = "test";
        this->send ( CA_PROTO_SEARCH, DONTREPLY, minorVersion, id,
            name, sizeof ( name ) );
    }

    // run the server until it answers the search with this id
    bool waitForReply ( epicsUInt32 id )
    {
        const epicsTime start = epicsTime::getCurrent ();
        while ( epicsTime::getCurrent () - start < timeout ) {
            fileDescriptorManager.process ( 0.002 );
            char buf[2048];
            int n;
            while ( ( n = recv ( this->sock, buf, sizeof ( buf ), 0 ) ) > 0 ) {
                if ( containsReply ( buf, static_cast < size_t > ( n ), id ) ) {
                    return true;
                }
            }
        }
        return false;
    }

private:
    SOCKET sock;

    static bool containsReply ( const char * pBuf, size_t size, epicsUInt32 id )
    {
        caHdr hdr;
        size_t pos = 0u;
        while ( pos + sizeof ( hdr ) <= size ) {
            memcpy ( & hdr, pBuf + pos, sizeof ( hdr ) );
            if ( ntohs ( hdr.m_cmmd ) == CA_PROTO_SEARCH &&
                    ntohl ( hdr.m_available ) == id ) {
                return true;
            }
            pos += sizeof ( hdr ) + ntohs ( hdr.m_postsize );
        }
        return false;
    }

    void send ( epicsUInt16 cmd, epicsUInt16 type, epicsUInt16 count,
        epicsUInt32 id, const char * pPayload, epicsUInt16 payloadSize )
    {
        char buf[64];
        caHdr hdr;
        hdr.m_cmmd = htons ( cmd );
        hdr.m_postsize = htons ( payloadSize );
        hdr.m_dataType = htons ( type );
        hdr.m_count = htons ( count );
        hdr.m_cid = htonl ( id );
        hdr.m_available = htonl ( id );
        memcpy ( buf, & hdr, sizeof ( hdr ) );
        if ( payloadSize ) {
            memcpy ( buf + sizeof ( hdr ), pPayload, payloadSize );
        }
        const int size = static_cast < int > ( sizeof ( hdr ) ) + payloadSize;
        // a burst may temporarily fill the send buffer
        for ( unsigned i = 0u; i < 100u; i++ ) {
            if ( ::send ( this->sock, buf, size, 0 ) == size ) {
                return;
            }
            if ( SOCKERRNO != SOCK_EWOULDBLOCK ) {
                break;
            }
            epicsThreadSleep ( 0.01 );
        }
        char errBuf[64];
        epicsSocketConvertErrnoToString ( errBuf, sizeof ( errBuf ) );
        testAbort ( "client can't send: %s", errBuf );
    }

    Client ( const Client & );
    Client & operator = ( const Client & );
};

void testBurst ( unsigned short port, unsigned nInvalid )
{
    testDiag ( "%u invalid datagrams", nInvalid );
    Client client ( port );
    for ( unsigned i = 0u; i < nInvalid; i++ ) {
        client.sendInvalid ();
    }
    client.sendSearch ( 1u );
    testOk ( client.waitForReply ( 1u ), "search in the same burst is answered" );
    client.sendSearch ( 2u );
    testOk ( client.waitForReply ( 2u ), "later search is answered" );
}

// find a port that is currently unused
unsigned short findPort ()
{
    SOCKET s = epicsSocketCreate ( AF_INET, SOCK_STREAM, IPPROTO_TCP );
    osiSockAddr addr = loopback ( 0u );
    osiSocklen_t len = sizeof ( addr );
    if ( s == INVALID_SOCKET ||
            bind ( s, & addr.sa, sizeof ( addr.ia ) ) ||
            getsockname ( s, & addr.sa, & len ) ) {
        testAbort ( "can't find a free port" );
    }
    epicsSocketDestroy ( s );
    return ntohs ( addr.ia.sin_port );
}

} // namespace

MAIN ( casInvalidDatagramTest )
{
    testPlan ( 8 );

    osiSockAttach ();
    unsigned short port = findPort ();
    char portStr[16];
    sprintf ( portStr, "%u", port );
    epicsEnvSet ( "EPICS_CAS_SERVER_PORT", portStr );
    epicsEnvSet ( "EPICS_CAS_INTF_ADDR_LIST", "127.0.0.1" );
    epicsEnvSet ( "EPICS_CAS_AUTO_BEACON_ADDR_LIST", "NO" );
    epicsEnvSet ( "EPICS_CAS_BEACON_ADDR_LIST", "127.0.0.1" );
    eltc ( 0 ); // the server logs every invalid datagram

    {
        TestServer server;
        testBurst ( port, 0u );
        testBurst ( port, 1u );
        testBurst ( port, 5u );
        testBurst ( port, 150u );
    }

    eltc ( 1 );
    osiSockRelease ();
    return testDone ();
}
