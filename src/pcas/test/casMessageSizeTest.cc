/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that the server validates the sizes, counts and strings in the
 * messages that it receives from clients.
 *
 * A server and a client using raw sockets run in the same thread. A server
 * without these checks may crash, which also fails this test.
 */

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

#include "caerr.h"
#include "caProto.h"
#include "db_access.h"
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

const double timeout = 10.; // seconds
const epicsUInt16 dbeValue = 1u;
const epicsUInt16 minorVersion = 13u;
const epicsUInt32 invalidId = 0xffffffff;

const unsigned nArray = 4u;
// this number of 8 byte elements needs 8 bytes in 32 bit arithmetic
const unsigned nHuge = 0x20000001;

std::string userName; // names that the server got with the last channel
std::string hostName;
unsigned nSearches = 0u;

class TestPV : public casPV {
public:
    TestPV ( const char * pNameIn, unsigned countIn ) :
        nWrites ( 0u ), name ( pNameIn ), count ( countIn ) {}
    const char * getName () const { return this->name; }
    aitEnum bestExternalType () const { return aitEnumFloat64; }
    unsigned maxDimension () const { return this->count > 1u ? 1u : 0u; }
    aitIndex maxBound ( unsigned ) const { return this->count; }
    void destroy () {} // owned by the test
    casChannel * createChannel ( const casCtx & ctx,
        const char * const pUserName, const char * const pHostName )
    {
        userName = pUserName;
        hostName = pHostName;
        return this->casPV::createChannel ( ctx, pUserName, pHostName );
    }
    caStatus read ( const casCtx &, gdd & prototype )
    {
        smartGDDPointer pValue ( new gddScalar ( gddAppType_value, aitEnumFloat64 ) );
        pValue->unreference (); // the smart pointer has its own reference
        pValue->putConvert ( 42. );
        return gddApplicationTypeTable::app_table.smartCopy (
            & prototype, & ( * pValue ) ) ? S_cas_noConvert : S_casApp_success;
    }
    caStatus write ( const casCtx &, const gdd & value )
    {
        this->nWrites++;
        this->written.assign ( value.getDataSizeElements (), 0. );
        if ( value.isScalar () ) {
            value.getConvert ( this->written[0] );
        }
        else {
            value.get ( & this->written[0] ); // copies all elements
        }
        return S_casApp_success;
    }

    unsigned nWrites;
    std::vector < aitFloat64 > written;
private:
    const char * name;
    unsigned count;
};

class TestServer : public caServer {
public:
    TestServer () :
        scalar ( "scalar", 1u ), array ( "array", nArray ), huge ( "huge", nHuge ) {}
    pvExistReturn pvExistTest ( const casCtx &, const caNetAddr &, const char * pName )
    {
        nSearches++;
        return this->find ( pName ) ? pverExistsHere : pverDoesNotExistHere;
    }
    pvAttachReturn pvAttach ( const casCtx &, const char * pName )
    {
        TestPV * pPV = this->find ( pName );
        if ( ! pPV ) {
            return S_casApp_pvNotFound;
        }
        return * pPV;
    }

    TestPV scalar;
    TestPV array;
    TestPV huge;
private:
    TestPV * find ( const char * pName )
    {
        TestPV * pvs[] = { & this->scalar, & this->array, & this->huge };
        for ( unsigned i = 0u; i < 3u; i++ ) {
            if ( strcmp ( pName, pvs[i]->getName () ) == 0 ) {
                return pvs[i];
            }
        }
        return 0;
    }
};

struct Message {
    unsigned cmd;
    unsigned type;
    epicsUInt32 count;
    epicsUInt32 cid;
    epicsUInt32 available;
    std::string payload;
};

template < class T > void append ( std::string & s, T value )
{
    s.append ( reinterpret_cast < const char * > ( & value ), sizeof ( value ) );
}

template < class T > T extract ( const std::string & s, size_t pos )
{
    T value;
    memcpy ( & value, s.data () + pos, sizeof ( value ) );
    return value;
}

// Build a message. The payload is sent as it is, and does not need to
// match the payload size in the header.
std::string message ( unsigned cmd, epicsUInt32 payloadSize, unsigned type,
    epicsUInt32 count, epicsUInt32 cid, epicsUInt32 available,
    const std::string & payload = std::string () )
{
    bool extended = payloadSize >= 0xffff || count >= 0xffff;
    std::string msg;
    append ( msg, htons ( static_cast < epicsUInt16 > ( cmd ) ) );
    append ( msg, htons ( static_cast < epicsUInt16 > ( extended ? 0xffff : payloadSize ) ) );
    append ( msg, htons ( static_cast < epicsUInt16 > ( type ) ) );
    append ( msg, htons ( static_cast < epicsUInt16 > ( extended ? 0u : count ) ) );
    append < epicsUInt32 > ( msg, htonl ( cid ) );
    append < epicsUInt32 > ( msg, htonl ( available ) );
    if ( extended ) {
        append < epicsUInt32 > ( msg, htonl ( payloadSize ) );
        append < epicsUInt32 > ( msg, htonl ( count ) );
    }
    return msg + payload;
}

// nil terminate a string and pad it to a multiple of 8 bytes
std::string padded ( const std::string & s )
{
    std::string result ( s );
    result.resize ( ( s.size () + 8u ) / 8u * 8u, '\0' );
    return result;
}

// doubles in network byte order
std::string doubles ( unsigned count, double first )
{
    std::string result;
    for ( unsigned i = 0u; i < count; i++ ) {
        union { epicsFloat64 f; epicsUInt32 l[2]; char c[8]; } u;
        u.f = first + i;
        const epicsUInt16 one = 1u;
        if ( * reinterpret_cast < const char * > ( & one ) ) { // little endian
            for ( unsigned j = 0u; j < 4u; j++ ) {
                char tmp = u.c[j];
                u.c[j] = u.c[7u - j];
                u.c[7u - j] = tmp;
            }
        }
        result.append ( u.c, sizeof ( u.c ) );
    }
    return result;
}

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
    Client ( int type, unsigned short port ) : disconnected ( false )
    {
        this->sock = epicsSocketCreate ( AF_INET, type, 0 );
        if ( this->sock == INVALID_SOCKET ) {
            testAbort ( "can't create client socket" );
        }
        osiSockAddr addr = loopback ( port );
        if ( connect ( this->sock, & addr.sa, sizeof ( addr.ia ) ) ) {
            testAbort ( "can't connect to test server" );
        }
        osiSockIoctl_t yes = 1;
        if ( socket_ioctl ( this->sock, FIONBIO, & yes ) ) {
            testAbort ( "can't set client socket non-blocking" );
        }
    }
    ~Client () { epicsSocketDestroy ( this->sock ); }

    void sendRaw ( const std::string & data )
    {
        int size = static_cast < int > ( data.size () );
        if ( send ( this->sock, data.data (), size, 0 ) != size ) {
            testAbort ( "client can't send" );
        }
    }

    // run the server until a response with this command arrives,
    // earlier responses are dropped
    bool waitFor ( unsigned cmd, Message & msg )
    {
        const epicsTime start = epicsTime::getCurrent ();
        while ( true ) {
            while ( this->next ( msg ) ) {
                if ( msg.cmd == cmd ) {
                    return true;
                }
            }
            if ( this->disconnected ||
                    epicsTime::getCurrent () - start > timeout ) {
                testDiag ( "no response with command %u (%s)", cmd,
                    this->disconnected ? "disconnected" : "timeout" );
                memset ( & msg.cmd, 0, sizeof ( msg.cmd ) );
                msg.payload.clear ();
                msg.type = msg.count = msg.cid = msg.available = 0u;
                return false;
            }
            this->process ();
        }
    }

    bool waitForDisconnect ()
    {
        const epicsTime start = epicsTime::getCurrent ();
        while ( ! this->disconnected &&
                epicsTime::getCurrent () - start < timeout ) {
            this->process ();
        }
        return this->disconnected;
    }

    // true if the server still handles requests
    bool alive ()
    {
        Message msg;
        this->sendRaw ( message ( CA_PROTO_ECHO, 0u, 0u, 0u, 0u, 0u ) );
        return this->waitFor ( CA_PROTO_ECHO, msg );
    }

    // returns the server's id of the channel
    epicsUInt32 createChannel ( const char * pName )
    {
        const std::string name = padded ( pName );
        this->sendRaw ( message ( CA_PROTO_VERSION, 0u, 0u, minorVersion, 0u, 0u ) +
            message ( CA_PROTO_CREATE_CHAN, static_cast < epicsUInt32 > ( name.size () ),
                0u, 0u, 1u, minorVersion, name ) );
        Message msg;
        if ( ! this->waitFor ( CA_PROTO_CREATE_CHAN, msg ) ) {
            testAbort ( "channel was not created" );
        }
        return msg.available;
    }

    void process ()
    {
        fileDescriptorManager.process ( 0.002 );
        char buf[4096];
        int n;
        while ( ( n = recv ( this->sock, buf, sizeof ( buf ), 0 ) ) > 0 ) {
            this->in.append ( buf, n );
        }
        if ( n == 0 || SOCKERRNO == SOCK_ECONNRESET ) {
            this->disconnected = true;
        }
    }

    bool disconnected;
private:
    SOCKET sock;
    std::string in;

    // remove the next complete response from the input buffer
    bool next ( Message & msg )
    {
        size_t hdrSize = 16u;
        if ( this->in.size () < hdrSize ) {
            return false;
        }
        msg.cmd = ntohs ( extract < epicsUInt16 > ( this->in, 0u ) );
        size_t size = ntohs ( extract < epicsUInt16 > ( this->in, 2u ) );
        msg.type = ntohs ( extract < epicsUInt16 > ( this->in, 4u ) );
        msg.count = ntohs ( extract < epicsUInt16 > ( this->in, 6u ) );
        msg.cid = ntohl ( extract < epicsUInt32 > ( this->in, 8u ) );
        msg.available = ntohl ( extract < epicsUInt32 > ( this->in, 12u ) );
        if ( size == 0xffff ) {
            hdrSize = 24u;
            if ( this->in.size () < hdrSize ) {
                return false;
            }
            size = ntohl ( extract < epicsUInt32 > ( this->in, 16u ) );
            msg.count = ntohl ( extract < epicsUInt32 > ( this->in, 20u ) );
        }
        if ( this->in.size () - hdrSize < size ) {
            return false;
        }
        msg.payload = this->in.substr ( hdrSize, size );
        this->in.erase ( 0u, hdrSize + size );
        return true;
    }

    Client ( const Client & );
    Client & operator = ( const Client & );
};

// check for an error response with the given status
bool testError ( Client & client, epicsUInt32 status, const char * pWhat )
{
    Message msg;
    client.waitFor ( CA_PROTO_ERROR, msg );
    return testOk ( msg.cmd == CA_PROTO_ERROR && msg.available == status,
        "%s: error status %u (expected %u)", pWhat, msg.available, status );
}

void testStreamSizes ( unsigned short port )
{
    testDiag ( "TCP: message sizes that wrap around" );
    // header + payload is 0 and 16 in 32 bit arithmetic
    const epicsUInt32 sizes[] = { 0xffffffe8, 0xfffffff8 };
    for ( unsigned i = 0u; i < 2u; i++ ) {
        Client client ( SOCK_STREAM, port );
        client.sendRaw ( message ( CA_PROTO_ECHO, sizes[i], 0u, 0u, 0u, 0u ) );
        testError ( client, ECA_TOLARGE, "wrapping size" );
        testOk ( client.waitForDisconnect (), "client is disconnected" );
    }

    testDiag ( "TCP: message size that wraps when rounded up for the buffer" );
    {
        Client client ( SOCK_STREAM, port );
        client.sendRaw ( message ( CA_PROTO_ECHO, 0xffffffe0, 0u, 0u, 0u, 0u,
            std::string ( 8192u, 'x' ) ) );
        testError ( client, ECA_TOLARGE, "huge size" );
        // the server discards the payload
        client.sendRaw ( std::string ( 8192u, 'x' ) );
        for ( unsigned i = 0u; i < 20u; i++ ) {
            client.process ();
        }
        testOk ( ! client.disconnected, "client stays connected" );
    }

    testDiag ( "TCP: valid message with extended header" );
    {
        Client client ( SOCK_STREAM, port );
        const std::string payload ( 0x10000, 'x' );
        client.sendRaw ( message ( CA_PROTO_ECHO, 0x10000, 0u, 0u, 0u, 0u, payload ) );
        Message msg;
        client.waitFor ( CA_PROTO_ECHO, msg );
        testOk ( msg.payload == payload, "large echo returns the payload" );
    }
}

void testDatagramSizes ( unsigned short port )
{
    testDiag ( "UDP: message sizes that wrap around" );
    Client client ( SOCK_DGRAM, port );
    const std::string name = padded ( "scalar" );
    const epicsUInt32 sizes[] = { 0xffffffe8, 0xfffffff8 };
    for ( unsigned i = 0u; i < 2u; i++ ) {
        client.sendRaw ( message ( CA_PROTO_SEARCH, sizes[i], DONTREPLY,
            minorVersion, 1u, 1u, name ) );
        testError ( client, ECA_TOLARGE, "wrapping size" );
    }
    testOk ( nSearches == 0u, "no search was handled" );

    Message msg;
    client.sendRaw ( message ( CA_PROTO_SEARCH, static_cast < epicsUInt32 > ( name.size () ),
        DONTREPLY, minorVersion, 1u, 1u, name ) );
    testOk ( client.waitFor ( CA_PROTO_SEARCH, msg ), "valid search is answered" );
}

void testNames ( unsigned short port )
{
    const unsigned cmds[] = { CA_PROTO_HOST_NAME, CA_PROTO_CLIENT_NAME };
    const char * const what[] = { "host name", "client name" };
    const std::string * const pNames[] = { & hostName, & userName };

    for ( unsigned i = 0u; i < 2u; i++ ) {
        testDiag ( "Validation of the %s", what[i] );
        {
            Client client ( SOCK_STREAM, port );
            const std::string longest ( 511u, 'x' );
            client.sendRaw ( message ( cmds[i], 512u, 0u, 0u, 0u, 0u, padded ( longest ) ) );
            client.createChannel ( "scalar" );
            testOk ( * pNames[i] == longest, "%s with 511 characters is accepted", what[i] );

            // refused after creating a channel, the response contains the name
            const char * const formats[] = { "%08x.%08x.%08x", "%2000d" };
            for ( unsigned j = 0u; j < 2u; j++ ) {
                const std::string name = padded ( formats[j] );
                client.sendRaw ( message ( cmds[i], static_cast < epicsUInt32 > ( name.size () ),
                    0u, 0u, 0u, 0u, name ) );
                Message msg;
                client.waitFor ( CA_PROTO_ERROR, msg );
                // the text follows a copy of the request header
                std::string text;
                if ( msg.payload.size () > 16u ) {
                    text = msg.payload.c_str () + 16u;
                }
                testOk ( msg.available == ECA_UNAVAILINSERV && text == formats[j],
                    "%s \"%s\" is not used as format string", what[i], formats[j] );
            }
            testOk ( client.alive (), "client stays connected" );
        }

        const std::string bad[] = {
            std::string (), std::string ( 8u, 'x' ), padded ( std::string ( 512u, 'x' ) )
        };
        const char * const badWhat[] = { "missing", "unterminated", "too long" };
        for ( unsigned j = 0u; j < 3u; j++ ) {
            Client client ( SOCK_STREAM, port );
            client.sendRaw ( message ( cmds[i], static_cast < epicsUInt32 > ( bad[j].size () ),
                0u, 0u, 0u, 0u, bad[j] ) );
            testError ( client, ECA_INTERNAL, badWhat[j] );
            testOk ( client.waitForDisconnect (), "client is disconnected" );
        }
    }
}

void testWrite ( unsigned short port, TestPV & pv, const char * pWhat,
    unsigned type, epicsUInt32 count, const std::string & payload,
    bool accepted, double first = 0. )
{
    Client client ( SOCK_STREAM, port );
    epicsUInt32 sid = client.createChannel ( pv.getName () );
    pv.nWrites = 0u;
    pv.written.clear ();
    client.sendRaw ( message ( CA_PROTO_WRITE_NOTIFY,
        static_cast < epicsUInt32 > ( payload.size () ), type, count, sid, 1u, payload ) );
    Message msg;
    client.waitFor ( CA_PROTO_WRITE_NOTIFY, msg );
    if ( accepted ) {
        bool ok = pv.nWrites == 1u && pv.written.size () == count;
        for ( unsigned i = 0u; ok && i < count; i++ ) {
            ok = pv.written[i] == first + i;
        }
        testOk ( msg.cid == ECA_NORMAL && ok, "%s is accepted", pWhat );
    }
    else {
        testOk ( msg.cid == ECA_PUTFAIL && pv.nWrites == 0u, "%s is rejected", pWhat );
    }
    testOk ( client.alive (), "client stays connected" );
}

void testWrites ( unsigned short port, TestServer & server )
{
    testDiag ( "Payload size of write requests" );
    testWrite ( port, server.scalar, "scalar", DBR_DOUBLE, 1u,
        doubles ( 1u, 3. ), true, 3. );
    testWrite ( port, server.scalar, "scalar without payload", DBR_DOUBLE, 1u,
        std::string (), false );
    testWrite ( port, server.array, "array", DBR_DOUBLE, nArray,
        doubles ( nArray, 5. ), true, 5. );
    testWrite ( port, server.array, "array with one element missing", DBR_DOUBLE, nArray,
        doubles ( nArray - 1u, 5. ), false );
    testWrite ( port, server.huge, "array with a size that wraps around", DBR_DOUBLE, nHuge,
        doubles ( 1u, 5. ), false );

    // clients truncate scalar strings after the terminator
    testWrite ( port, server.scalar, "truncated scalar string", DBR_STRING, 1u,
        padded ( "7" ), true, 7. );
    testWrite ( port, server.scalar, "scalar string without payload", DBR_STRING, 1u,
        std::string (), false );
    std::string strings;
    for ( unsigned i = 0u; i < nArray; i++ ) {
        std::string s ( 1u, static_cast < char > ( '1' + i ) );
        s.resize ( MAX_STRING_SIZE, '\0' );
        strings += s;
    }
    testWrite ( port, server.array, "string array", DBR_STRING, nArray,
        strings, true, 1. );
    testWrite ( port, server.array, "truncated string array", DBR_STRING, nArray,
        strings.substr ( 0u, ( nArray - 1u ) * MAX_STRING_SIZE + 8u ), false );
}

void testEventAdd ( unsigned short port )
{
    testDiag ( "Payload size of event add requests" );
    // struct mon_info: 3 floats, 16 bit mask, 16 bit padding
    std::string monInfo ( 12u, '\0' );
    append ( monInfo, htons ( dbeValue ) );
    append ( monInfo, htons ( 0u ) );
    {
        Client client ( SOCK_STREAM, port );
        epicsUInt32 sid = client.createChannel ( "scalar" );
        client.sendRaw ( message ( CA_PROTO_EVENT_ADD, 16u, DBR_DOUBLE, 1u,
            sid, 1u, monInfo ) );
        Message msg;
        client.waitFor ( CA_PROTO_EVENT_ADD, msg );
        testOk ( msg.cid == ECA_NORMAL && msg.payload == doubles ( 1u, 42. ),
            "complete request is accepted" );
    }
    for ( epicsUInt32 size = 0u; size < 16u; size += 8u ) {
        Client client ( SOCK_STREAM, port );
        epicsUInt32 sid = client.createChannel ( "scalar" );
        client.sendRaw ( message ( CA_PROTO_EVENT_ADD, size, DBR_DOUBLE, 1u,
            sid, 1u, monInfo.substr ( 0u, size ) ) );
        testError ( client, ECA_INTERNAL, "incomplete monitor mask" );
        testOk ( client.waitForDisconnect (), "client is disconnected" );
    }
}

void testReadNotify ( unsigned short port )
{
    testDiag ( "Read notify requests that fail verification" );
    const epicsUInt32 count = 100000u; // more than the PV has
    Client client ( SOCK_STREAM, port );
    epicsUInt32 sid = client.createChannel ( "scalar" );
    const struct {
        const char * pWhat;
        unsigned type;
        epicsUInt32 count;
        epicsUInt32 sid;
        epicsUInt32 status;
    } requests[] = {
        { "bad channel", DBR_DOUBLE, count, invalidId, ECA_BADCHID },
        { "bad type", LAST_BUFFER_TYPE + 1, 1u, sid, ECA_BADTYPE },
        { "very bad type", 0xffff, 1u, sid, ECA_BADTYPE },
        { "bad count", DBR_DOUBLE, count, sid, ECA_BADCOUNT }
    };
    Message msg;
    for ( unsigned i = 0u; i < 4u; i++ ) {
        client.sendRaw ( message ( CA_PROTO_READ_NOTIFY, 0u, requests[i].type,
            requests[i].count, requests[i].sid, i ) );
        client.waitFor ( CA_PROTO_READ_NOTIFY, msg );
        testOk ( msg.cid == requests[i].status && msg.available == i,
            "%s: status %u (expected %u)", requests[i].pWhat,
            msg.cid, requests[i].status );
        testOk ( msg.payload.empty (), "response has no payload (%u bytes)",
            static_cast < unsigned > ( msg.payload.size () ) );
    }
    client.sendRaw ( message ( CA_PROTO_READ_NOTIFY, 0u, DBR_DOUBLE, 1u, sid, 9u ) );
    client.waitFor ( CA_PROTO_READ_NOTIFY, msg );
    testOk ( msg.cid == ECA_NORMAL && msg.payload == doubles ( 1u, 42. ),
        "valid request returns the value" );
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

MAIN ( casMessageSizeTest )
{
    testPlan ( 63 );

    osiSockAttach ();
    unsigned short port = findPort ();
    char portStr[16];
    sprintf ( portStr, "%u", port );
    epicsEnvSet ( "EPICS_CAS_SERVER_PORT", portStr );
    epicsEnvSet ( "EPICS_CAS_INTF_ADDR_LIST", "127.0.0.1" );
    epicsEnvSet ( "EPICS_CAS_AUTO_BEACON_ADDR_LIST", "NO" );
    epicsEnvSet ( "EPICS_CAS_BEACON_ADDR_LIST", "127.0.0.1" );

    {
        TestServer server;
        testReadNotify ( port );
        testEventAdd ( port );
        testWrites ( port, server );
        testNames ( port );
        testDatagramSizes ( port );
        testStreamSizes ( port );
    }

    osiSockRelease ();
    return testDone ();
}
