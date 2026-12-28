/*************************************************************************\
* EPICS BASE is distributed subject to a Software License Agreement found
* in file LICENSE that is included with this distribution.
\*************************************************************************/

/*
 * Check that gdd allocates enough memory when data is put into arrays with
 * more than one dimension.
 */

#include <stdio.h>
#include <string.h>

#include <vector>

#include "epicsUnitTest.h"
#include "testMain.h"

#include "gdd.h"
#include "gddApps.h"

namespace {

// gives access to the protected member function, never instantiated
class Access : public gddAtomic {
public:
    static aitUint32 describedElements ( const gddAtomic & dd )
    {
        return ( dd.*( & Access::describedDataSizeElements ) ) ();
    }
};

gddAtomic * create ( aitEnum type, unsigned nDim, const aitUint32 * pSizes )
{
    gddAtomic * pDD = new gddAtomic ( gddAppType_value, type,
        static_cast < int > ( nDim ) );
    for ( unsigned i = 0u; i < nDim; i++ ) {
        pDD->setBound ( i, 0u, pSizes[i] );
    }
    return pDD;
}

bool equal ( aitFloat64 a, aitFloat64 b )
{
    return a == b;
}

bool equal ( const aitString & a, const aitString & b )
{
    return a.string () && b.string () && strcmp ( a.string (), b.string () ) == 0;
}

template < class T > bool sameData ( const gdd & dd, const std::vector < T > & expected )
{
    const T * pData = static_cast < const T * > ( dd.dataPointer () );
    if ( ! pData || dd.getDataSizeElements () != expected.size () ) {
        return false;
    }
    for ( size_t i = 0u; i < expected.size (); i++ ) {
        if ( ! equal ( pData[i], expected[i] ) ) {
            return false;
        }
    }
    return true;
}

template < class T > void testPut ( const char * pType, aitEnum type,
    unsigned nDim, const aitUint32 * pSizes, const std::vector < T > & values )
{
    gddAtomic * pDD = create ( type, nDim, pSizes );
    gddStatus status = pDD->put ( & values[0] );
    testOk ( status == 0 && sameData ( * pDD, values ), "put() stores all %s", pType );
    pDD->unreference ();
}

void testArray ( unsigned nDim, const aitUint32 * pSizes )
{
    aitUint32 nElem = 1u;
    for ( unsigned i = 0u; i < nDim; i++ ) {
        testDiag ( "dimension %u of %u: %u elements", i + 1u, nDim, pSizes[i] );
        nElem *= pSizes[i];
    }

    gddAtomic * pDD = create ( aitEnumFloat64, nDim, pSizes );
    aitUint32 described = Access::describedElements ( * pDD );
    pDD->unreference ();
    if ( ! testOk ( described == nElem, "array needs %u elements (expected %u)",
            described, nElem ) ) {
        testSkip ( 2, "would access memory out of bounds" );
        return;
    }

    std::vector < aitFloat64 > numbers;
    std::vector < aitString > strings;
    for ( aitUint32 i = 0u; i < nElem; i++ ) {
        char buf[32];
        sprintf ( buf, "string %u", static_cast < unsigned > ( i ) );
        numbers.push_back ( i );
        strings.push_back ( aitString ( buf, aitStrCopy ) );
    }
    testPut ( "numbers", aitEnumFloat64, nDim, pSizes, numbers );
    testPut ( "strings", aitEnumString, nDim, pSizes, strings );
}

} // namespace

MAIN ( gddMultiDimTest )
{
    testPlan ( 15 );

    const aitUint32 oneDim[] = { 5u };
    const aitUint32 single[] = { 1u, 1u };
    const aitUint32 twoDim[] = { 2u, 3u };
    const aitUint32 large[] = { 100u, 100u };
    const aitUint32 threeDim[] = { 2u, 3u, 4u };

    testArray ( 1u, oneDim );
    testArray ( 2u, single );
    testArray ( 2u, twoDim );
    testArray ( 2u, large );
    testArray ( 3u, threeDim );

    return testDone ();
}
