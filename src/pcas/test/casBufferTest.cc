/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that the message buffers of the server refuse sizes that would
 * wrap around when they are rounded up or when the header size is added.
 *
 * The tested classes are not exported from the cas library, so their
 * sources are compiled into this test.
 */

#include <string.h>

#include <new>

#include "epicsUnitTest.h"
#include "testMain.h"

#include "outBuf.h"

namespace {

class TestClient : public outBufClient {
public:
    unsigned getDebugLevel () const { return 0u; }
    void sendBlockSignal () {}
    flushCondition xSend ( char *, bufSizeT, bufSizeT & nBytesSent )
    {
        nBytesSent = 0u;
        return flushNone;
    }
    void hostName ( char * pBuf, unsigned bufSize ) const
    {
        if ( bufSize ) {
            pBuf[0] = '\0';
        }
    }
    bufSizeT osSendBufferSize () const { return MAX_TCP; }
};

void testAllocate ( clientBufMemoryManager & mgr, bufSizeT size, bufSizeT expected )
{
    casBufferParm parm = mgr.allocate ( size );
    testOk ( parm.bufSize == expected, "allocate(%u) returns %u bytes (expected %u)",
        size, parm.bufSize, expected );
    mgr.release ( parm.pBuf, parm.bufSize );
}

void testAllocateFails ( clientBufMemoryManager & mgr, bufSizeT size )
{
    bool refused = false;
    try {
        casBufferParm parm = mgr.allocate ( size );
        testDiag ( "got a buffer of %u bytes", parm.bufSize );
        // not released: the size does not tell how it was allocated
    }
    catch ( std::bad_alloc & ) {
        refused = true;
    }
    testOk ( refused, "allocate(%u) is refused", size );
}

void testCopyInHeader ( outBuf & out, ca_uint32_t payloadSize, caStatus expected )
{
    void * pPayload = 0;
    caStatus status = out.copyInHeader ( CA_PROTO_ECHO, payloadSize,
        0u, 0u, 0u, 0u, & pPayload );
    testOk ( status == expected, "copyInHeader() with payload size %u returns %#x"
        " (expected %#x)", payloadSize, status, expected );
}

} // namespace

MAIN ( casBufferTest )
{
    testPlan ( 11 );

    clientBufMemoryManager mgr;

    testDiag ( "Buffer allocation" );
    testAllocate ( mgr, 1u, MAX_MSG_SIZE );
    testAllocate ( mgr, MAX_MSG_SIZE, MAX_MSG_SIZE );
    testAllocate ( mgr, MAX_MSG_SIZE + 1u, MAX_MSG_SIZE + 0x1000 );
    testAllocateFails ( mgr, bufSizeT_MAX - 0xffe ); // smallest that wraps
    testAllocateFails ( mgr, bufSizeT_MAX );

    testDiag ( "Response header" );
    {
        TestClient client;
        outBuf out ( client, mgr );
        testCopyInHeader ( out, 0u, S_cas_success );
        testCopyInHeader ( out, 100000u, S_cas_success );
        // aligned payload size plus header size wraps
        testCopyInHeader ( out, bufSizeT_MAX - 30u, S_cas_hugeRequest );
        testCopyInHeader ( out, bufSizeT_MAX - 7u, S_cas_hugeRequest );
        // alignment wraps
        testCopyInHeader ( out, bufSizeT_MAX, S_cas_hugeRequest );
        testOk ( out.bytesPresent () == 0u, "nothing was queued" );
    }

    return testDone ();
}
