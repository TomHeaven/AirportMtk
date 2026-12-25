//
//  SimpleMtkBtFw.cpp
//  SimpleMtkBtFw
//
//  Created by laobamac on 2026/5/30.
//  Copyright © 2026 laobamac. All rights reserved.
//

#include "BtMtk.h"

#include "SimpleMtkBtFw.hpp"
#include <libkern/libkern.h>
#include <libkern/OSKextLib.h>
#include <libkern/version.h>
#include <libkern/OSTypes.h>
#include <IOKit/usb/StandardUSB.h>
#include "Hci.h"
#include "linux.h"
#include "Log.h"

#define super IOService
OSDefineMetaClassAndStructors(SimpleMtkBtFw, IOService)

enum { kMyOffPowerState = 0, kMyOnPowerState = 1 };

#define kIOPMPowerOff 0

static IOPMPowerState myTwoStates[2] =
{
    {1, kIOPMPowerOff, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0},
    {1, kIOPMPowerOn, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0}
};

bool SimpleMtkBtFw::init(OSDictionary *dictionary)
{
    XYLog("Driver init()\n");
    return super::init(dictionary);
}

void SimpleMtkBtFw::free()
{
    XYLog("Driver free()\n");
    super::free();
}

bool SimpleMtkBtFw::start(IOService *provider)
{
    XYLog("Driver Start()\n");
    char fwName[64] {};
    m_pDevice = OSDynamicCast(IOUSBHostDevice, provider);
    if (m_pDevice == NULL) {
        XYLog("Driver Start fail, not usb device\n");
        return false;
    }
    PMinit();
    registerPowerDriver(this, myTwoStates, 2);
    provider->joinPMtree(this);
    makeUsable();

    if (!super::start(provider)) {
        return false;
    }

    if (!m_pDevice->open(this)) {
        XYLog("start fail, can not open device\n");
        publishReg(false, nullptr);
        cleanUp();
        stop(this);
        return false;
    }

    m_pBTMtk = new BtMtk();
    if (!m_pBTMtk || !m_pBTMtk->initWithDevice(this, m_pDevice)) {
        XYLog("start fail, can not init device\n");
        publishReg(false, nullptr);
        cleanUp();
        stop(this);
        return false;
    }

    XYLog("BT init succeed\n");
    if (!m_pBTMtk->setup()) {
        publishReg(false, nullptr);
        cleanUp();
        stop(this);
        return false;
    }
    m_pBTMtk->getFirmwareName(fwName, sizeof(fwName));
    {
        /*
         * Give the controller a stable, locally-administered BD address and
         * read the controller's own address before/after for diagnostics.
         * Addresses taken from the proven MT7922 Bluetooth recipe
         * (Hi-Jiajun/MT7922-Bluetooth-macOS): dongle BD address ...:2a,
         * macOS internal controller info NVRAM ...:14 (must differ).
         */
        static const u8 kDefaultBdAddr[6] = { 0x02, 0x1a, 0x7d, 0xda, 0x71, 0x2a };
        u8 addrBefore[6] = {};
        u8 addrAfter[6] = {};
        bool beforeOk = m_pBTMtk->readBdAddr(addrBefore);
        bool addrOk = m_pBTMtk->setBdAddr(kDefaultBdAddr);
        bool afterOk = m_pBTMtk->readBdAddr(addrAfter);

        char rb[24] {};
        char ra[24] {};
        snprintf(rb, sizeof(rb), "%02x:%02x:%02x:%02x:%02x:%02x",
                 addrBefore[5], addrBefore[4], addrBefore[3],
                 addrBefore[2], addrBefore[1], addrBefore[0]);
        snprintf(ra, sizeof(ra), "%02x:%02x:%02x:%02x:%02x:%02x",
                 addrAfter[5], addrAfter[4], addrAfter[3],
                 addrAfter[2], addrAfter[1], addrAfter[0]);

        OSString *s = OSString::withCString("02:1a:7d:da:71:2a");
        if (s) {
            setProperty("MtkBtBdAddr", s);
            if (m_pDevice) m_pDevice->setProperty("MtkBtBdAddr", s);
            s->release();
        }
        s = OSString::withCString(rb);
        if (s) { setProperty("MtkBtBdAddrBefore", s); s->release(); }
        s = OSString::withCString(ra);
        if (s) { setProperty("MtkBtBdAddrAfter", s); s->release(); }
        setProperty("MtkBtBdAddrSet", addrOk ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("MtkBtBdAddrBeforeOk", beforeOk ? kOSBooleanTrue : kOSBooleanFalse);
        setProperty("MtkBtBdAddrAfterOk", afterOk ? kOSBooleanTrue : kOSBooleanFalse);
        OSNumber *n = OSNumber::withNumber(m_pBTMtk->bdAddrStatus(), 8);
        if (n) { setProperty("MtkBtBdAddrStatus", n); n->release(); }
        n = OSNumber::withNumber((unsigned long long)m_pBTMtk->devId(), 32);
        if (n) { setProperty("MtkBtChipId", n); if (m_pDevice) m_pDevice->setProperty("MtkBtChipId", n); n->release(); }
    }
    publishReg(true, fwName);
    cleanUp();
    return true;
}

void SimpleMtkBtFw::publishReg(bool isSucceed, const char *fwName)
{
    m_pDevice->setProperty("FirmwareLoaded", isSucceed);
    setProperty("MtkBtLastError", isSucceed ? "none" : "load-failed");
    if (isSucceed && fwName) {
        OSString *fwNameString = OSString::withCString(fwName);
        if (fwNameString) {
            setProperty("fw_name", fwNameString);
            fwNameString->release();
        }
    }
    if (isSucceed) {
        /*
         * Present the device as a generic external CSR HCI dongle to
         * bluetoothd's bm3_usb walk (the same approach as
         * Hi-Jiajun/MT7922-Bluetooth-macOS "csr-external" shape). Only
         * IORegistry properties are overridden, not the USB descriptors or
         * this kext's matching. This makes macOS select the third-party
         * external-dongle path (THIRD_PARTY_DONGLE) instead of the internal
         * controller default (BCM_4350C2).
         */
        OSNumber *n = OSNumber::withNumber((unsigned long long)0x0A12, 32);
        if (n) { m_pDevice->setProperty("idVendor", n); n->release(); }
        n = OSNumber::withNumber((unsigned long long)0x0001, 32);
        if (n) { m_pDevice->setProperty("idProduct", n); n->release(); }
        OSString *name = OSString::withCString("CSR Bluetooth Dongle");
        if (name) {
            m_pDevice->setProperty("USB Product Name", name);
            name->release();
        }
        setProperty("MtkBtShape", "csr-external");
        return;
    }
    if (version_major >= 21) {
        m_pDevice->setName("Bluetooth USB Host Controller");
    }
}

void SimpleMtkBtFw::cleanUp()
{
    XYLog("Clean up...\n");
    OSSafeReleaseNULL(m_pBTMtk);
    if (m_pDevice) {
        if (m_pDevice->isOpen(this)) {
            m_pDevice->close(this);
        }
        m_pDevice = NULL;
    }
}

IOReturn SimpleMtkBtFw::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice)
{
    return IOPMAckImplied;
}

void SimpleMtkBtFw::stop(IOService *provider)
{
    XYLog("Driver Stop()\n");
    PMstop();
    super::stop(provider);
}

IOService *SimpleMtkBtFw::probe(IOService *provider, SInt32 *score)
{
    XYLog("Driver Probe()\n");
    if (!super::probe(provider, score)) {
        XYLog("super probe failed\n");
        return NULL;
    }
    m_pDevice = OSDynamicCast(IOUSBHostDevice, provider);
    if (!m_pDevice) {
        XYLog("is not usb device\n");
        return NULL;
    }
    UInt16 vendorID = USBToHost16(m_pDevice->getDeviceDescriptor()->idVendor);
    UInt16 productID = USBToHost16(m_pDevice->getDeviceDescriptor()->idProduct);
    XYLog("name=%s, class=%s, vendorID=0x%04X, productID=0x%04X\n",
          m_pDevice->getName(), provider->metaClass->getClassName(), vendorID, productID);
    m_pDevice = NULL;
    return this;
}
