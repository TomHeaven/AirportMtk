// awdl_abi_prelude.h — standalone compile-check prelude for staged reference AWDL/Apple headers.
// Not used by the main kext build (main build has its own PrivateSPI.pch).
#pragma once
#include <IOKit/IOReturn.h>
#include <Airport/apple_private_spi.h>
#ifndef __MAC_15_2
#define __MAC_15_2 150200
#endif
#ifndef __MAC_26_0
#define __MAC_26_0 260000
#endif
#ifndef AWDL_STANDALONE_NO_EPARAMS_SHIM
struct ifnet_init_eparams;
#endif
