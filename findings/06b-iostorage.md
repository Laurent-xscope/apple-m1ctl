# `com.apple.iokit.IOStorageFamily` Reverse Engineering Report

- **Binary**: `/Users/blessed/RE/m1-power-re/_tmp/kexts/com.apple.iokit.IOStorageFamily`
- **MD5 / SHA-256**: `e0254876530cf9ee66ef2e5ee88206f9` / `299f7823e8799ac600db5f9c1d1f60178939fd13b86d1ce8e339c5641457be96`
- **Image Base**: `0xfffffe00079723d0` (kernelcache-split kext; `__text` at `0xfffffe000b1b17c0`, `__cstring` at `0xfffffe0007972b30`, `__auth_got` at `0xfffffe0008586...`)
- **Analysis Tool**: Headless IDA Pro 9.5 + Hex-Rays Decompiler (`ida-pro-mcp`)

---

## 1. Boot-Args & DeviceTree Lookups

### 1.1 `PE_parse_boot_argn` / `PE_parse_boot_arg_str` / `PE_i_can_has_debugger`

Only **one** boot-arg is parsed in `com.apple.iokit.IOStorageFamily`:

| Boot-Arg | Function & Address | Call Site | `RELEASE` / Debugger Gate | Effect |
|---|---|---|---|---|
| `disable_external_storage` | `IOBlockStorageDriver::validateNewMedia` (`__ZN20IOBlockStorageDriver16validateNewMediaEv`) @ `0xfffffe000b1bc768` | `0xfffffe000b1bc794` (`BL 0xFFFFFE0008FEEA4C`, `_PE_parse_boot_argn` GOT `0xfffffe00085862d8`) | **Unconditional (`RELEASE`-active)** — no `PE_i_can_has_debugger` import or check exists in the kext | If `disable_external_storage != 0`, rejects media (`return 0`) whose provider `"Protocol Characteristics"` dictionary does not have `"Physical Interconnect" == "Virtual Interface"` and whose `"Physical Interconnect Location"` is `"External"` or `"Internal/External"`. |

- **`PE_parse_boot_arg_str`**: **None** (not imported or called).
- **`PE_i_can_has_debugger`**: **None** (not imported or called).

Verified disassembly (`0xfffffe000b1bc784`–`0xfffffe000b1bc794`) and Hex-Rays C snippet for `IOBlockStorageDriver::validateNewMedia` (`0xfffffe000b1bc768`):

```c
__int64 __fastcall IOBlockStorageDriver::validateNewMedia(IOBlockStorageDriver *this) /*0xfffffe000b1bc768*/
{
  int v13 = 0;
  // 0xfffffe000b1bc794: BL 0xFFFFFE0008FEEA4C (_PE_parse_boot_argn)
  if ( !PE_parse_boot_argn("disable_external_storage", &v13, 4) || v13 == 0 )
    return 1;
  proto = provider->getProperty("Protocol Characteristics"); // OSDictionary
  if ( !proto )
    return 1;
  interconnect = proto->getObject("Physical Interconnect"); // OSString
  if ( interconnect && interconnect->isEqualTo("Virtual Interface") )
    return 1;
  location = proto->getObject("Physical Interconnect Location"); // OSString
  if ( location && (location->isEqualTo("Internal/External") || location->isEqualTo("External")) )
    return 0;
  return 1;
}
```

### 1.2 DeviceTree (`gIODTPlane`) Lookups

All `_gIODTPlane` (`0xfffffe000c59c860`) references in `IOStorageFamily` are for registry path querying or `IOMedia` node attachment/detachment rather than tuning parameters:

1. **`_dkioctl` (`0xfffffe000b1ca178`, `DKIOCGETPATH` = `0x4080641c` / `1082156060`)**:
   - Calls `media->getPath(buf, &len, gIODTPlane)` (`vtable + 1016`) and strips the plane prefix before `':'` (`0xfffffe000b1cb8b0`).
2. **`IOBlockStorageDriver::acceptNewMedia` (`0xfffffe000b1b97e4`) & `decommissionMedia` (`0xfffffe000b1ba70c`)**:
   - Walks providers in `gIOServicePlane` collecting `"IOUnit"`, `"IOUnitLUN"`, and `"IOUnitName"` properties, then attaches/detaches the `IOMedia` node in `gIODTPlane` with location `"%x,%x:0"` or `"%x:0"`.
3. **`IOPartitionScheme::attachMediaObjectToDeviceTree` (`0xfffffe000b1ce16c`) / `detachMediaObjectFromDeviceTree` (`0xfffffe000b1ce48c`) & `IOAppleLabelScheme::attachMediaObjectToDeviceTree` (`0xfffffe000b1b5010`) / `detachMediaObjectFromDeviceTree` (`0xfffffe000b1b5248`)**:
   - Attaches and detaches partition `IOMedia` children to/from `gIODTPlane`.

---

## 2. `sysctl` Interfaces (`sysctl_register_oid` / `sysctlbyname`)

**None.** Verified across all 300 entries in the kext's import table (`imports_query`) and full `__text` disassembly search: neither `sysctl_register_oid`, `sysctlbyname`, nor any `sysctl_*` symbol is imported or invoked by `com.apple.iokit.IOStorageFamily`.

---

## 3. `setProperties`, `IOUserClient`, and `dkioctl` Interfaces

### 3.1 `IOBlockStorageDevice::setProperties` and `getProperty`

`IOBlockStorageDevice` is the **only** class in `IOStorageFamily` that implements `setProperties`:

- **`IOBlockStorageDevice::setProperties(OSObject *properties)`** (`__ZN20IOBlockStorageDevice13setPropertiesEP8OSObject` @ `0xfffffe000b1b72fc`):
  - Calls `IOService::setProperties(properties)`. If that returns `kIOReturnUnsupported` (`0xe00002c7` / `-536870201`), checks `IOUserClient::clientHasPrivilege(current_task(), "root")` (`0xfffffe000b1b7358: BL 0xFFFFFE0008F71B58`).
  - Casts `properties` to `OSDictionary`, looks up key `"WriteCacheState"` (`0xfffffe00079736b7`), requires an `OSBoolean` value, and invokes `this->setWriteCacheState(val == *kOSBooleanTrue)`.
- **`IOBlockStorageDevice::getProperty(const OSSymbol *key)`** (`__ZNK20IOBlockStorageDevice11getPropertyEPK8OSSymbol` @ `0xfffffe000b1b71ec`):
  - Intercepts `"WriteCacheState"` and calls `this->getWriteCacheState(&enabled)`, returning `*kOSBooleanTrue` or `*kOSBooleanFalse` (or `nullptr` if unsupported).

```c
__int64 __fastcall IOBlockStorageDevice::setProperties(IOBlockStorageDevice *this, OSObject *properties) /*0xfffffe000b1b72fc*/
{
  IOReturn ret = IOService::setProperties(this, properties);
  if ( ret != kIOReturnUnsupported ) // -536870201 (0xe00002c7)
    return ret;
  task_t task = current_task(); // 0xFFFFFE00087CC6D4
  ret = IOUserClient::clientHasPrivilege(task, "root"); // 0xfffffe000b1b7358: BL 0xFFFFFE0008F71B58
  if ( ret != 0 )
    return ret;
  OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
  if ( !dict )
    return kIOReturnBadArgument; // 0xe00002c2
  OSObject *val = dict->getObject("WriteCacheState");
  if ( !val )
    return kIOReturnUnsupported; // 0xe00002c7
  if ( !OSDynamicCast(OSBoolean, val) )
    return kIOReturnBadArgument;
  return this->setWriteCacheState(val == *kOSBooleanTrue);
}
```

### 3.2 `IOUserClient` / DriverKit Interfaces

- **`IOUserClient` subclasses / `newUserClient`**: **None.** No class in `IOStorageFamily` subclasses `IOUserClient` or overrides `IOService::newUserClient`. The imported `IOService::newUserClient` symbols (`0xfffffe000c59c0c8`, `0xfffffe000c59c0d0`) appear only in inherited `IOService` vtable entries, and `IOUserClient::clientHasPrivilege` (`0xfffffe000c59bb40`) is called exclusively by `IOBlockStorageDevice::setProperties` (`0xfffffe000b1b7358`).
- **`IOUserBlockStorageDevice`** (`0xfffffe000b1b1cc8`–`0xfffffe000b1b38c0`): A DriverKit kernel proxy class (`IOServiceDEXTEntitlements` = `"com.apple.developer.driverkit.family.block-storage-device"` in `IOUserBlockStorageDevice::init` @ `0xfffffe000b1b1cc8`) using `IORPC` dispatch (`_Dispatch` @ `0xfffffe000b1d0e54`) for dext block storage providers—not an `IOUserClient` tuning interface.

### 3.3 `IOMediaBSDClient` `dkioctl` / `dkioctl_bdev` Control Surface

`IOMediaBSDClient` exposes block/char device ioctls in `_dkioctl` (`0xfffffe000b1ca178`) and `_dkioctl_bdev` (`0xfffffe000b1cc214`) that query storage capabilities, limits, and throttling parameters from `IOMedia` and its `gIOServicePlane` ancestors:

| ioctl Code (Hex / Dec) | Macro / Purpose | Property / Method Queried in `_dkioctl` (`0xfffffe000b1ca178`) |
|---|---|---|
| `0x20006415` (`536896533`) | `DKIOCEJECT` | `IOBlockStorageDriver::ejectMedia` via provider |
| `0x20006416` (`536896534`) | `DKIOCSYNCHRONIZECACHE` (legacy) | `IOMedia::synchronize(client, 0, 0, 0)` |
| `0x80186416` (`2149082134`) | `DKIOCSYNCHRONIZE` | `IOMedia::synchronize(client, offset, length, options)` |
| `0x4004644c` (`1074029644`) | `DKIOCGETFEATURES` | `"IOStorageFeatures"` (`"Force Unit Access"`=1, `"Barrier"`=2, `"Priority"`=4, `"Unmap"`=0x10) |
| `0x4004644e` (`1074029646`) | `DKIOCGETCOMMANDPOOLSIZE` | `"IOCommandPoolSize"` (`0xfffffe000b1cb220`) |
| `0x40046455` (`1074029653`) | `DKIOCISLOWPOWERMODE` | `"Controller Characteristics"` -> `"Low Power Mode"` (`0xfffffe000b1cac78`) |
| `0x40046456` (`1074029654`) | `DKIOCGETENCRYPTIONTYPE` | `"Controller Characteristics"` -> `"Encryption Type"` (`AES-CBC`=1, `AES-XEX`=2, `AES-XTS`=3) |
| `0x40046457` (`1074029655`) | `DKIOCISSOLIDSTATE` | `"Device Characteristics"` -> `"Medium Type" == "Solid State"` |
| `0x40046458` (`1074029656`) | `DKIOCGETMINSATURATIONBYTECOUNT` | `"IOMinimumSaturationByteCount"` (`0xfffffe000b1cb684`) |
| `0x40086440`–`0x40086447` (`1074291776`–`1074291783`) | `DKIOCGETMAX{BLOCK,BYTE,SEGMENT,SEGMENTBYTE}COUNT{READ,WRITE}` | `"IOMaximum{Block,Byte,Segment,SegmentByte}Count{Read,Write}"` (`0xfffffe000b1ca290`, `0b1cae44`–`0b1cafb0`) |
| `0x40086449` (`1074291785`) | `DKIOCGETBASE` | `IOMedia::getBase()` |
| `0x4008644a`–`0x4008644b` (`1074291786`–`1074291787`) | Segment Alignment / Addressable Bits | `"IOMinimumSegmentAlignmentByteCount"` (`0xfffffe000b1cad78`), `"IOMaximumSegmentAddressableBitCount"` (`0xfffffe000b1cadf8`) |
| `0x40086450` (`1074291792`) | `DKIOCGETTHROTTLEMASK` | `_IOMediaBSDClientGetThrottleMask(media)` (`0xfffffe000b1c944c`) |
| `0x4008645e` (`1074291806`) | `DKIOCGETMAXSWAPWRITE` | `"IOMaximumSwapWrite"` (`0xfffffe000b1cad28`) |

---

## 4. Throttling, Queue Scheduling, Write-Cache / Flush, and Saturation Controls

### 4.1 Block I/O Throttling, Priority, Rate Accounting & Idle Sleep Assertion

1. **Buffer Attribute Extraction (`DKR_GET_ATTRIBUTES` @ `0xfffffe000b1ccedc`)**:
   - On BSD `buf_t` requests (`a2 == 0` in `dkreadwrite` @ `0xfffffe000b1c99c8`), `DKR_GET_ATTRIBUTES` populates `IOStorageAttributes` (`a3`, 32 bytes):
     - `attributes.options` (`+0x00`, `uint16_t`): `(buf_flags(bp) >> 10) & 0x31` (masks `B_FUA` / barrier / option bits; `IOBlockStorageDriver::prepareRequest` @ `0xfffffe000b1bf01c` rejects any bits outside `0x31` via `(attributes->options & 0xFFCE) != 0`).
     - `attributes.priority` (`+0x02`, `uint8_t`): `0x3F | (bufattr_throttled(buf_attr(bp)) << 6)` (`0xfffffe000b1ccf2c`–`0xfffffe000b1ccf38`). When `bufattr_throttled()` sets bit 1 (`>= 2`), bit 7 (`0x80`) of `priority` is set.
     - `attributes.bufattr` (`+0x18`, `uint64_t`): `buf_attr(bp)`.
2. **XNU I/O Rate Accounting (`IOBlockStorageDriver::executeRequest` @ `0xfffffe000b1baae8`)**:
   - Calls `io_rate_update` (`0xfffffe000b1bac38: BL 0xFFFFFE0008780488`) with `(attributes ? 2 * (attributes->priority & 0x80) : 0) | _solidState` (bit 8 = throttled/low-priority, bit 0 = `_solidState`), `isRead`, `isWrite`, `readBytes`, `writeBytes`:
   ```c
   // IOBlockStorageDriver::executeRequest (0xfffffe000b1baae8)
   v13 = (attributes != nullptr) ? 2LL * (attributes->priority & 0x80) : 0;
   io_rate_update(v13 | this->_solidState, isRead, isWrite, readLen, writeLen); // 0xfffffe000b1bac38
   ```
3. **Throttle Mask Calculation (`_IOMediaBSDClientGetThrottleMask` @ `0xfffffe000b1c944c`)**:
   - Walks parent providers of `IOMedia` in `gIOServicePlane`. For each `IOBlockStorageDriver` ancestor, ORs `1ULL << bsdUnit` across all child `IOMedia` `"BSD Unit"` values. If the ancestor also has a `"throttle-unit"` (`OSNumber`), creates a matching dictionary for `IOMedia` with `"BSD Unit" == throttle-unit` and recurses (`0xfffffe000b1c944c`). Exposed to XNU/userland via `DKIOCGETTHROTTLEMASK` (`0x40086450` in `_dkioctl` @ `0xfffffe000b1cad34`).
4. **Priority Extent Forwarding**:
   - `IOStorage::setPriority` (`0xfffffe000b1d07ac`), `IOMedia::setPriority` (`0xfffffe000b1c6154`), `IOBlockStorageDriver::setPriority` (`0xfffffe000b1bc698`) convert byte extents to block extents and forward to `IOBlockStorageDevice::doSetPriority` (`0xfffffe000b1b755c`, base stub returns `kIOReturnUnsupported` `0xe00002c7`).
5. **Idle Sleep Delay PM Assertion (`dkreadwrite` @ `0xfffffe000b1c99c8`, `DKR_DELAY_IDLE_SLEEP` @ `0xfffffe000b1ccf50`, `dkreadwriteassertion` @ `0xfffffe000b1cc81c`)**:
   - If `bufattr_delayidlesleep(buf_attr(bp))` is non-zero, `dkreadwrite` creates/refreshes a 60-second (`60 * 1000000000` ns) `IOPMrootDomain::createPMAssertion(128, 255, media, "com.apple.iokit.IOStorageFamily")` (`0xfffffe000b1c9e78`) and schedules a `thread_call` (`dkreadwriteassertion`) to either extend or release it (`IOPMrootDomain::releasePMAssertion`).

### 4.2 Queue Scheduling, Command Pool, PerfControl & Request Splitting

`IOStorageFamily` does **not** implement an I/O elevator/reordering queue; requests flow directly down to the `IOBlockStorageDevice` provider, subject to context pooling, alignment/size splitting, and `IOPerfControlClient` tracking:

1. **`IOBlockStorageDriver` Context Pool (`IOCommandPoolSize`)**:
   - `IOBlockStorageDriver::init` (`0xfffffe000b1b7b20`) initializes `_expansionData->contextsMaxCount = 0x20` (32 cached `Context` objects).
   - `IOBlockStorageDriver::handleStart` (`0xfffffe000b1baf50`) overrides `contextsMaxCount` if `"IOCommandPoolSize"` (`OSNumber`) is present in `gIOServicePlane`.
   - `allocateContext` (`0xfffffe000b1b8d80`) pops from the lock-protected freelist (`IOSimpleLock`) or allocates a new context via `kalloc_type`; `deleteContext` (`0xfffffe000b1b8e2c`) pushes back onto the freelist while `contextsCount < contextsMaxCount`.
2. **`IOUserBlockStorageDevice` Outstanding Request Pool (`IORequestsPool`)**:
   - `IOUserBlockStorageDevice::StartDev_Impl` (`0xfffffe000b1b325c`) allocates an outstanding-requests pointer table of size `numOutstandingIOs` (`*(uint32_t *)(this + 208)`) and calls `IORequestsPool::init` (`0xfffffe000b1b17c0`) to pre-allocate `numOutstandingIOs` `IORequest` objects.
   - `IOUserBlockStorageDevice::doAsyncReadWrite` (`0xfffffe000b1b2310`) acquires an `IORequest` via `IORequestsPool::getReguest` (`0xfffffe000b1b19ac`), which **sleeps** via `IOLockSleep` if all `numOutstandingIOs` slots are in flight, and `CompleteIO_Impl` (`0xfffffe000b1b2608`) returns it via `IORequestsPool::putRequest` (`0xfffffe000b1b1a68`, calling `IOLockWakeup`).
3. **Transfer Constraint / Splitting / Alignment (`IOBreaker` & `IODeblocker`)**:
   - `IOBlockStorageDriver::handleStart` (`0xfffffe000b1baf50`) reads from `gIOServicePlane`:
     - `"IOMaximumBlockCountRead"`, `"IOMaximumBlockCountWrite"`
     - `"IOMaximumByteCountRead"`, `"IOMaximumByteCountWrite"`
     - `"IOMaximumSegmentCountRead"`, `"IOMaximumSegmentCountWrite"`
     - `"IOMaximumSegmentByteCountRead"`, `"IOMaximumSegmentByteCountWrite"`
     - `"IOMinimumSegmentAlignmentByteCount"` (defaults to `4` from `xmmword_FFFFFE0007974190` = `{4, 0}`, and publishes the default back to the provider if absent)
     - `"IOMaximumSegmentAddressableBitCount"` (computes `maxSegmentWidthByteTransfer = 1ULL << bits` for `1 <= bits <= 63`)
   - `IOBlockStorageDriver::constrainByteCount` (`0xfffffe000b1ba6ec`) returns `_maxReadByteTransfer` or `_maxWriteByteTransfer`.
   - `IOBlockStorageDriver::breakUpRequest` (`0xfffffe000b1bea04`) calls `IOBreaker::getBreakSize` (`0xfffffe000b1be21c`) to split transfers exceeding block, byte, segment count, segment byte, alignment, or addressable-width limits (checking `IOMapper::gSystem` and `PAGE_SHIFT_CONST`).
   - `IOBlockStorageDriver::deblockRequest` (`0xfffffe000b1bd994`) handles sub-block / unaligned I/O via `IODeblocker`; for unaligned **writes**, it serializes overlapping RMW cycles using `_deblockRequestWriteLock` and `_expansionData->deblockRequestWriteLockCount` (`IOLockSleep` while `>= 2`, woken in `deblockRequestCompletion` @ `0xfffffe000b1bdb7c`).
4. **Performance Controller Telemetry (`IOPerfControlClient`)**:
   - `IOBlockStorageDriver::handleStart` (`0xfffffe000b1baf50`) and `IOUserBlockStorageDevice::RegisterDext_Impl` (`0xfffffe000b1b37b4`) obtain an `IOPerfControlClient` (`IOPerfControlClient::copyClient` / `registerDevice`).
   - `IOBlockStorageDriver::prepareRequest` (`0xfffffe000b1bf01c`) submits work tokens via `IOPerfControlClient::workSubmitAndBeginWithContext` (`0xFFFFFE0008FB6BB8`), passing `isRead`, `attributes->priority >> 7`, and transfer length; `prepareRequestCompletion` (`0xfffffe000b1b8efc`) ends the token via `IOPerfControlClient::workEndWithContext` (`0xFFFFFE0008FB6FE8`).

### 4.3 Write-Cache, `synchronizeCache`, and Flush Coalescing

- **Write-Cache Control**:
  - `IOBlockStorageDevice::getWriteCacheState(bool *enabled)` (`0xfffffe000b1b7450`) and `setWriteCacheState(bool enabled)` (`0xfffffe000b1b7460`) are virtual hooks (base stubs return `kIOReturnUnsupported` `0xe00002c7`), exposed to root-privileged IOKit registry clients via `IOBlockStorageDevice::setProperties("WriteCacheState")` (`0xfffffe000b1b72fc`) and `getProperty("WriteCacheState")` (`0xfffffe000b1b71ec`).
- **`synchronizeCache` / `synchronize` Path (No Flush Coalescing)**:
  - `IOStorage::synchronizeCache` (`0xfffffe000b1d07bc`) forwards to `synchronize(client, 0, 0, (_expansionData != nullptr) ? 0xFFFFFFFF : 0)`.
  - `IOBlockStorageDriver::synchronizeCache` (`0xfffffe000b1bf66c`) calls `synchronize(client, 0, 0, 0)`.
  - `IOBlockStorageDriver::synchronize` (`0xfffffe000b1bc248`) converts `(byteStart, byteCount)` to `(blockStart, blockCount)` using `_mediaBlockSize`, validates `options` (`-1` -> `0`, or `(options & ~2) == 0`), and synchronously invokes provider `doSynchronize(blockStart, blockCount, options)` (`vtable + 2368`):

```c
__int64 __fastcall IOBlockStorageDriver::synchronize( /*0xfffffe000b1bc248*/
        IOBlockStorageDriver *this, IOService *client, UInt64 byteStart, UInt64 byteCount, __int64 options)
{
  if ( this->IOStorage::_expansionData != nullptr ) {
    if ( (_DWORD)options != -1 )
      return IOStorage::synchronize(this, client, byteStart, byteCount, options);
    options = 0;
  } else if ( (options & 0xFFFFFFFD) != 0 ) {
    return kIOReturnBadArgument; // 0xe00002c2
  }
  UInt64 bs = this->_mediaBlockSize;
  UInt64 startBlk = byteStart / bs;
  UInt64 nblks = byteCount ? ((byteStart + byteCount + bs - 1) / bs - startBlk) : 0;
  return getProvider(this)->doSynchronize(startBlk, nblks, options); // vtable + 2368
}
```

  - `IOBlockStorageDevice::doSynchronize` (`0xfffffe000b1b757c`) falls back to `doSynchronizeCache()` (`0xfffffe000b1b756c`, base returns `0xe00002c7`).
  - `IOUserBlockStorageDevice::doSynchronize` (`0xfffffe000b1b2768`) allocates an `IORequest`, dispatches `DoAsyncSynchronize` to the dext, and synchronously blocks in `IORequest::waitForCompletion`.
  - `IOBlockStorageDriver::systemWillShutdown` (`0xfffffe000b1b81fc`) issues `provider->doSynchronize(0, 0, 0)` on power-off (`0xe0000310`) or restart (`0xe0000250`) when media is present and writable.
  - `IOStorage::attach` (`0xfffffe000b1d02d0`) copies `"IOStorageFeatures"` if `_expansionData != nullptr` and removes `"Barrier"` before setting `"IOStorageFeatures"` on itself.
  - **Flush coalescing**: **None** in `IOStorageFamily`; every `synchronize` / `DKIOCSYNCHRONIZE` call is dispatched immediately without batching or coalescing.

### 4.4 Read-Ahead, Saturation, `Preferred IO Size`, and `IOPolledInterface`

- **`IOMinimumSaturationByteCount`**:
  - Referenced once in `IOStorageFamily`, inside `_dkioctl` (`0xfffffe000b1cb684`, ioctl `0x40046458` / `1074029656`, `DKIOCGETMINSATURATIONBYTECOUNT`): queries `media->getProperty("IOMinimumSaturationByteCount", gIOServicePlane, 3)` (`OSNumber::unsigned32BitValue()`) and returns it to the caller (XNU VFS/UBC/pageout). `IOStorageFamily` itself implements no read-ahead or saturation throttling algorithm.
- **`Preferred Block Size` vs. `Preferred IO Size`**:
  - `"Preferred IO Size"` is **not** present in `IOStorageFamily`.
  - `"Preferred Block Size"` (`0xfffffe0007973517`) is set on `IOMedia` in `IOMedia::init` (`0xfffffe000b1c6458`) from `preferredBlockSize` (and matched in `IOMedia::matchPropertyTable` @ `0xfffffe000b1c4158`).
- **`IOPolledInterface`**:
  - **Not present** in `IOStorageFamily` (zero matches for `Polled` in strings/imports/text). Note that `IOBlockStorageDriver::schedulePoller` (`0xfffffe000b1b91bc`) and `IOBlockStorageDriver::unschedulePoller` (`0xfffffe000b1b91c4`) are empty `RET` stubs, `isMediaPollRequired` (`0xfffffe000b1bbfc8`) returns `0`, `pollMedia` (`0xfffffe000b1bbff8`) returns `kIOReturnUnsupported` (`0xe00002c7`), and `IOBlockStorageDevice::reportPollRequirements` (`0xfffffe000b1b7490`) returns `kIOReturnUnsupported`.
