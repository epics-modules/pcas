/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that clients can read a PV with a maximum of one element while its
 * value is an empty array. The server used to read the first element of the
 * empty array, which is out of bounds and crashed for strings.
 */

#include <stdio.h>
#include <string.h>

#include <string>
#include <vector>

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
const epicsUInt16 minorVersion = 13u;

class DoubleDestructor : public gddDestructor {
    void run ( void * p ) { delete [] static_cast < aitFloat64 * > ( p ); }
};

class StringDestructor : public gddDestructor {
    void run ( void * p ) { delete [] static_cast < aitString * > ( p ); }
};

// an array with zero or one elements
smartGDDPointer makeValue ( aitEnum type, unsigned count )
{
    smartGDDPointer pValue (
        new gddAtomic ( gddAppType_value, type, 1, count ) );
    pValue->unreference (); // the smart pointer has its own reference
    if ( type == aitEnumString ) {
        aitString * pData = new aitString [count];
        if ( count ) {
            pData[0].copy ( "42" );
        }
        pValue->putRef ( pData, new StringDestructor );
    }
    else {
        aitFloat64 * pData = new aitFloat64 [count];
        if ( count ) {
            pData[0] = 42.;
        }
        pValue->putRef ( pData, new DoubleDestructor );
    }
    return pValue;
}

class TestPV : public casPV {
public:
    explicit TestPV ( aitEnum typeIn ) : type ( typeIn ), count ( 0u ) {}
    const char * getName () const { return "test"; }
    aitEnum bestExternalType () const { return this->type; }
    unsigned maxDimension () const { return 0u; }
    void destroy () {} // owned by the test
    caStatus read ( const casCtx &, gdd & prototype ) // Flawfinder: ignore
    {
        smartGDDPointer pValue = makeValue ( this->type, this->count );
        return gddApplicationTypeTable::app_table.smartCopy (
            & prototype, & ( * pValue ) ) ? S_cas_noConvert : S_casApp_success;
    }

    const aitEnum type;
    unsigned count;
};

class TestServer : public caServer {
public:
    TestServer () : number ( aitEnumFloat64 ), string ( aitEnumString ) {}
    pvExistReturn pvExistTest ( const casCtx &, const caNetAddr &, const char * )
    {
        return pverDoesNotExistHere; // no name resolution needed
    }
    pvAttachReturn pvAttach ( const casCtx &, const char * pName )
    {
        return strcmp ( pName, "string" ) ? this->number : this->string;
    }

    TestPV number;
    TestPV string;
};

class Client {
public:
    explicit Client ( unsigned short port )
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
        this->send ( CA_PROTO_VERSION, 0u, minorVersion );
    }
    ~Client () { epicsSocketDestroy ( this->sock ); }

    epicsUInt32 createChannel ( const std::string & name )
    {
        std::vector < char > data ( name.begin (), name.end () );
        data.resize ( CA_MESSAGE_ALIGN ( name.size () + 1u ), '\0' );
        this->send ( CA_PROTO_CREATE_CHAN, 0u, 0u, 1u, minorVersion,
            & data[0], static_cast < unsigned > ( data.size () ) );
        if ( ! this->waitFor ( CA_PROTO_CREATE_CHAN ) ) {
            testAbort ( "channel was not created" );
        }
        return ntohl ( this->hdr.m_available );
    }

    // true if there was a successful response, see hdr and payload
    bool get ( epicsUInt32 sid, unsigned type, unsigned count )
    {
        this->send ( CA_PROTO_READ_NOTIFY, type, count, sid, 1u );
        return this->waitFor ( CA_PROTO_READ_NOTIFY ) &&
            ntohl ( this->hdr.m_cid ) == ecaNormal;
    }

    caHdr hdr;
    std::vector < char > payload;
private:
    SOCKET sock;
    std::vector < char > in;

    static const epicsUInt32 ecaNormal = 1u;

    void send ( unsigned cmd, unsigned type = 0u, unsigned count = 0u,
        epicsUInt32 cid = 0u, epicsUInt32 available = 0u,
        const void * pPayload = 0, unsigned size = 0u )
    {
        caHdr msg;
        msg.m_cmmd = htons ( static_cast < epicsUInt16 > ( cmd ) );
        msg.m_postsize = htons ( static_cast < epicsUInt16 > ( size ) );
        msg.m_dataType = htons ( static_cast < epicsUInt16 > ( type ) );
        msg.m_count = htons ( static_cast < epicsUInt16 > ( count ) );
        msg.m_cid = htonl ( cid );
        msg.m_available = htonl ( available );
        const char * p = reinterpret_cast < const char * > ( & msg );
        std::vector < char > out ( p, p + sizeof ( msg ) );
        if ( size ) {
            p = static_cast < const char * > ( pPayload );
            out.insert ( out.end (), p, p + size );
        }
        int len = static_cast < int > ( out.size () );
        if ( ::send ( this->sock, & out[0], len, 0 ) != len ) {
            testAbort ( "client can't send" );
        }
    }

    // run the server until this response arrives, skip others
    bool waitFor ( unsigned cmd )
    {
        const epicsTime start = epicsTime::getCurrent ();
        while ( epicsTime::getCurrent () - start < timeout ) {
            while ( this->nextMessage () ) {
                if ( ntohs ( this->hdr.m_cmmd ) == cmd ) {
                    return true;
                }
            }
            fileDescriptorManager.process ( 0.002 );
            char buf[1024];
            int n;
            while ( ( n = recv ( this->sock, buf, sizeof ( buf ), 0 ) ) > 0 ) {
                this->in.insert ( this->in.end (), buf, buf + n );
            }
        }
        return false;
    }

    bool nextMessage ()
    {
        if ( this->in.size () < sizeof ( this->hdr ) ) {
            return false;
        }
        memcpy ( & this->hdr, & this->in[0], sizeof ( this->hdr ) );
        size_t size = sizeof ( this->hdr ) + ntohs ( this->hdr.m_postsize );
        if ( this->in.size () < size ) {
            return false;
        }
        this->payload.assign ( this->in.begin () + sizeof ( this->hdr ),
            this->in.begin () + size );
        this->in.erase ( this->in.begin (), this->in.begin () + size );
        return true;
    }

    Client ( const Client & );
    Client & operator = ( const Client & );
};

// the value in the response is all zeros
bool valueIsZero ( const Client & client, unsigned type )
{
    for ( size_t i = dbr_value_offset[type]; i < client.payload.size (); i++ ) {
        if ( client.payload[i] ) {
            return false;
        }
    }
    return true;
}

void testRead ( Client & client, TestPV & pv, epicsUInt32 sid,
    const unsigned * pTypes, unsigned nTypes )
{
    for ( unsigned i = 0u; i < nTypes; i++ ) {
        const unsigned type = pTypes[i];
        const char * pName = dbr_text[type];

        pv.count = 0u;
        testOk ( client.get ( sid, type, 0u ) &&
            ntohs ( client.hdr.m_count ) == 0u,
            "%s: empty array has no elements", pName );
        testOk ( client.get ( sid, type, 1u ) &&
            ntohs ( client.hdr.m_count ) == 1u && valueIsZero ( client, type ),
            "%s: requested element of empty array is zero", pName );

        pv.count = 1u;
        testOk ( client.get ( sid, type, 0u ) &&
            ntohs ( client.hdr.m_count ) == 1u && ! valueIsZero ( client, type ),
            "%s: array with one element", pName );
    }
}

void testPut ( aitEnum type, const char * pName )
{
    smartGDDPointer pEmpty = makeValue ( type, 0u );
    smartGDDPointer pDest ( new gddScalar ( gddAppType_value, type ) );
    pDest->unreference ();
    testOk ( pDest->put ( & ( * pEmpty ) ) == 0 &&
        pDest->getDataSizeElements () == 0u,
        "%s: scalar becomes an empty array", pName );
    smartGDDPointer pOne = makeValue ( type, 1u );
    aitFloat64 value = 0.;
    smartGDDPointer pScalar ( new gddScalar ( gddAppType_value, type ) );
    pScalar->unreference ();
    testOk ( pScalar->put ( & ( * pOne ) ) == 0 && pScalar->isScalar (),
        "%s: scalar takes the value of one element", pName );
    pScalar->getConvert ( value );
    testOk ( value == 42., "%s: value is %g", pName, value );
}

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

MAIN ( casEmptyArrayTest )
{
    testPlan ( 33 );

    osiSockAttach ();
    char portStr[16];
    unsigned short port = findPort ();
    sprintf ( portStr, "%u", port );
    epicsEnvSet ( "EPICS_CAS_SERVER_PORT", portStr );
    epicsEnvSet ( "EPICS_CAS_INTF_ADDR_LIST", "127.0.0.1" );
    epicsEnvSet ( "EPICS_CAS_AUTO_BEACON_ADDR_LIST", "NO" );
    epicsEnvSet ( "EPICS_CAS_BEACON_ADDR_LIST", "127.0.0.1" );

    {
        TestServer server; // also sets up the gdd types

        testDiag ( "Copy to a scalar" );
        testPut ( aitEnumFloat64, "number" );
        testPut ( aitEnumString, "string" );

        Client client ( port );

        testDiag ( "Read a number" );
        const unsigned numberTypes[] = { DBR_DOUBLE, DBR_TIME_DOUBLE,
            DBR_CTRL_DOUBLE, DBR_STRING, DBR_TIME_STRING, DBR_CTRL_LONG };
        testRead ( client, server.number, client.createChannel ( "number" ),
            numberTypes, sizeof ( numberTypes ) / sizeof ( numberTypes[0] ) );

        testDiag ( "Read a string" );
        const unsigned stringTypes[] = { DBR_STRING, DBR_TIME_STRING,
            DBR_CTRL_STRING };
        testRead ( client, server.string, client.createChannel ( "string" ),
            stringTypes, sizeof ( stringTypes ) / sizeof ( stringTypes[0] ) );
    }

    osiSockRelease ();
    return testDone ();
}
