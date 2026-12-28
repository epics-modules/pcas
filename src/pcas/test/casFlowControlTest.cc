/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that the server releases all subscriptions of a client that
 * disconnects while in flow control mode (after CA_PROTO_EVENTS_OFF).
 *
 * A server and a client using a raw socket run in the same thread. Every
 * value posted by the server is counted until its data gets destroyed.
 * A leaked subscription still references the last value queued for it, so
 * values that survive the client (and the PV) indicate a leak.
 */

#include <stdio.h>
#include <string.h>

#include <vector>

#include "caProto.h"
#include "envDefs.h"
#include "epicsTime.h"
#include "epicsTypes.h"
#include "epicsUnitTest.h"
#include "fdManager.h"
#include "osiSock.h"
#include "testMain.h"

#include "casdef.h"
#include "gddApps.h"
#include "gddAppTable.h"
#include "smartGDDPointer.h"

namespace {

const unsigned nMonitors = 50u;
const unsigned nPosts = 40u; // more than the server queues per monitor
const double timeout = 10.; // seconds
const epicsUInt16 dbrDouble = 6u;
const epicsUInt16 dbeValue = 1u;
const epicsUInt16 minorVersion = 13u;
const epicsUInt16 badCommand = 0xfffe;

int nValues = 0;   // posted values that still exist
int nChannels = 0; // channels that still exist

class CountingDestructor : public gddDestructor {
public:
    CountingDestructor () { nValues++; }
    void run ( void * p )
    {
        delete [] static_cast < aitFloat64 * > ( p );
        nValues--;
    }
};

class TestChannel : public casChannel {
public:
    explicit TestChannel ( const casCtx & ctx ) : casChannel ( ctx ) { nChannels++; }
    ~TestChannel () { nChannels--; }
};

class TestPV : public casPV {
public:
    TestPV () : counter ( 0. ) {}
    const char * getName () const { return "test"; }
    aitEnum bestExternalType () const { return aitEnumFloat64; }
    unsigned maxDimension () const { return 1u; }
    aitIndex maxBound ( unsigned ) const { return 1u; }
    void destroy () {} // owned by the test
    casChannel * createChannel ( const casCtx & ctx,
        const char * const, const char * const )
    {
        return new TestChannel ( ctx );
    }
    caStatus read ( const casCtx &, gdd & prototype )
    {
        smartGDDPointer pValue = makeValue ();
        return gddApplicationTypeTable::app_table.smartCopy (
            & prototype, & ( * pValue ) ) ? S_cas_noConvert : S_casApp_success;
    }
    // any write makes the server post an update
    caStatus write ( const casCtx &, const gdd & )
    {
        this->post ();
        return S_casApp_success;
    }
    void post ()
    {
        smartGDDPointer pValue = makeValue ();
        this->postEvent ( this->getCAS()->valueEventMask (), * pValue );
    }
private:
    double counter;

    smartGDDPointer makeValue ()
    {
        smartGDDPointer pValue (
            new gddAtomic ( gddAppType_value, aitEnumFloat64, 1, 1 ) );
        pValue->unreference (); // the smart pointer has its own reference
        aitFloat64 * pData = new aitFloat64 [1];
        pData[0] = this->counter++;
        pValue->putRef ( pData, new CountingDestructor );
        return pValue;
    }
};

class TestServer : public caServer {
public:
    explicit TestServer ( TestPV & pvIn ) : pv ( pvIn ) {}
    pvExistReturn pvExistTest ( const casCtx &, const caNetAddr &, const char * )
    {
        return pverDoesNotExistHere; // no name resolution needed
    }
    pvAttachReturn pvAttach ( const casCtx &, const char * )
    {
        return this->pv;
    }
private:
    TestPV & pv;
};

void processServer ( unsigned n = 20u )
{
    while ( n-- ) {
        fileDescriptorManager.process ( 0.002 );
    }
}

class Client {
public:
    explicit Client ( unsigned short port ) :
        sid ( 0u ), nCreated ( 0u ), nUpdates ( 0u ), nEchos ( 0u )
    {
        this->sock = epicsSocketCreate ( AF_INET, SOCK_STREAM, IPPROTO_TCP );
        if ( this->sock == INVALID_SOCKET ) {
            testAbort ( "can't create client socket" );
        }
        osiSockAddr addr;
        memset ( & addr, 0, sizeof ( addr ) );
        addr.ia.sin_family = AF_INET;
        addr.ia.sin_addr.s_addr = htonl ( INADDR_LOOPBACK );
        addr.ia.sin_port = htons ( port );
        if ( connect ( this->sock, & addr.sa, sizeof ( addr.ia ) ) ) {
            testAbort ( "can't connect to test server" );
        }
        osiSockIoctl_t yes = 1;
        if ( socket_ioctl ( this->sock, FIONBIO, & yes ) ) {
            testAbort ( "can't set client socket non-blocking" );
        }
    }
    ~Client () { this->close (); }

    void close ()
    {
        if ( this->sock != INVALID_SOCKET ) {
            epicsSocketDestroy ( this->sock );
            this->sock = INVALID_SOCKET;
        }
    }

    // add a message to the output buffer
    void add ( unsigned cmd, unsigned type = 0u, unsigned count = 0u,
        epicsUInt32 cid = 0u, epicsUInt32 available = 0u,
        const void * pPayload = 0, unsigned size = 0u )
    {
        caHdr hdr;
        hdr.m_cmmd = htons ( static_cast < epicsUInt16 > ( cmd ) );
        hdr.m_postsize = htons ( static_cast < epicsUInt16 > ( size ) );
        hdr.m_dataType = htons ( static_cast < epicsUInt16 > ( type ) );
        hdr.m_count = htons ( static_cast < epicsUInt16 > ( count ) );
        hdr.m_cid = htonl ( cid );
        hdr.m_available = htonl ( available );
        const char * p = reinterpret_cast < const char * > ( & hdr );
        this->out.insert ( this->out.end (), p, p + sizeof ( hdr ) );
        if ( size ) {
            p = static_cast < const char * > ( pPayload );
            this->out.insert ( this->out.end (), p, p + size );
        }
    }

    // send all added messages at once
    void flush ()
    {
        int size = static_cast < int > ( this->out.size () );
        if ( send ( this->sock, & this->out[0], size, 0 ) != size ) {
            testAbort ( "client can't send" );
        }
        this->out.clear ();
    }

    // run the server and read responses until counter reaches the value
    bool waitFor ( const unsigned & counter, unsigned value )
    {
        const epicsTime start = epicsTime::getCurrent ();
        while ( counter < value && epicsTime::getCurrent () - start < timeout ) {
            processServer ( 1u );
            this->receive ();
        }
        return counter >= value;
    }

    void receive ()
    {
        char buf[4096];
        int n;
        while ( ( n = recv ( this->sock, buf, sizeof ( buf ), 0 ) ) > 0 ) {
            this->in.insert ( this->in.end (), buf, buf + n );
        }
        size_t pos = 0u;
        caHdr hdr;
        while ( this->in.size () - pos >= sizeof ( hdr ) ) {
            memcpy ( & hdr, & this->in[pos], sizeof ( hdr ) );
            size_t size = sizeof ( hdr ) + ntohs ( hdr.m_postsize );
            if ( this->in.size () - pos < size ) {
                break;
            }
            pos += size;
            switch ( ntohs ( hdr.m_cmmd ) ) {
            case CA_PROTO_CREATE_CHAN:
                this->sid = ntohl ( hdr.m_available );
                this->nCreated++;
                break;
            case CA_PROTO_EVENT_ADD:
                this->nUpdates++;
                break;
            case CA_PROTO_ECHO:
                this->nEchos++;
                break;
            }
        }
        this->in.erase ( this->in.begin (), this->in.begin () + pos );
    }

    // create a channel with many subscriptions
    void subscribe ()
    {
        const char name[8] = "test";
        this->add ( CA_PROTO_VERSION, 0u, minorVersion );
        this->add ( CA_PROTO_CREATE_CHAN, 0u, 0u, 1u, minorVersion,
            name, sizeof ( name ) );
        this->flush ();
        if ( ! this->waitFor ( this->nCreated, 1u ) ) {
            testAbort ( "channel was not created" );
        }

        // struct mon_info: 3 floats, 16 bit mask, 16 bit padding
        epicsUInt16 monInfo[8] = { 0u };
        monInfo[6] = htons ( dbeValue );
        for ( unsigned i = 0u; i < nMonitors; i++ ) {
            this->add ( CA_PROTO_EVENT_ADD, dbrDouble, 1u, this->sid, i,
                monInfo, sizeof ( monInfo ) );
        }
        this->flush ();
        if ( ! this->waitFor ( this->nUpdates, nMonitors ) ) {
            testAbort ( "initial updates were not received" );
        }
    }

    void sync ()
    {
        unsigned n = this->nEchos;
        this->add ( CA_PROTO_ECHO );
        this->flush ();
        if ( ! this->waitFor ( this->nEchos, n + 1u ) ) {
            testAbort ( "server did not reply to echo" );
        }
    }

    epicsUInt32 sid;
    unsigned nCreated;
    unsigned nUpdates;
    unsigned nEchos;
private:
    SOCKET sock;
    std::vector < char > out;
    std::vector < char > in;

    Client ( const Client & );
    Client & operator = ( const Client & );
};

void checkCleanup ()
{
    // the server deletes the client's channels and its event queue in
    // the same call, so there is no need to wait after the channel is gone
    const epicsTime start = epicsTime::getCurrent ();
    while ( nChannels && epicsTime::getCurrent () - start < timeout ) {
        processServer ( 1u );
    }
    testOk ( nChannels == 0, "server deleted the channel" );
    testOk ( nValues == 0, "all posted values released (%d left)", nValues );
    nValues = 0; // don't let a leak affect the following tests
}

void testNormal ( TestPV & pv, unsigned short port )
{
    testDiag ( "Disconnect without flow control" );
    Client client ( port );
    client.subscribe ();
    pv.post ();
    testOk ( client.waitFor ( client.nUpdates, 2u * nMonitors ),
        "client received the update" );
    client.close ();
    checkCleanup ();
}

void testResume ( TestPV & pv, unsigned short port )
{
    testDiag ( "Leave flow control, then disconnect" );
    Client client ( port );
    client.subscribe ();
    client.add ( CA_PROTO_EVENTS_OFF );
    client.sync ();
    processServer ();
    pv.post ();
    processServer ();
    client.receive ();
    testOk ( client.nUpdates == nMonitors, "no updates in flow control" );
    client.add ( CA_PROTO_EVENTS_ON );
    client.flush ();
    testOk ( client.waitFor ( client.nUpdates, 2u * nMonitors ),
        "client received the update after flow control" );
    client.close ();
    checkCleanup ();
}

void testFlowControl ( TestPV & pv, unsigned short port )
{
    testDiag ( "Disconnect in flow control" );
    Client client ( port );
    client.subscribe ();
    client.add ( CA_PROTO_EVENTS_OFF );
    client.sync ();
    processServer (); // server processes the purge event
    for ( unsigned i = 0u; i < nPosts; i++ ) {
        pv.post ();
    }
    processServer ();
    client.receive ();
    testOk ( client.nUpdates == nMonitors, "no updates in flow control" );
    testOk ( nValues > 0, "updates are queued" );
    client.close ();
    checkCleanup ();
}

void testPurgePending ( TestPV &, unsigned short port )
{
    testDiag ( "Disconnect with the purge event still queued" );
    Client client ( port );
    client.subscribe ();
    // The server handles these in one go: it queues the purge event, then
    // the updates caused by the write, then drops the client because of the
    // invalid request - without processing the event queue in between.
    const char value[8] = { 0 };
    client.add ( CA_PROTO_EVENTS_OFF );
    client.add ( CA_PROTO_WRITE, dbrDouble, 1u, client.sid, 0u,
        value, sizeof ( value ) );
    client.add ( badCommand );
    client.flush ();
    checkCleanup ();
}

// find a port that is currently unused
unsigned short findPort ()
{
    SOCKET s = epicsSocketCreate ( AF_INET, SOCK_STREAM, IPPROTO_TCP );
    osiSockAddr addr;
    memset ( & addr, 0, sizeof ( addr ) );
    addr.ia.sin_family = AF_INET;
    addr.ia.sin_addr.s_addr = htonl ( INADDR_LOOPBACK );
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

MAIN ( casFlowControlTest )
{
    testPlan ( 13 );

    osiSockAttach ();
    unsigned short port = findPort ();
    char portStr[16];
    sprintf ( portStr, "%u", port );
    epicsEnvSet ( "EPICS_CAS_SERVER_PORT", portStr );
    epicsEnvSet ( "EPICS_CAS_INTF_ADDR_LIST", "127.0.0.1" );
    epicsEnvSet ( "EPICS_CAS_AUTO_BEACON_ADDR_LIST", "NO" );
    epicsEnvSet ( "EPICS_CAS_BEACON_ADDR_LIST", "127.0.0.1" );

    {
        TestPV pv;
        TestServer server ( pv );
        testNormal ( pv, port );
        testResume ( pv, port );
        testFlowControl ( pv, port );
        testPurgePending ( pv, port );
    }

    osiSockRelease ();
    return testDone ();
}
