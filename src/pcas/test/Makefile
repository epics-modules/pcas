#*************************************************************************
# EPICS BASE is distributed subject to a Software License Agreement found
# in file LICENSE that is included with this distribution.
#*************************************************************************

TOP=../../..

include $(TOP)/configure/CONFIG

PROD_LIBS += cas ca gdd Com
PROD_SYS_LIBS_WIN32 += ws2_32 advapi32 user32

TESTPROD_HOST += casFlowControlTest
casFlowControlTest_SRCS += casFlowControlTest.cc
TESTS += casFlowControlTest

TESTPROD_HOST += casInvalidDatagramTest
casInvalidDatagramTest_SRCS += casInvalidDatagramTest.cc
TESTS += casInvalidDatagramTest

TESTSCRIPTS_HOST += $(TESTS:%=%.t)

include $(TOP)/configure/RULES
