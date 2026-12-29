#*************************************************************************
# EPICS BASE is distributed subject to a Software License Agreement found
# in file LICENSE that is included with this distribution.
#*************************************************************************

TOP=../../..

include $(TOP)/configure/CONFIG

PROD_LIBS += cas ca gdd Com
PROD_SYS_LIBS_WIN32 += ws2_32 advapi32 user32

TESTPROD_HOST += casEmptyArrayTest
casEmptyArrayTest_SRCS += casEmptyArrayTest.cc
TESTS += casEmptyArrayTest

TESTPROD_HOST += casFlowControlTest
casFlowControlTest_SRCS += casFlowControlTest.cc
TESTS += casFlowControlTest

TESTPROD_HOST += gddMultiDimTest
gddMultiDimTest_SRCS += gddMultiDimTest.cc
TESTS += gddMultiDimTest

TESTPROD_HOST += casInvalidDatagramTest
casInvalidDatagramTest_SRCS += casInvalidDatagramTest.cc
TESTS += casInvalidDatagramTest

TESTPROD_HOST += casMessageSizeTest
casMessageSizeTest_SRCS += casMessageSizeTest.cc
TESTS += casMessageSizeTest

# This test compiles library internals that a Windows DLL does not export,
# in files that are written to be part of that DLL
ifneq ($(OS_CLASS),WIN32)
SRC_DIRS += $(TOP)/src/pcas/generic
TESTPROD_HOST += casBufferTest
casBufferTest_SRCS += casBufferTest.cc
casBufferTest_SRCS += outBuf.cc
casBufferTest_SRCS += clientBufMemoryManager.cpp
TESTS += casBufferTest
endif

TESTSCRIPTS_HOST += $(TESTS:%=%.t)

include $(TOP)/configure/RULES
